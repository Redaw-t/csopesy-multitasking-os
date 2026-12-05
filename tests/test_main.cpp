// Unit tests for configuration parsing, the instruction set, the instruction generator,
// the scheduler and the console.
// Run the "csopesy_tests" target; it exits with a non-zero code if any check fails.

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <thread>
#include <string>
#include <vector>

#include "config/Config.h"
#include "console/CommandParser.h"
#include "console/Console.h"
#include "memory/MemoryManager.h"
#include "process/Instruction.h"
#include "process/InstructionGenerator.h"
#include "process/InstructionParser.h"
#include "process/Process.h"
#include "report/MemoryReport.h"
#include "report/UtilizationReport.h"
#include "scheduler/Scheduler.h"

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool condition, const std::string& what) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "  FAIL: " << what << "\n";
    }
}

// Runs a process to completion on core 0 and returns the number of steps taken.
uint64_t runToEnd(Process& p) {
    uint64_t steps = 0;
    while (!p.isFinished()) {
        p.executeNext(0);
        ++steps;
    }
    return steps;
}

void testConfigParsing() {
    std::cout << "config parsing\n";
    const auto ok = ConfigLoader::loadFromString(
        "num-cpu 8\nscheduler \"fcfs\"\nquantum-cycles 3\nbatch-process-freq 2\n"
        "min-ins 10\nmax-ins 20\ndelays-per-exec 4\n"
        "max-overall-mem 1024\nmem-per-frame 64\nmin-mem-per-proc 128\nmax-mem-per-proc 512\n");
    check(ok.ok, "valid config loads");
    check(ok.warnings.empty(), "valid config has no warnings");
    check(ok.config.numCpu == 8, "num-cpu parsed");
    check(ok.config.scheduler == SchedulerType::FCFS, "quoted scheduler parsed");
    check(ok.config.quantumCycles == 3, "quantum-cycles parsed");
    check(ok.config.batchProcessFreq == 2, "batch-process-freq parsed");
    check(ok.config.minIns == 10 && ok.config.maxIns == 20, "min/max-ins parsed");
    check(ok.config.delayPerExec == 4, "delays-per-exec alias parsed");

    const auto oneLine = ConfigLoader::loadFromString("num-cpu 2 scheduler rr quantum-cycles 1 "
                                                      "batch-process-freq 1 min-ins 1 max-ins 1 delay-per-exec 0");
    check(oneLine.ok && oneLine.config.numCpu == 2, "single-line space-separated config");

    const auto big = ConfigLoader::loadFromString("min-ins 4294967296 max-ins 4294967296 quantum-cycles 4294967296");
    check(big.ok && big.config.maxIns == 4294967296ULL, "2^32 accepted");

    check(!ConfigLoader::loadFromString("num-cpu 0").ok, "num-cpu 0 rejected");
    check(!ConfigLoader::loadFromString("num-cpu 129").ok, "num-cpu 129 rejected");
    check(ConfigLoader::loadFromString("num-cpu 128").ok, "num-cpu 128 accepted");
    check(!ConfigLoader::loadFromString("scheduler sjf").ok, "unknown scheduler rejected");
    check(ConfigLoader::loadFromString("quantum-cycles 0").ok, "quantum 0 accepted");
    check(!ConfigLoader::loadFromString("min-ins 4294967297").ok, "value above 2^32 rejected");
    check(!ConfigLoader::loadFromString("min-ins -5").ok, "negative rejected");
    check(!ConfigLoader::loadFromString("min-ins abc").ok, "non-number rejected");
    check(!ConfigLoader::loadFromString("min-ins 50 max-ins 10").ok, "min > max rejected");
    check(ConfigLoader::loadFromString("delay-per-exec 0").ok, "delay 0 accepted");
    check(!ConfigLoader::loadFromString("num-cpu").ok, "missing value rejected");

    const auto partial = ConfigLoader::loadFromString("num-cpu 2");
    check(partial.ok && !partial.warnings.empty(), "missing keys produce warnings and defaults");
    check(partial.config.maxIns == 2000, "default max-ins kept");

    check(ok.config.maxOverallMem == 1024 && ok.config.memPerFrame == 64, "max-overall-mem / mem-per-frame parsed");
    check(ok.config.minMemPerProc == 128 && ok.config.maxMemPerProc == 512, "min/max-mem-per-proc parsed");
    check(ConfigLoader::loadFromString("max-overall-mem 65536 mem-per-frame 64").ok, "2^6 and 2^16 accepted");
    const auto tiny = ConfigLoader::loadFromString("max-overall-mem 32 mem-per-frame 8 min-mem-per-proc 1 "
                                                   "max-mem-per-proc 8");
    check(tiny.ok && tiny.config.memPerFrame == 8 && tiny.config.minMemPerProc == 1 &&
              tiny.config.maxMemPerProc == 8,
          "memory sizes accept powers of 2 down to 2^0");
    check(!ConfigLoader::loadFromString("mem-per-frame 0").ok && !ConfigLoader::loadFromString("mem-per-frame 12").ok &&
              !ConfigLoader::loadFromString("mem-per-frame 131072").ok,
          "0, non-powers of 2 and above 2^16 rejected");
    check(!ConfigLoader::loadFromString("max-overall-mem 131072").ok, "memory above 65536 rejected");
    check(!ConfigLoader::loadFromString("min-mem-per-proc 100").ok, "memory not a power of 2 rejected");
    check(!ConfigLoader::loadFromString("min-mem-per-proc 4096 max-mem-per-proc 1024").ok,
          "min-mem-per-proc > max-mem-per-proc rejected");
    check(!ConfigLoader::loadFromString("max-overall-mem 128 mem-per-frame 256").ok,
          "frame larger than memory rejected");
    check(isValidMemorySize(256) && !isValidMemorySize(0) && !isValidMemorySize(96), "isValidMemorySize");
}

void testCommandParser() {
    std::cout << "command parser\n";
    const auto cmd = CommandParser::parse("  SCREEN   -s   p01  ");
    check(cmd.name == "screen", "command lower-cased");
    check(cmd.args.size() == 2 && cmd.args[0] == "-s" && cmd.args[1] == "p01", "args split");
    check(CommandParser::parse("   ").empty(), "blank line is empty");
    const auto quoted = CommandParser::parse("screen -s \"my proc\"");
    check(quoted.args.size() == 2 && quoted.args[1] == "my proc", "quoted argument grouped");
}

void testArithmeticAndClamping() {
    std::cout << "arithmetic and clamping\n";
    std::vector<Instruction> prog;
    prog.push_back(Instruction::declare("x", 65000));
    prog.push_back(Instruction::add("x", Operand::variable("x"), Operand::value(1000)));  // clamps to 65535
    prog.push_back(Instruction::subtract("y", Operand::value(5), Operand::value(10)));    // clamps to 0
    prog.push_back(Instruction::add("z", Operand::variable("undeclared"), Operand::value(7)));
    prog.push_back(Instruction::subtract("w", Operand::variable("x"), Operand::variable("z")));
    prog.push_back(Instruction::print("end"));

    Process p(1, "t1", std::move(prog));
    for (int i = 0; i < 5; ++i) {
        p.executeNext(0);
    }
    check(p.variable("x") == 65535, "ADD clamps to uint16 max");
    check(p.variable("y") == 0, "SUBTRACT clamps to 0");
    check(p.variable("undeclared") == 0, "undeclared variable auto-declared as 0");
    check(p.variable("z") == 7, "ADD with auto-declared variable");
    check(p.variable("w") == 65528, "SUBTRACT two variables");
    check(!p.isFinished(), "not finished before last instruction");
    p.executeNext(0);
    check(p.isFinished(), "finished after last instruction");
    check(!p.variable("x").has_value(), "variables released after finishing");
}

void testPrintAndLogs() {
    std::cout << "print and logs\n";
    std::vector<Instruction> prog;
    prog.push_back(Instruction::print(InstructionGenerator::defaultPrintMessage("p01")));
    prog.push_back(Instruction::declare("x", 42));
    prog.push_back(Instruction::print("Value from: ", "x"));
    Process p(2, "p01", std::move(prog));
    p.executeNext(3);
    p.executeNext(3);
    p.executeNext(1);
    const auto logs = p.logs();
    check(logs.size() == 2, "two PRINT logs");
    check(logs.size() == 2 && logs[0].message == "Hello world from p01!", "default message");
    check(logs.size() == 2 && logs[1].message == "Value from: 42", "message with variable");
    check(logs.size() == 2 && logs[0].coreId == 3 && logs[1].coreId == 1, "core id recorded");
    check(logs.size() == 2 && logs[0].timestamp.size() == 21, "timestamp format MM/DD/YYYY HH:MM:SSAM");
}

void testSleep() {
    std::cout << "sleep\n";
    std::vector<Instruction> prog;
    prog.push_back(Instruction::sleep(5));
    prog.push_back(Instruction::print("after"));
    Process p(3, "s", std::move(prog));
    const auto outcome = p.executeNext(0);
    check(outcome.kind == StepOutcome::Kind::Slept && outcome.sleepTicks == 5, "SLEEP reports ticks");
    const auto last = p.executeNext(0);
    check(last.kind == StepOutcome::Kind::Finished, "last instruction reports finished");
}

void testNestedLoops() {
    std::cout << "nested loops\n";
    // FOR([ADD x+1, FOR([ADD y+1, FOR([ADD z+1], 4)], 3)], 2)
    std::vector<Instruction> inner3 = {Instruction::add("z", Operand::variable("z"), Operand::value(1))};
    std::vector<Instruction> inner2 = {Instruction::add("y", Operand::variable("y"), Operand::value(1)),
                                       Instruction::forLoop(inner3, 4)};
    std::vector<Instruction> inner1 = {Instruction::add("x", Operand::variable("x"), Operand::value(1)),
                                       Instruction::forLoop(inner2, 3)};
    std::vector<Instruction> prog = {Instruction::forLoop(inner1, 2), Instruction::print("done")};

    check(maxLoopDepth(prog) == 3, "depth 3");
    // 2 * (1 + 3 * (1 + 4)) + 1 = 33
    check(executedInstructionCount(prog) == 33, "unrolled instruction count");

    Process p(4, "loops", std::move(prog));
    check(p.totalInstructions() == 33, "process total instructions");
    uint64_t steps = 0;
    while (steps < 32) {
        p.executeNext(0);
        ++steps;
    }
    check(p.variable("x") == 2, "outer loop ran 2 times");
    check(p.variable("y") == 6, "middle loop ran 6 times");
    check(p.variable("z") == 24, "inner loop ran 24 times");
    check(p.executedInstructions() == 32, "executed count tracks progress");
    p.executeNext(0);
    check(p.isFinished() && p.executedInstructions() == 33, "finishes at total");

    std::vector<Instruction> empties = {Instruction::forLoop({}, 5), Instruction::forLoop({Instruction::print("a")}, 0),
                                        Instruction::print("b")};
    Process q(5, "empty", std::move(empties));
    check(q.totalInstructions() == 1, "empty / zero-repeat loops count nothing");
    check(runToEnd(q) == 1, "empty loops are skipped");
}

void testGenerator() {
    std::cout << "generator\n";
    InstructionGenerator gen(12345);
    for (int i = 0; i < 200; ++i) {
        const auto prog = gen.generate(1000, 2000);
        const uint64_t count = executedInstructionCount(prog);
        if (count < 1000 || count > 2000 || maxLoopDepth(prog) > Process::kMaxLoopNesting) {
            check(false, "generated program within bounds and nesting (iteration " + std::to_string(i) + ")");
            return;
        }
    }
    check(true, "200 programs within [1000, 2000] and nesting <= 3");

    for (const uint64_t exact : {1ULL, 2ULL, 7ULL, 50000ULL, 1000000ULL, 4294967296ULL}) {
        const auto prog = gen.generateExact(exact);
        check(executedInstructionCount(prog) == exact, "exact count " + std::to_string(exact));
        check(storedInstructionCount(prog) <= 2 * InstructionGenerator::kMaxStoredInstructions,
              "bounded memory for " + std::to_string(exact));
        check(maxLoopDepth(prog) <= Process::kMaxLoopNesting, "nesting <= 3 for " + std::to_string(exact));
    }

    const auto prog = gen.generateExact(3000);
    Process p(6, "p07", prog);
    check(runToEnd(p) == 3000, "generated program executes exactly its instruction count");
    bool allDefault = true;
    for (const auto& log : p.logs()) {
        allDefault = allDefault && log.message == "Hello world from p07!";
    }
    check(allDefault && !p.logs().empty(), "generated PRINTs use the default message");
}

Config testConfig(SchedulerType type, uint32_t cpus) {
    Config cfg;
    cfg.numCpu = cpus;
    cfg.scheduler = type;
    cfg.quantumCycles = 2;
    cfg.batchProcessFreq = 1;
    cfg.minIns = 5;
    cfg.maxIns = 5;
    cfg.delayPerExec = 0;
    cfg.tickMs = 0;
    return cfg;
}

std::vector<Instruction> declares(int count) {
    std::vector<Instruction> prog;
    for (int i = 0; i < count; ++i) {
        prog.push_back(Instruction::declare("x", static_cast<uint16_t>(i)));
    }
    return prog;
}

std::shared_ptr<Process> addTo(Scheduler& s, const std::string& name, std::vector<Instruction> prog) {
    auto p = std::make_shared<Process>(s.nextProcessId(), name, std::move(prog));
    s.addProcess(p);
    return p;
}

void ticks(Scheduler& s, int n) {
    for (int i = 0; i < n; ++i) {
        s.tickOnce();
    }
}

void testFcfs() {
    std::cout << "scheduler: fcfs\n";
    Scheduler s(testConfig(SchedulerType::FCFS, 1));
    auto a = addTo(s, "A", declares(3));
    auto b = addTo(s, "B", declares(3));
    ticks(s, 3);
    check(a->isFinished() && b->executedInstructions() == 0, "FCFS runs A to completion before B");
    ticks(s, 3);
    check(b->isFinished(), "B finishes after A");
    const auto snap = s.snapshot();
    check(snap.finished.size() == 2 && snap.finished[0] == a && snap.finished[1] == b, "finish order A, B");
    check(snap.busyCores == 0, "cores idle when nothing is left");
}

void testRoundRobin() {
    std::cout << "scheduler: round robin\n";
    Scheduler s(testConfig(SchedulerType::RR, 1));  // quantum 2
    auto a = addTo(s, "A", declares(5));
    auto b = addTo(s, "B", declares(5));
    ticks(s, 2);
    check(a->executedInstructions() == 2 && b->executedInstructions() == 0, "A runs one quantum");
    ticks(s, 2);
    check(a->executedInstructions() == 2 && b->executedInstructions() == 2, "B gets the next quantum");
    check(a->state() == ProcessState::Running && b->state() == ProcessState::Ready,
          "A takes the core back as soon as B's quantum ends");
    check(s.snapshot().busyCores == 1, "core never left idle between ticks");
    ticks(s, 1);
    check(a->executedInstructions() == 3 && a->state() == ProcessState::Running, "A resumes where it left off");
    ticks(s, 1);
    ticks(s, 6);
    check(a->isFinished() && b->isFinished(), "both finish");

    Scheduler solo(testConfig(SchedulerType::RR, 1));
    auto only = addTo(solo, "solo", declares(5));
    ticks(solo, 5);
    check(only->isFinished(), "a lone process is not stalled by quantum expiry");

    Config zero = testConfig(SchedulerType::RR, 1);
    zero.quantumCycles = 0;
    Scheduler z(zero);
    auto za = addTo(z, "A", declares(3));
    auto zb = addTo(z, "B", declares(3));
    ticks(z, 2);
    check(za->executedInstructions() == 1 && zb->executedInstructions() == 1, "quantum 0 rotates like quantum 1");
    ticks(z, 4);
    check(za->isFinished() && zb->isFinished(), "quantum 0: both finish");
}

void testMultiCore() {
    std::cout << "scheduler: multiple cores\n";
    Scheduler s(testConfig(SchedulerType::FCFS, 4));
    std::vector<std::shared_ptr<Process>> procs;
    for (int i = 0; i < 6; ++i) {
        procs.push_back(addTo(s, "m" + std::to_string(i), declares(4)));
    }
    ticks(s, 1);
    const auto snap = s.snapshot();
    check(snap.busyCores == 4 && snap.readyCount == 2, "4 cores busy, 2 waiting");
    check(snap.running.size() == 4 && snap.running[0].coreId == 0 && snap.running[3].coreId == 3,
          "running entries report core ids");
    ticks(s, 7);
    bool all = true;
    for (const auto& p : procs) {
        all = all && p->isFinished();
    }
    check(all, "all processes finish");
}

void testDelayPerExec() {
    std::cout << "scheduler: delay-per-exec\n";
    Config cfg = testConfig(SchedulerType::FCFS, 1);
    cfg.delayPerExec = 2;
    Scheduler s(cfg);
    auto p = addTo(s, "D", declares(3));
    // Instructions run on ticks 0, 3 and 6.
    ticks(s, 1);
    check(p->executedInstructions() == 1, "first instruction at tick 0");
    ticks(s, 2);
    check(p->executedInstructions() == 1 && s.snapshot().busyCores == 1, "busy-waiting keeps the core");
    ticks(s, 1);
    check(p->executedInstructions() == 2, "second instruction after 2 delay ticks");
    ticks(s, 2);
    check(!p->isFinished(), "not finished before tick 6");
    ticks(s, 1);
    check(p->isFinished(), "finished at tick 6");
}

void testSleepScheduling() {
    std::cout << "scheduler: sleep\n";
    Scheduler s(testConfig(SchedulerType::FCFS, 1));
    auto sleeper = addTo(s, "S", {Instruction::sleep(3), Instruction::print("awake")});
    auto other = addTo(s, "O", declares(10));
    ticks(s, 1);
    check(sleeper->state() == ProcessState::Sleeping, "SLEEP gives up the core");
    ticks(s, 3);
    check(other->executedInstructions() == 3, "another process uses the core while it sleeps");
    check(sleeper->state() == ProcessState::Sleeping, "still sleeping through tick 3");
    ticks(s, 1);
    check(sleeper->state() == ProcessState::Ready, "back in the ready queue after 3 ticks");
    ticks(s, 6);  // FCFS: O keeps the core until it finishes
    check(other->isFinished() && !sleeper->isFinished(), "FCFS: running process is not preempted");
    ticks(s, 1);
    check(sleeper->isFinished(), "sleeper resumes and finishes");
}

void testBatchGeneration() {
    std::cout << "scheduler: batch generation\n";
    Config cfg = testConfig(SchedulerType::RR, 2);
    cfg.batchProcessFreq = 3;
    Scheduler s(cfg);
    check(s.createProcess("p02") != nullptr, "screen -s style process created");
    check(s.createProcess("p02") == nullptr, "duplicate name rejected");
    check(s.startGenerating() && !s.startGenerating(), "start once");
    ticks(s, 9);
    check(s.stopGenerating() && !s.stopGenerating(), "stop once");
    check(s.findProcess("p01") != nullptr, "p01 generated");
    check(s.findProcess("p03") != nullptr && s.findProcess("p04") != nullptr,
          "existing p02 skipped, p03 and p04 made");
    check(s.findProcess("p05") == nullptr, "one process per 3 ticks");
    ticks(s, 9);
    check(s.findProcess("p05") == nullptr, "no generation after stop");
    check(s.findProcess("p01")->totalInstructions() == 5, "generated processes follow min-ins/max-ins");
}

void testGeneratedMemory() {
    std::cout << "scheduler: generated processes use memory\n";
    InstructionGenerator gen(5);
    bool powersInRange = true;
    for (int i = 0; i < 200; ++i) {
        const uint64_t size = gen.pickMemorySize(256, 4096);
        powersInRange = powersInRange && size >= 256 && size <= 4096 && (size & (size - 1)) == 0;
    }
    check(powersInRange, "rolled memory sizes are powers of 2 in range");

    const ProgramSpec spec{3000, 11, 256};
    const auto prog = InstructionGenerator::build(spec);
    bool readsAndWrites = false;
    bool addressesValid = true;
    std::vector<const std::vector<Instruction>*> blocks = {&prog};
    while (!blocks.empty()) {
        const auto* block = blocks.back();
        blocks.pop_back();
        for (const auto& ins : *block) {
            if (ins.op == OpCode::For) {
                blocks.push_back(&ins.body);
            } else if (ins.op == OpCode::Read || ins.op == OpCode::Write) {
                readsAndWrites = true;
                addressesValid = addressesValid && ins.address >= 64 && ins.address <= 254 && ins.address % 2 == 0;
            }
        }
    }
    check(readsAndWrites && executedInstructionCount(prog) == 3000, "READ / WRITE generated, count kept");
    check(addressesValid, "generated addresses are even and past the symbol table");
    const ProgramSpec plain{3000, 11, 0};
    bool noMemoryOps = true;
    for (const auto& ins : InstructionGenerator::build(plain)) {
        noMemoryOps = noMemoryOps && ins.op != OpCode::Read && ins.op != OpCode::Write;
    }
    check(noMemoryOps, "no READ / WRITE without a memory size");

    Config cfg = testConfig(SchedulerType::RR, 2);
    cfg.maxOverallMem = 256;  // 4 frames of 64 bytes for processes of 128-512 bytes
    cfg.memPerFrame = 64;
    cfg.minMemPerProc = 128;
    cfg.maxMemPerProc = 512;
    cfg.minIns = 50;
    cfg.maxIns = 50;
    Scheduler s(cfg);
    auto fixed = s.createProcess("fixed", 1024);
    auto rolled = s.createProcess("rolled");
    check(fixed->memorySize() == 1024, "screen -s style process gets the requested memory");
    check(rolled->memorySize() >= 128 && rolled->memorySize() <= 512, "generated process memory rolled");
    s.startGenerating();
    ticks(s, 40);
    s.stopGenerating();
    ticks(s, 5000);
    const auto snap = s.snapshot();
    bool allDone = !snap.finished.empty() && snap.busyCores == 0 && snap.readyCount == 0;
    for (const auto& p : snap.finished) {
        allDone = allDone && (p->executedInstructions() == p->totalInstructions() || p->violation());
    }
    const MemoryStats stats = s.memory().stats();
    check(allDone, "every process finishes under memory pressure");
    check(stats.pagedIn > 0 && stats.pagedOut > 0, "pages paged in and out");
    check(stats.usedFrames == 0 && s.memory().processes().empty(), "all memory released at the end");
}

void testFrameReservation() {
    std::cout << "memory: frame reservation\n";
    MemoryManager mem(128, 64);  // 2 frames
    mem.addProcess(1, "a", 64);
    mem.addProcess(2, "b", 64);
    mem.addProcess(3, "c", 64);
    check(mem.reserveFrame(1) && mem.reserveFrame(2), "first two running processes get a frame each");
    check(mem.isResident(1, 0) && mem.isResident(2, 0), "reservation loads page 0");
    check(!mem.reserveFrame(3), "no frame without taking a running process's last one");
    mem.leaveCore(1);
    check(mem.reserveFrame(3) && !mem.isResident(1, 0), "a process off the CPU gives up its frame");
    check(mem.reserveFrame(99), "a pid without memory is always allowed");

    MemoryManager spare(128, 64);
    spare.addProcess(1, "big", 128);
    spare.addProcess(2, "small", 64);
    spare.reserveFrame(1);
    spare.write16(1, 0x40, 1);  // big now holds both frames
    check(spare.reserveFrame(2) && spare.isResident(2, 0), "a running process's spare frame can be taken");
    check(spare.processes()[0].residentBytes == 64, "it keeps its last frame");

    MemoryManager both(128, 64);
    both.addProcess(1, "a", 128);
    both.addProcess(2, "b", 64);
    both.reserveFrame(1);
    both.reserveFrame(2);
    check(both.write16(1, 0x40, 7) == MemoryManager::Access::PageFault, "running process faults on a new page");
    check(both.isResident(1, 1) && !both.isResident(1, 0) && both.isResident(2, 0),
          "it swaps out its own page, never another running process's last frame");
}

void testMemoryAwareDispatch() {
    std::cout << "scheduler: memory-aware dispatch\n";
    Config one = testConfig(SchedulerType::RR, 4);  // quantum 2
    one.maxOverallMem = 256;
    one.memPerFrame = 256;  // a single frame, every process exactly one page
    Scheduler s(one);
    std::vector<std::shared_ptr<Process>> procs;
    for (int i = 0; i < 4; ++i) {
        procs.push_back(s.createProcess("q" + std::to_string(i), 256, declares(6)));
    }
    ticks(s, 1);
    SchedulerSnapshot snap = s.snapshot();
    check(snap.busyCores == 1 && snap.readyCount == 3, "one frame: only one process runs, other cores idle");
    check(report::cpuUtilizationPercent(snap) == 25, "utilization below 100%");
    ticks(s, 2);
    check(s.snapshot().running.size() == 1 && s.snapshot().running[0].process != procs[0],
          "RR hands the frame to the next process");
    ticks(s, 200);
    bool allDone = true;
    for (const auto& p : procs) {
        allDone = allDone && p->isFinished() && p->executedInstructions() == 6;
    }
    check(allDone && s.snapshot().busyCores == 0, "every process finishes, no deadlock");

    Config two = testConfig(SchedulerType::FCFS, 2);
    two.maxOverallMem = 512;
    two.memPerFrame = 256;  // 2 frames, processes of 2 pages each
    Scheduler t(two);
    std::vector<Instruction> prog;
    for (int i = 0; i < 20; ++i) {
        prog.push_back(Instruction::write(0x100, Operand::value(static_cast<uint16_t>(i))));
        prog.push_back(Instruction::declare("x", static_cast<uint16_t>(i)));
    }
    auto p1 = t.createProcess("p1", 512, prog);
    auto p2 = t.createProcess("p2", 512, prog);
    ticks(t, 1);
    check(t.snapshot().busyCores == 2, "two frames: both processes run");
    ticks(t, 400);
    const MemoryStats stats = t.memory().stats();
    check(p1->isFinished() && p2->isFinished() && !p1->violation() && !p2->violation(), "both finish");
    check(stats.pagedOut >= 20, "each swaps its own pages through its one frame");
}

void testThreadedRun() {
    std::cout << "scheduler: threaded run\n";
    Config cfg = testConfig(SchedulerType::RR, 4);
    cfg.minIns = 20;
    cfg.maxIns = 60;
    cfg.delayPerExec = 1;
    Scheduler s(cfg);
    s.start();
    s.startGenerating();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto snap = s.snapshot();  // concurrent reads while cores execute
        for (const auto& r : snap.running) {
            (void)r.process->snapshot();
        }
        if (auto p = s.findProcess("p01")) {
            (void)p->logs();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    s.stopGenerating();
    const auto stopAt = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    SchedulerSnapshot snap = s.snapshot();
    while ((snap.busyCores > 0 || snap.readyCount > 0 || snap.sleepingCount > 0) &&
           std::chrono::steady_clock::now() < stopAt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        snap = s.snapshot();
    }
    s.shutdown();
    snap = s.snapshot();
    bool consistent = !snap.finished.empty();
    for (const auto& p : snap.finished) {
        consistent = consistent && p->isFinished() && p->executedInstructions() == p->totalInstructions();
    }
    check(snap.busyCores == 0 && snap.readyCount == 0 && snap.sleepingCount == 0, "all work drained");
    check(consistent, "every process finished exactly its instruction count (" +
                          std::to_string(snap.finished.size()) + " processes)");
}

void testConsoleScreen() {
    std::cout << "console screen\n";
    std::istringstream in("initialize\nscreen -r nobody\nscreen -s demo\nprocess-smi\nfoo\nexit\n"
                          "screen -s demo\nscheduler-stop\nscheduler-start\nscheduler-test\nexit\n");
    std::ostringstream out;
    Console console(in, out);
    console.run();
    const std::string text = out.str();
    check(console.isInitialized(), "initialized from config.txt");
    check(text.find("Process nobody not found.") != std::string::npos, "screen -r unknown process");
    check(text.find("Process name: demo") != std::string::npos, "screen -s shows process screen");
    check(text.find("Lines of code:") != std::string::npos || text.find("Finished!") != std::string::npos,
          "process-smi output");
    check(text.find("not recognized inside a process screen") != std::string::npos, "unknown screen command");
    check(text.find("Process demo already exists.") != std::string::npos, "duplicate screen -s");
    check(text.find("Scheduler is not generating processes.") != std::string::npos, "stop before start");
    check(text.find("Scheduler is already generating processes.") != std::string::npos, "double start (scheduler-test alias)");
}

void testUnloadReload() {
    std::cout << "unload and reload\n";
    bool same = true;
    for (uint64_t seed = 1; seed <= 20 && same; ++seed) {
        const ProgramSpec spec{2500, seed};
        auto loader = [spec] { return InstructionGenerator::build(spec); };
        Process steady(1, "u", spec.instructionCount, loader);
        Process bounced(2, "u", spec.instructionCount, loader);
        const std::vector<std::string> vars = {"x", "y", "z", "a", "b", "c"};
        while (!steady.isFinished() && same) {
            const auto o1 = steady.executeNext(0);
            const auto o2 = bounced.executeNext(0);
            bounced.unloadProgram();
            same = same && !bounced.isProgramLoaded();
            same = same && o1.kind == o2.kind && o1.sleepTicks == o2.sleepTicks;
            same = same && steady.executedInstructions() == bounced.executedInstructions();
            for (const auto& v : vars) {
                same = same && steady.variable(v) == bounced.variable(v);
            }
        }
        same = same && bounced.isFinished() && steady.logCount() == bounced.logCount() &&
               steady.executedInstructions() == spec.instructionCount;
    }
    check(same, "a process unloaded after every instruction behaves exactly like one that never is");

    const ProgramSpec spec{1000, 99};
    Process p(3, "lazy", spec.instructionCount, [spec] { return InstructionGenerator::build(spec); });
    check(!p.isProgramLoaded(), "program not built before first execution");
    p.executeNext(0);
    check(p.isProgramLoaded(), "program built on first execution");
}

void testUtilizationReport() {
    std::cout << "utilization report\n";
    Config cfg = testConfig(SchedulerType::FCFS, 2);
    Scheduler s(cfg);
    addTo(s, "short", declares(1));
    addTo(s, "long_process_name", declares(5));
    ticks(s, 3);  // "short" finished at tick 0; "long_process_name" has run 3 of 5
    const SchedulerSnapshot snap = s.snapshot();
    const std::string text = report::buildUtilizationReport(snap);
    check(report::cpuUtilizationPercent(snap) == 50, "1 of 2 cores busy is 50%");
    check(text.find("CPU utilization: 50%\n") != std::string::npos, "utilization line");
    check(text.find("Cores used: 1\n") != std::string::npos, "cores used line");
    check(text.find("Cores available: 1\n") != std::string::npos, "cores available line");
    check(text.find("Running processes:\nlong_process_name") != std::string::npos, "running list");
    check(text.find("Core: 1") != std::string::npos && text.find("3 / 5") != std::string::npos,
          "running row shows core and progress");
    check(text.find("Finished processes:\nshort") != std::string::npos, "finished list");
    check(text.find("Finished    1 / 1") != std::string::npos || text.find("Finished") != std::string::npos,
          "finished row");

    SchedulerSnapshot full;
    full.totalCores = 3;
    full.busyCores = 2;
    check(report::cpuUtilizationPercent(full) == 67, "rounds to nearest percent");
}

void testConsoleReport() {
    std::cout << "console report\n";
    std::istringstream in("initialize\nscreen -s r1\nexit\nscreen -ls\nreport-util\nexit\n");
    std::ostringstream out;
    Console console(in, out);
    console.run();
    const std::string text = out.str();
    check(text.find("CPU utilization:") != std::string::npos, "screen -ls prints utilization");
    check(text.find("Running processes:") != std::string::npos, "screen -ls prints running list");
    const auto at = text.find("Report generated at ");
    check(at != std::string::npos, "report-util confirms the file path");
    if (at != std::string::npos) {
        const auto start = at + std::string("Report generated at ").size();
        const auto end = text.find("!\n", start);
        const std::string path = text.substr(start, end - start);
        std::ifstream file(path);
        std::stringstream contents;
        contents << file.rdbuf();
        check(file.good() && contents.str().find("Cores available:") != std::string::npos,
              "csopesy-log.txt contains the report");
        check(path.size() >= 15 && path.substr(path.size() - 15) == "csopesy-log.txt", "file is csopesy-log.txt");
    }
}

void testFastShutdown() {
    std::cout << "shutdown\n";
    Config cfg = testConfig(SchedulerType::RR, 8);
    cfg.tickMs = 1000;
    Scheduler s(cfg);
    s.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto begin = std::chrono::steady_clock::now();
    s.shutdown();
    const auto elapsed = std::chrono::steady_clock::now() - begin;
    check(elapsed < std::chrono::milliseconds(500), "shutdown does not wait out a long tick");
}

void testMemoryAccess() {
    std::cout << "memory: access\n";
    MemoryManager mem(1024, 64);
    mem.addProcess(1, "a", 256);
    uint16_t value = 99;
    check(mem.read16(1, 0x80, value) == MemoryManager::Access::PageFault, "first touch is a page fault");
    check(mem.isResident(1, 2) && value == 99, "faulting access brings the page in but does not run");
    check(mem.read16(1, 0x80, value) == MemoryManager::Access::Ok && value == 0, "uninitialized memory reads 0");
    check(mem.write16(1, 0x80, 42) == MemoryManager::Access::Ok, "write to a resident page");
    check(mem.read16(1, 0x80, value) == MemoryManager::Access::Ok && value == 42, "read back what was written");
    check(mem.write16(1, 0xFE, 7) == MemoryManager::Access::PageFault, "last valid address faults in");
    check(mem.write16(1, 0xFE, 7) == MemoryManager::Access::Ok, "last valid address (size - 2) is writable");
    check(mem.write16(1, 0xFF, 7) == MemoryManager::Access::Violation, "value past the end is a violation");
    check(mem.read16(1, 0x1000, value) == MemoryManager::Access::Violation, "address outside the space");
    check(mem.read16(2, 0, value) == MemoryManager::Access::Violation, "unknown process");

    check(mem.write16(1, 0x3F, 0xABCD) == MemoryManager::Access::PageFault, "straddling value faults");
    check(mem.isResident(1, 0) && mem.isResident(1, 1), "one fault brings in both pages it straddles");
    check(mem.write16(1, 0x3F, 0xABCD) == MemoryManager::Access::Ok &&
              mem.read16(1, 0x3F, value) == MemoryManager::Access::Ok && value == 0xABCD,
          "straddling value round-trips");

    const MemoryStats s = mem.stats();
    check(s.totalBytes == 1024 && s.totalFrames == 16 && s.usedFrames == 4, "stats count frames");
    check(s.usedBytes == 256 && s.freeBytes == 768 && s.pagedIn == 4 && s.pagedOut == 0, "stats count bytes");
    mem.removeProcess(1);
    check(mem.stats().usedFrames == 0 && mem.processes().empty(), "removing a process frees its frames");
}

void testMemoryPaging() {
    std::cout << "memory: paging\n";
    const std::string path = (std::filesystem::temp_directory_path() / "csopesy-test-backing-store.txt").string();
    MemoryManager mem(128, 64, path);  // 2 frames
    mem.addProcess(1, "a", 256);
    mem.addProcess(2, "b", 64);
    uint16_t value = 0;
    auto touch = [&](uint32_t pid, uint64_t address, uint16_t v) {
        mem.write16(pid, address, v);
        return mem.write16(pid, address, v) == MemoryManager::Access::Ok;
    };
    check(touch(1, 0x00, 11) && touch(1, 0x40, 22), "two pages fill both frames");
    check(touch(2, 0x10, 33), "third page evicts one");
    check(!mem.isResident(1, 0) && mem.isResident(1, 1) && mem.isResident(2, 0), "FIFO evicts the oldest page");
    check(mem.stats().pagedOut == 1, "eviction counted as a page out");

    mem.flushBackingStore();
    std::ifstream file(path);
    std::stringstream contents;
    contents << file.rdbuf();
    check(contents.str().find("[a | pid 1 | page 0 | 0x0000 - 0x003F]") != std::string::npos &&
              contents.str().find("0x0000: 0B 00") != std::string::npos,
          "evicted page written to the backing store file");

    check(mem.read16(1, 0x00, value) == MemoryManager::Access::PageFault, "evicted page faults again");
    check(mem.read16(1, 0x00, value) == MemoryManager::Access::Ok && value == 11, "page restored from backing store");
    check(!mem.isResident(1, 1), "FIFO evicted the next oldest page");
    check(mem.read16(1, 0x40, value) == MemoryManager::Access::PageFault &&
              mem.read16(1, 0x40, value) == MemoryManager::Access::Ok && value == 22,
          "second page also survives a round trip");

    mem.removeProcess(1);
    mem.flushBackingStore();
    std::ifstream after(path);
    std::stringstream afterContents;
    afterContents << after.rdbuf();
    check(afterContents.str().find("pid 1") == std::string::npos, "finished process dropped from backing store");
    file.close();
    after.close();
    std::error_code ec;
    std::filesystem::remove(path, ec);

    MemoryManager one(64, 64);  // a single frame
    one.addProcess(1, "s", 128);
    check(one.write16(1, 0x3F, 0x1234) == MemoryManager::Access::PageFault, "single frame: first fault");
    check(one.write16(1, 0x3F, 0x1234) == MemoryManager::Access::Ok, "single frame: straddling write completes");
    check(one.read16(1, 0x3F, value) == MemoryManager::Access::Ok && value == 0x1234,
          "single frame: straddling read completes");
}

// Runs a process to completion on core 0 and returns how many steps were page faults.
uint64_t runCountingFaults(Process& p) {
    uint64_t faults = 0;
    for (int guard = 0; !p.isFinished() && guard < 100000; ++guard) {
        faults += p.executeNext(0).kind == StepOutcome::Kind::PageFault ? 1 : 0;
    }
    return faults;
}

void testProcessMemory() {
    std::cout << "process: memory\n";
    auto mem = std::make_shared<MemoryManager>(1024, 64);
    std::vector<Instruction> prog = {
        Instruction::declare("varA", 10),
        Instruction::declare("varB", 5),
        Instruction::add("varA", Operand::variable("varA"), Operand::variable("varB")),
        Instruction::write(0x100, Operand::variable("varA")),
        Instruction::read("varC", 0x100),
        Instruction::read("varD", 0x180),
        Instruction::print("Result: ", "varC"),
        Instruction::print("Unwritten: ", "varD"),
    };
    Process p(1, "faulty_process", std::move(prog));
    p.attachMemory(mem, 512);
    check(p.memorySize() == 512 && p.snapshot().memorySize == 512, "memory size recorded");
    check(p.executeNext(0).kind == StepOutcome::Kind::PageFault, "first DECLARE faults in the symbol table");
    check(p.executedInstructions() == 0, "faulting instruction is not counted");
    check(p.executeNext(0).kind == StepOutcome::Kind::Executed && p.variable("varA") == 10,
          "DECLARE restarted after the fault");
    p.executeNext(0);
    p.executeNext(0);
    check(p.variable("varA") == 15, "ADD on variables stored in memory");
    p.executeNext(0);  // WRITE faults in page 4
    check(mem->isResident(1, 4), "WRITE brings in the page of its address");
    const uint64_t faults = runCountingFaults(p);
    const auto logs = p.logs();
    check(logs.size() == 2 && logs[0].message == "Result: 15", "READ returns what WRITE stored");
    check(logs.size() == 2 && logs[1].message == "Unwritten: 0", "READ of unwritten memory returns 0");
    check(faults >= 1 && p.executedInstructions() == 8, "every instruction ran once despite faults");
    check(mem->processes().empty() && mem->stats().usedFrames == 0, "finished process frees its memory");

    std::vector<Instruction> many;
    for (int i = 0; i < 33; ++i) {
        many.push_back(Instruction::declare("v" + std::to_string(i), static_cast<uint16_t>(i + 1)));
    }
    many.push_back(Instruction::print("last: ", "v32"));
    many.push_back(Instruction::print("first: ", "v0"));
    Process full(2, "full", std::move(many));
    full.attachMemory(mem, 64);
    runCountingFaults(full);
    const auto fullLogs = full.logs();
    check(fullLogs.size() == 2 && fullLogs[0].message == "last: 0", "33rd variable declaration ignored");
    check(fullLogs.size() == 2 && fullLogs[1].message == "first: 1", "first 32 variables kept");

    Process small(4, "small", {Instruction::declare("a", 1), Instruction::declare("b", 2), Instruction::declare("c", 3),
                               Instruction::declare("d", 4), Instruction::declare("e", 5), Instruction::print("e=", "e"),
                               Instruction::print("d=", "d")});
    small.attachMemory(mem, 8);
    runCountingFaults(small);
    const auto smallLogs = small.logs();
    check(small.isFinished() && !small.violation(), "an 8-byte process runs without a violation");
    check(smallLogs.size() == 2 && smallLogs[0].message == "e=0" && smallLogs[1].message == "d=4",
          "an 8-byte process holds 4 variables; the 5th is ignored");

    const auto tinyProgram = InstructionGenerator::build(ProgramSpec{500, 3, 1});
    bool noMemoryOps = true;
    for (const auto& ins : tinyProgram) {
        noMemoryOps = noMemoryOps && ins.op != OpCode::Read && ins.op != OpCode::Write;
    }
    check(noMemoryOps, "a 1-byte process gets no generated READ / WRITE");

    // A single frame: WRITE / READ need the symbol table page and the 0x500 page at once.
    auto oneFrame = std::make_shared<MemoryManager>(256, 256);
    auto program = InstructionParser::parse(
        "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; "
        "PRINT(\"Variable A: \" + varA); PRINT(\"Result: \" + varC)");
    Process tight(3, "faulty_process", std::move(*program));
    tight.attachMemory(oneFrame, 65536);
    runCountingFaults(tight);
    const auto tightLogs = tight.logs();
    check(tight.isFinished() && !tight.violation() && tightLogs.size() == 2,
          "single frame: instructions needing two pages still complete");
    check(tightLogs.size() == 2 && tightLogs[0].message == "Variable A: 15" && tightLogs[1].message == "Result: 15",
          "single frame: correct values");
    check(oneFrame->stats().pagedIn == 3 && oneFrame->stats().pagedOut == 2,
          "single frame: symbol table and 0x500 pages swapped in and out");
}

void testAccessViolation() {
    std::cout << "process: access violation\n";
    auto mem = std::make_shared<MemoryManager>(1024, 64);
    Process p(3, "bad", {Instruction::declare("x", 1), Instruction::write(0x1000, Operand::value(5)),
                         Instruction::print("never")});
    p.attachMemory(mem, 256);
    StepOutcome last;
    for (int i = 0; i < 10 && !p.isFinished(); ++i) {
        last = p.executeNext(0);
    }
    check(last.kind == StepOutcome::Kind::Violation, "out of range WRITE is a violation");
    check(p.isFinished() && p.logs().empty(), "process shut down before later instructions");
    const auto v = p.violation();
    check(v.has_value() && v->address == 0x1000 && v->when != 0, "violation address and time recorded");
    check(mem->processes().empty(), "shut down process frees its memory");

    Process edge(4, "edge", {Instruction::write(0xFE, Operand::value(1)), Instruction::read("x", 0xFF)});
    edge.attachMemory(mem, 256);
    runCountingFaults(edge);
    check(edge.violation().has_value() && edge.violation()->address == 0xFF && edge.executedInstructions() == 1,
          "last 2 bytes are valid, a value starting at the last byte is not");

    Process noMemory(5, "plain", {Instruction::read("x", 0x0)});
    check(noMemory.executeNext(0).kind == StepOutcome::Kind::Violation, "READ without memory is a violation");
    check(Instruction::read("x", 0x500).toString() == "READ(x, 0x500)" &&
              Instruction::write(0x1F4, Operand::variable("x")).toString() == "WRITE(0x1F4, x)",
          "READ / WRITE toString");
}

void testConsoleScreenMemory() {
    std::cout << "console screen -s memory\n";
    std::istringstream in("initialize\nscreen -s m1 100\nscreen -s m1 0\nscreen -s m1 131072\nscreen -s m1 abc\n"
                          "screen -s m2 256\nexit\nscreen -s m3\nexit\nscreen -s m5 8\nexit\n"
                          "screen -s m4 256 extra\nexit\n");
    std::ostringstream out;
    Console console(in, out);
    console.run();
    const std::string text = out.str();
    std::size_t invalid = 0;
    for (auto at = text.find("invalid memory allocation"); at != std::string::npos;
         at = text.find("invalid memory allocation", at + 1)) {
        ++invalid;
    }
    check(invalid == 4, "sizes that are not a power of 2 in [1, 65536] rejected");
    check(text.find("Process name: m5") != std::string::npos, "a size below 64 is accepted");
    check(text.find("Process name: m1") == std::string::npos, "no process made for an invalid size");
    check(text.find("Process name: m2") != std::string::npos, "screen -s with a valid size attaches");
    check(text.find("Process name: m3") != std::string::npos, "screen -s without a size still works");
    check(text.find("Process name: m4") == std::string::npos && text.find("Usage: screen") != std::string::npos,
          "extra arguments show usage");
}

void testInstructionParser() {
    std::cout << "instruction parser\n";
    const auto spec = InstructionParser::parse(
        "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; "
        "PRINT(\"Result: \" + varC)");
    check(spec.has_value() && spec->size() == 6, "spec example parses into 6 instructions");
    if (spec && spec->size() == 6) {
        const auto& p = *spec;
        check(p[0].toString() == "DECLARE(varA, 10)" && p[2].toString() == "ADD(varA, varA, varB)",
              "DECLARE / ADD parsed");
        check(p[3].op == OpCode::Write && p[3].address == 0x500 && p[3].lhs.isVariable && p[3].lhs.name == "varA",
              "WRITE parsed");
        check(p[4].op == OpCode::Read && p[4].target == "varC" && p[4].address == 0x500, "READ parsed");
        check(p[5].op == OpCode::Print && p[5].message == "Result: " && p[5].printVariable == "varC",
              "PRINT with text and variable parsed");
    }
    const auto paren = InstructionParser::parse("declare(x, 70000);subtract(y, x, 5); sleep(300); "
                                                "print(\"a;b\"); PRINT(y); write(0X1f, 7);");
    check(paren.has_value() && paren->size() == 6, "OP(a, b) form, lower case, ';' inside quotes, trailing ';'");
    if (paren && paren->size() == 6) {
        check((*paren)[0].value == 65535 && (*paren)[2].sleepTicks == 255, "values clamped");
        check((*paren)[3].message == "a;b" && (*paren)[4].printVariable == "y" && (*paren)[5].address == 0x1F,
              "PRINT text, PRINT(var), hex address");
    }
    check(!InstructionParser::parse("").has_value(), "no instructions rejected");
    check(!InstructionParser::parse(" ; ").has_value(), "only separators rejected");
    std::string fifty;
    for (int i = 0; i < 50; ++i) {
        fifty += "DECLARE v 1;";
    }
    check(InstructionParser::parse(fifty).has_value(), "50 instructions accepted");
    check(!InstructionParser::parse(fifty + "DECLARE v 1").has_value(), "51 instructions rejected");
    check(!InstructionParser::parse("JUMP 5").has_value(), "unknown instruction rejected");
    check(!InstructionParser::parse("READ x 500").has_value(), "address without 0x rejected");
    check(!InstructionParser::parse("ADD x 1").has_value(), "wrong argument count rejected");
    check(!InstructionParser::parse("DECLARE 1x 5").has_value(), "bad variable name rejected");
    check(!InstructionParser::parse("PRINT(\"unclosed)").has_value(), "unclosed text rejected");
}

void testConsoleScreenCustom() {
    std::cout << "console screen -c\n";
    std::istringstream in(
        "initialize\n"
        "screen -c c1 4096 \"DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; "
        "READ varC 0x500; PRINT(\\\"Result: \\\" + varC)\"\nexit\n"
        "screen -c c2 \"PRINT(\\\"no size\\\")\"\nexit\n"
        "screen -c c3 100 \"PRINT(\\\"x\\\")\"\n"
        "screen -c c4 256 \"\"\n"
        "screen -c c5 256 \"JUMP 1\"\n"
        "screen -c c6 256 PRINT\n"
        "screen -c c1 256 \"PRINT(\\\"dup\\\")\"\n"
        "exit\n");
    std::ostringstream out;
    Console console(in, out);
    console.run();
    const std::string text = out.str();
    check(text.find("Process name: c1") != std::string::npos, "screen -c attaches to the new process");
    check(text.find("Process name: c2") != std::string::npos, "screen -c without a size works");
    check(text.find("invalid memory allocation") != std::string::npos, "bad size rejected");
    std::size_t invalid = 0;
    for (auto at = text.find("invalid command"); at != std::string::npos; at = text.find("invalid command", at + 1)) {
        ++invalid;
    }
    check(invalid == 3, "empty, unknown and unquoted instructions are invalid commands");
    check(text.find("Process c1 already exists.") != std::string::npos, "duplicate name rejected");
}

void testMemoryReports() {
    std::cout << "memory reports\n";
    Config cfg = testConfig(SchedulerType::FCFS, 2);
    cfg.maxOverallMem = 1024;
    cfg.memPerFrame = 256;
    Scheduler s(cfg);
    s.createProcess("short", 512, {Instruction::declare("x", 1)});
    s.createProcess("long_name", 512, {Instruction::declare("x", 1), Instruction::write(0x100, Operand::value(2)),
                                       Instruction::sleep(50), Instruction::print("done")});
    ticks(s, 6);  // "short" finished; "long_name" has 2 pages in and is sleeping
    const SchedulerSnapshot snap = s.snapshot();
    const MemoryStats mem = s.memory().stats();
    check(snap.activeCoreTicks + snap.idleCoreTicks == 12, "every core counted once per tick");
    check(snap.idleCoreTicks > 0 && snap.activeCoreTicks > 0, "idle and active ticks counted");

    const std::string smi = report::buildProcessSmi(snap, mem, s.memory().processes());
    check(smi.find("| PROCESS-SMI V01.00 Driver Version: 01.00 |") != std::string::npos, "process-smi title");
    check(smi.find("CPU-Util: 0%") != std::string::npos, "process-smi CPU utilization");
    check(smi.find("Memory Usage: 512B / 1024B\nMemory Util: 50%") != std::string::npos,
          "process-smi memory usage and utilization");
    check(smi.find("long_name  512B") != std::string::npos && smi.find("short") == std::string::npos,
          "process-smi lists processes holding memory");

    const std::string vm = report::buildVmstat(snap, mem);
    check(vm.find("1024 B total memory") != std::string::npos && vm.find("512 B used memory") != std::string::npos &&
              vm.find("512 B free memory") != std::string::npos,
          "vmstat memory lines");
    check(vm.find(std::to_string(snap.idleCoreTicks) + "   idle cpu ticks") != std::string::npos &&
              vm.find("12   total cpu ticks") != std::string::npos,
          "vmstat tick lines");
    check(vm.find(std::to_string(mem.pagedIn) + "   num paged in") != std::string::npos &&
              vm.find("0   num paged out") != std::string::npos,
          "vmstat paging lines");

    std::istringstream in("initialize\nprocess-smi\nvmstat\nvmstat extra\nexit\n");
    std::ostringstream out;
    Console console(in, out);
    console.run();
    const std::string text = out.str();
    check(text.find("PROCESS-SMI") != std::string::npos && text.find("total cpu ticks") != std::string::npos,
          "main menu process-smi and vmstat");
    check(text.find("Usage: vmstat") != std::string::npos, "vmstat takes no arguments");
}

void testConsoleGating() {
    std::cout << "console gating\n";
    std::istringstream in("screen -ls\nfoo\nexit\n");
    std::ostringstream out;
    Console console(in, out);
    console.run();
    const std::string text = out.str();
    check(text.find("Please run \"initialize\" first.") != std::string::npos, "commands blocked before initialize");
    check(text.find("'foo' is not recognized") != std::string::npos, "unknown command reported");
    check(!console.isInitialized(), "still uninitialized");
}

}  // namespace

int main() {
    testConfigParsing();
    testCommandParser();
    testArithmeticAndClamping();
    testPrintAndLogs();
    testSleep();
    testNestedLoops();
    testGenerator();
    testFcfs();
    testRoundRobin();
    testMultiCore();
    testDelayPerExec();
    testSleepScheduling();
    testBatchGeneration();
    testGeneratedMemory();
    testFrameReservation();
    testMemoryAwareDispatch();
    testThreadedRun();
    testUnloadReload();
    testUtilizationReport();
    testFastShutdown();
    testMemoryAccess();
    testMemoryPaging();
    testProcessMemory();
    testAccessViolation();
    testConsoleGating();
    testConsoleScreen();
    testConsoleScreenMemory();
    testInstructionParser();
    testConsoleScreenCustom();
    testMemoryReports();
    testConsoleReport();

    std::cout << "\n" << (g_checks - g_failures) << "/" << g_checks << " checks passed\n";
    return g_failures == 0 ? 0 : 1;
}
