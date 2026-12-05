#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Totals for vmstat / process-smi.
struct MemoryStats {
    uint64_t totalBytes = 0;
    uint64_t usedBytes = 0;  // frames holding a page, times the frame size
    uint64_t freeBytes = 0;
    uint64_t frameBytes = 0;
    uint64_t totalFrames = 0;
    uint64_t usedFrames = 0;
    uint64_t pagedIn = 0;
    uint64_t pagedOut = 0;
};

// One process's share of memory.
struct ProcessMemory {
    uint32_t pid = 0;
    std::string name;
    uint64_t sizeBytes = 0;      // its whole address space
    uint64_t residentBytes = 0;  // pages currently in frames, times the frame size
};

// Demand-paged physical memory shared by all processes.
//
// Physical memory is max-overall-mem bytes split into frames of mem-per-frame bytes; a page is
// the same size as a frame. A process's address space [0, size) is split into pages that get a
// frame only when first touched. A touch on a page that is not in a frame is a page fault: the
// page is loaded from the backing store (or zero-filled if it was never written out) into a free
// frame, evicting the oldest loaded page (FIFO) to the backing store when none is free. The
// faulting access is not performed; the caller retries it, as the instruction is restarted.
//
// A process on a CPU core always owns at least one frame: reserveFrame() gives it one when it is
// dispatched (or reports that none can be had, so it must wait), and no other process may evict
// the last frame of a process that is on a core. Victims are taken oldest first from pages of
// processes off the CPU and the faulting process's own pages, then from running processes that
// hold more than one frame.
//
// The backing store is kept in memory and mirrored to a text file by flushBackingStore().
// All public methods are thread-safe.
class MemoryManager {
public:
    enum class Access {
        Ok,         // the value was read / written
        PageFault,  // a page was brought in; retry the access
        Violation,  // the address is outside the process's address space
    };

    // backingStorePath may be empty to keep the backing store in memory only.
    MemoryManager(uint64_t totalBytes, uint64_t frameBytes, std::string backingStorePath = "");

    MemoryManager(const MemoryManager&) = delete;
    MemoryManager& operator=(const MemoryManager&) = delete;

    // Gives a process an address space of sizeBytes. No frames are used until it is touched.
    void addProcess(uint32_t pid, const std::string& name, uint64_t sizeBytes);
    // Frees the process's frames and drops its pages from the backing store.
    void removeProcess(uint32_t pid);

    // Called when the process is about to be given a CPU core. Makes sure it owns a frame (loading
    // its page 0 into a free or evictable one if it holds none) and marks it as running. False if
    // no frame can be had without taking another running process's last one; it must then wait.
    // A pid with no address space is always allowed.
    bool reserveFrame(uint32_t pid);
    // Called when the process leaves its core. Its pages stay loaded but may now be evicted.
    void leaveCore(uint32_t pid);

    // What a read / write does when a page it touches is not resident.
    enum class OnMissing {
        Fault,        // page it in and return PageFault without accessing anything
        LoadInPlace,  // page it in and complete the access; for an instruction whose page fault
                      // was already taken by ensureResident()
    };

    // Reads / writes a little-endian uint16 at a byte address of the process.
    Access read16(uint32_t pid, uint64_t address, uint16_t& value, OnMissing onMissing = OnMissing::Fault);
    Access write16(uint32_t pid, uint64_t address, uint16_t value, OnMissing onMissing = OnMissing::Fault);

    // Pages in everything the uint16 values at these addresses touch, all in one page fault.
    // Ok if they were already resident; Violation if any address is outside the process.
    Access ensureResident(uint32_t pid, const std::vector<uint64_t>& addresses);

    // Reads a uint16 without faulting (from its frame or the backing store), for inspection.
    // 0 if the address was never written or is invalid.
    uint16_t peek16(uint32_t pid, uint64_t address) const;

    // Rewrites the backing store file if any page was paged out or dropped since the last flush.
    void flushBackingStore();
    const std::string& backingStorePath() const { return backingStorePath_; }

    MemoryStats stats() const;
    std::vector<ProcessMemory> processes() const;  // ordered by pid
    bool isResident(uint32_t pid, uint64_t page) const;

    uint64_t frameBytes() const { return frameBytes_; }
    uint64_t totalFrames() const { return frames_.size(); }

private:
    static constexpr int64_t kNoFrame = -1;

    struct Space {
        std::string name;
        uint64_t sizeBytes = 0;
        std::vector<int64_t> frameOf;  // per page: frame index or kNoFrame
        uint64_t framesHeld = 0;       // pages currently in frames
        bool running = false;          // on a CPU core: its last frame cannot be taken
    };

    struct Frame {
        bool used = false;
        uint32_t pid = 0;
        uint64_t page = 0;
    };

    using PageKey = std::pair<uint32_t, uint64_t>;  // (pid, page)

    // Checks the bytes [address, address + 2) of every address. With OnMissing::Fault it pages in
    // whatever is missing and returns Ok only when every byte was already resident; with
    // LoadInPlace it only checks the range and byteLocked() pages in as the bytes are touched.
    Access prepareLocked(uint32_t pid, const std::vector<uint64_t>& addresses, Space*& space,
                         OnMissing onMissing = OnMissing::Fault);
    void pageInLocked(uint32_t pid, Space& space, uint64_t page, const std::vector<uint64_t>& keep);
    std::size_t takeFrameLocked(uint32_t pid, const std::vector<uint64_t>& keep);
    // A free frame, or the frame to evict for pid without touching the pages in keep or the last
    // frame of a running process. nullopt if there is none.
    std::optional<std::size_t> findFrameLocked(uint32_t pid, const std::vector<uint64_t>& keep) const;
    void evictLocked(std::size_t frame);
    uint8_t& byteLocked(uint32_t pid, Space& space, uint64_t address);

    const uint64_t frameBytes_;
    const std::string backingStorePath_;

    mutable std::mutex mutex_;
    std::vector<uint8_t> physical_;
    std::vector<Frame> frames_;
    std::deque<std::size_t> loadOrder_;  // used frames, oldest load first
    std::unordered_map<uint32_t, Space> spaces_;
    std::map<PageKey, std::vector<uint8_t>> store_;  // pages paged out to the backing store
    bool storeDirty_ = true;
    uint64_t pagedIn_ = 0;
    uint64_t pagedOut_ = 0;
};
