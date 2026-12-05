#include "report/MemoryReport.h"

#include <algorithm>
#include <iomanip>
#include <sstream>

#include "report/UtilizationReport.h"

namespace report {

namespace {

constexpr const char* kVersion = "V01.00";
constexpr const char* kDriverVersion = "01.00";
constexpr int kVmstatWidth = 14;

int percent(uint64_t part, uint64_t whole) {
    return whole == 0 ? 0 : static_cast<int>((part * 100 + whole / 2) / whole);
}

}  // namespace

std::string buildProcessSmi(const SchedulerSnapshot& snapshot, const MemoryStats& memory,
                            const std::vector<ProcessMemory>& processes) {
    const std::string title = std::string("| PROCESS-SMI ") + kVersion + " Driver Version: " + kDriverVersion + " |";
    const std::string line(title.size(), '-');
    const std::string doubleLine(title.size(), '=');

    std::vector<const ProcessMemory*> holding;
    std::size_t nameWidth = 10;
    for (const auto& p : processes) {
        if (p.residentBytes > 0) {
            holding.push_back(&p);
            nameWidth = std::max(nameWidth, p.name.size() + 2);
        }
    }

    std::ostringstream out;
    out << line << "\n" << title << "\n" << line << "\n";
    out << "CPU-Util: " << cpuUtilizationPercent(snapshot) << "%\n";
    out << "Memory Usage: " << memory.usedBytes << "B / " << memory.totalBytes << "B\n";
    out << "Memory Util: " << percent(memory.usedBytes, memory.totalBytes) << "%\n";
    out << "\n" << doubleLine << "\n";
    out << "Running processes and memory usage:\n";
    out << line << "\n";
    if (holding.empty()) {
        out << "No processes in memory.\n";
    }
    for (const auto* p : holding) {
        out << std::left << std::setw(static_cast<int>(nameWidth)) << p->name << p->residentBytes << "B\n";
    }
    out << line << "\n";
    return out.str();
}

std::string buildVmstat(const SchedulerSnapshot& snapshot, const MemoryStats& memory) {
    std::ostringstream out;
    auto row = [&](uint64_t value, const char* unit, const char* label) {
        out << std::right << std::setw(kVmstatWidth) << value << " " << unit << " " << label << "\n";
    };
    row(memory.totalBytes, "B", "total memory");
    row(memory.usedBytes, "B", "used memory");
    row(memory.freeBytes, "B", "free memory");
    row(snapshot.busyCores, " ", "active processes");
    row(snapshot.readyCount + snapshot.sleepingCount, " ", "inactive processes");
    if (snapshot.tooBigCount > 0) {
        row(snapshot.tooBigCount, " ", "processes bigger than main memory (can never run)");
    }
    row(snapshot.idleCoreTicks, " ", "idle cpu ticks");
    row(snapshot.activeCoreTicks, " ", "active cpu ticks");
    row(snapshot.idleCoreTicks + snapshot.activeCoreTicks, " ", "total cpu ticks");
    row(memory.pagedIn, " ", "num paged in");
    row(memory.pagedOut, " ", "num paged out");
    return out.str();
}

}  // namespace report
