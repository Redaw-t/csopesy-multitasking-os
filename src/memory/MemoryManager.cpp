#include "memory/MemoryManager.h"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace {

constexpr uint64_t kBytesPerLine = 16;

std::string hex(uint64_t value, int width) {
    std::ostringstream out;
    out << "0x" << std::uppercase << std::hex << std::setw(width) << std::setfill('0') << value;
    return out.str();
}

}  // namespace

MemoryManager::MemoryManager(uint64_t totalBytes, uint64_t frameBytes, std::string backingStorePath)
    : frameBytes_(std::max<uint64_t>(frameBytes, 1)),
      backingStorePath_(std::move(backingStorePath)),
      physical_(totalBytes, 0),
      frames_(std::max<uint64_t>(totalBytes / frameBytes_, 1)) {}

void MemoryManager::addProcess(uint32_t pid, const std::string& name, uint64_t sizeBytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    Space space;
    space.name = name;
    space.sizeBytes = sizeBytes;
    space.frameOf.assign((sizeBytes + frameBytes_ - 1) / frameBytes_, kNoFrame);
    spaces_[pid] = std::move(space);
}

void MemoryManager::removeProcess(uint32_t pid) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = spaces_.find(pid);
    if (it == spaces_.end()) {
        return;
    }
    for (const int64_t frame : it->second.frameOf) {
        if (frame != kNoFrame) {
            frames_[static_cast<std::size_t>(frame)] = Frame{};
            loadOrder_.erase(std::find(loadOrder_.begin(), loadOrder_.end(), static_cast<std::size_t>(frame)));
        }
    }
    for (auto page = store_.begin(); page != store_.end();) {
        if (page->first.first == pid) {
            page = store_.erase(page);
            storeDirty_ = true;
        } else {
            ++page;
        }
    }
    spaces_.erase(it);
}

bool MemoryManager::reserveFrame(uint32_t pid) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = spaces_.find(pid);
    if (it == spaces_.end()) {
        return true;
    }
    Space& space = it->second;
    if (space.framesHeld == 0) {
        if (!findFrameLocked(pid, {})) {
            return false;  // every frame is the last one of a running process
        }
        space.running = true;
        pageInLocked(pid, space, 0, {0});  // page 0 holds the symbol table, needed by most instructions
    }
    space.running = true;
    return true;
}

void MemoryManager::leaveCore(uint32_t pid) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = spaces_.find(pid);
    if (it != spaces_.end()) {
        it->second.running = false;
    }
}

MemoryManager::Access MemoryManager::read16(uint32_t pid, uint64_t address, uint16_t& value, OnMissing onMissing) {
    std::lock_guard<std::mutex> lock(mutex_);
    Space* space = nullptr;
    const Access access = prepareLocked(pid, {address}, space, onMissing);
    if (access != Access::Ok) {
        return access;
    }
    const uint16_t low = byteLocked(pid, *space, address);
    const uint16_t high = byteLocked(pid, *space, address + 1);
    value = static_cast<uint16_t>(low | (high << 8));
    return Access::Ok;
}

MemoryManager::Access MemoryManager::write16(uint32_t pid, uint64_t address, uint16_t value, OnMissing onMissing) {
    std::lock_guard<std::mutex> lock(mutex_);
    Space* space = nullptr;
    const Access access = prepareLocked(pid, {address}, space, onMissing);
    if (access != Access::Ok) {
        return access;
    }
    byteLocked(pid, *space, address) = static_cast<uint8_t>(value & 0xFF);
    byteLocked(pid, *space, address + 1) = static_cast<uint8_t>(value >> 8);
    return Access::Ok;
}

MemoryManager::Access MemoryManager::ensureResident(uint32_t pid, const std::vector<uint64_t>& addresses) {
    std::lock_guard<std::mutex> lock(mutex_);
    Space* space = nullptr;
    return prepareLocked(pid, addresses, space);
}

uint16_t MemoryManager::peek16(uint32_t pid, uint64_t address) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = spaces_.find(pid);
    if (it == spaces_.end() || address >= it->second.sizeBytes || it->second.sizeBytes - address < 2) {
        return 0;
    }
    uint16_t value = 0;
    for (uint64_t i = 0; i < 2; ++i) {
        const uint64_t page = (address + i) / frameBytes_;
        const uint64_t offset = (address + i) % frameBytes_;
        uint8_t byte = 0;
        if (it->second.frameOf[page] != kNoFrame) {
            byte = physical_[static_cast<uint64_t>(it->second.frameOf[page]) * frameBytes_ + offset];
        } else if (const auto stored = store_.find(PageKey{pid, page}); stored != store_.end()) {
            byte = stored->second[offset];
        }
        value = static_cast<uint16_t>(value | (byte << (8 * i)));
    }
    return value;
}

MemoryManager::Access MemoryManager::prepareLocked(uint32_t pid, const std::vector<uint64_t>& addresses,
                                                   Space*& space, OnMissing onMissing) {
    const auto it = spaces_.find(pid);
    if (it == spaces_.end()) {
        return Access::Violation;
    }
    space = &it->second;

    std::vector<uint64_t> needed;
    for (const uint64_t address : addresses) {
        if (address >= space->sizeBytes || space->sizeBytes - address < 2) {
            return Access::Violation;
        }
        for (const uint64_t page : {address / frameBytes_, (address + 1) / frameBytes_}) {
            if (std::find(needed.begin(), needed.end(), page) == needed.end()) {
                needed.push_back(page);  // a value can straddle two pages
            }
        }
    }
    if (onMissing == OnMissing::LoadInPlace) {
        return Access::Ok;  // byteLocked() pages in whatever is missing
    }
    std::vector<uint64_t> missing;
    for (const uint64_t page : needed) {
        if (space->frameOf[page] == kNoFrame) {
            missing.push_back(page);
        }
    }
    if (missing.empty()) {
        return Access::Ok;
    }
    // When the process cannot get another frame without evicting one of the pages it needs, they
    // can never all be resident together; once some of them are in, byteLocked() swaps the others
    // in as the bytes are touched.
    if (missing.size() < needed.size() && !findFrameLocked(pid, needed)) {
        return Access::Ok;
    }
    for (const uint64_t page : missing) {
        pageInLocked(pid, *space, page, needed);
    }
    return Access::PageFault;
}

void MemoryManager::pageInLocked(uint32_t pid, Space& space, uint64_t page, const std::vector<uint64_t>& keep) {
    const std::size_t frame = takeFrameLocked(pid, keep);
    uint8_t* bytes = physical_.data() + frame * frameBytes_;
    const auto stored = store_.find(PageKey{pid, page});
    if (stored != store_.end()) {
        std::copy(stored->second.begin(), stored->second.end(), bytes);
        store_.erase(stored);
        storeDirty_ = true;
    } else {
        std::fill(bytes, bytes + frameBytes_, 0);  // never written: uninitialized memory reads 0
    }
    frames_[frame] = Frame{true, pid, page};
    loadOrder_.push_back(frame);
    space.frameOf[page] = static_cast<int64_t>(frame);
    ++space.framesHeld;
    ++pagedIn_;
}

std::optional<std::size_t> MemoryManager::findFrameLocked(uint32_t pid, const std::vector<uint64_t>& keep) const {
    for (std::size_t i = 0; i < frames_.size(); ++i) {
        if (!frames_[i].used) {
            return i;
        }
    }
    // FIFO within each group: the page loaded longest ago goes first.
    auto oldest = [&](auto eligible) -> std::optional<std::size_t> {
        for (const std::size_t frame : loadOrder_) {
            if (eligible(frames_[frame], spaces_.at(frames_[frame].pid))) {
                return frame;
            }
        }
        return std::nullopt;
    };
    auto inKeep = [&](uint64_t page) { return std::find(keep.begin(), keep.end(), page) != keep.end(); };
    // First: pages of processes off the CPU, and the faulting process's own pages it does not
    // need for this access. Then: spare frames of running processes that hold more than one.
    if (auto f = oldest([&](const Frame& fr, const Space& owner) {
            return fr.pid == pid ? !inKeep(fr.page) : !owner.running;
        })) {
        return f;
    }
    return oldest([&](const Frame& fr, const Space& owner) { return fr.pid != pid && owner.framesHeld > 1; });
}

std::size_t MemoryManager::takeFrameLocked(uint32_t pid, const std::vector<uint64_t>& keep) {
    std::optional<std::size_t> victim = findFrameLocked(pid, keep);
    if (!victim) {
        // Only pages this access needs are left to take; evict the process's own oldest one.
        // (prepareLocked() makes sure the access then completes instead of faulting again.)
        for (const std::size_t frame : loadOrder_) {
            if (frames_[frame].pid == pid) {
                victim = frame;
                break;
            }
        }
    }
    if (!victim) {
        victim = loadOrder_.front();  // the process holds no frame at all and was never reserved one
    }
    if (frames_[*victim].used) {
        evictLocked(*victim);
    }
    return *victim;
}

void MemoryManager::evictLocked(std::size_t frame) {
    Frame& f = frames_[frame];
    const uint8_t* bytes = physical_.data() + frame * frameBytes_;
    store_[PageKey{f.pid, f.page}].assign(bytes, bytes + frameBytes_);
    storeDirty_ = true;
    Space& owner = spaces_.at(f.pid);
    owner.frameOf[f.page] = kNoFrame;
    --owner.framesHeld;
    loadOrder_.erase(std::find(loadOrder_.begin(), loadOrder_.end(), frame));
    f = Frame{};
    ++pagedOut_;
}

uint8_t& MemoryManager::byteLocked(uint32_t pid, Space& space, uint64_t address) {
    const uint64_t page = address / frameBytes_;
    if (space.frameOf[page] == kNoFrame) {
        pageInLocked(pid, space, page, {page});  // LoadInPlace, or the single-frame case in prepareLocked()
    }
    const auto frame = static_cast<uint64_t>(space.frameOf[page]);
    return physical_[frame * frameBytes_ + address % frameBytes_];
}

void MemoryManager::flushBackingStore() {
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!storeDirty_ || backingStorePath_.empty()) {
            return;
        }
        storeDirty_ = false;

        std::ostringstream out;
        out << "CSOPESY backing store\n";
        out << "Page size: " << frameBytes_ << " bytes | Pages stored: " << store_.size() << "\n";
        for (const auto& [key, bytes] : store_) {
            const auto space = spaces_.find(key.first);
            const std::string name = space == spaces_.end() ? "?" : space->second.name;
            const uint64_t base = key.second * frameBytes_;
            out << "\n[" << name << " | pid " << key.first << " | page " << key.second << " | "
                << hex(base, 4) << " - " << hex(base + frameBytes_ - 1, 4) << "]\n";
            if (std::all_of(bytes.begin(), bytes.end(), [](uint8_t b) { return b == 0; })) {
                out << "(all zero)\n";
                continue;
            }
            for (uint64_t row = 0; row < bytes.size(); row += kBytesPerLine) {
                out << hex(base + row, 4) << ":";
                for (uint64_t i = row; i < row + kBytesPerLine && i < bytes.size(); ++i) {
                    out << ' ' << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
                        << static_cast<int>(bytes[i]);
                }
                out << std::dec << "\n";
            }
        }
        text = out.str();
    }
    std::ofstream file(backingStorePath_, std::ios::out | std::ios::trunc);
    file << text;
}

MemoryStats MemoryManager::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    MemoryStats s;
    s.totalBytes = physical_.size();
    s.frameBytes = frameBytes_;
    s.totalFrames = frames_.size();
    s.usedFrames = loadOrder_.size();
    s.usedBytes = std::min<uint64_t>(s.usedFrames * frameBytes_, s.totalBytes);
    s.freeBytes = s.totalBytes - s.usedBytes;
    s.pagedIn = pagedIn_;
    s.pagedOut = pagedOut_;
    return s;
}

std::vector<ProcessMemory> MemoryManager::processes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ProcessMemory> list;
    for (const auto& [pid, space] : spaces_) {
        ProcessMemory pm;
        pm.pid = pid;
        pm.name = space.name;
        pm.sizeBytes = space.sizeBytes;
        pm.residentBytes = space.framesHeld * frameBytes_;
        list.push_back(std::move(pm));
    }
    std::sort(list.begin(), list.end(), [](const ProcessMemory& a, const ProcessMemory& b) { return a.pid < b.pid; });
    return list;
}

bool MemoryManager::isResident(uint32_t pid, uint64_t page) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = spaces_.find(pid);
    return it != spaces_.end() && page < it->second.frameOf.size() && it->second.frameOf[page] != kNoFrame;
}
