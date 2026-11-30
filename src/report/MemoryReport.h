#pragma once

#include <string>
#include <vector>

#include "memory/MemoryManager.h"
#include "scheduler/Scheduler.h"

namespace report {

// Main-menu "process-smi": CPU and memory utilization, then every process holding memory
// (pages in frames) and how much, in the style of nvidia-smi.
std::string buildProcessSmi(const SchedulerSnapshot& snapshot, const MemoryStats& memory,
                            const std::vector<ProcessMemory>& processes);

// "vmstat": memory, CPU tick and paging counters, one per line, in the style of "vmstat -s".
std::string buildVmstat(const SchedulerSnapshot& snapshot, const MemoryStats& memory);

}  // namespace report
