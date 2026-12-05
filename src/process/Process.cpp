#include "process/Process.h"

#include <algorithm>
#include <cstdint>
#include <utility>

#include "process/InstructionGenerator.h"
#include "util/TimeUtil.h"

namespace {

constexpr int32_t kUint16Max = UINT16_MAX;

// Accesses made while running an instruction, after its page fault was taken in prepareLocked().
constexpr MemoryManager::OnMissing kInPlace = MemoryManager::OnMissing::LoadInPlace;

uint16_t clampToUint16(int64_t value) {
    if (value < 0) {
        return 0;
    }
    if (value > kUint16Max) {
        return static_cast<uint16_t>(kUint16Max);
    }
    return static_cast<uint16_t>(value);
}

}  // namespace

Process::Process(uint32_t id, std::string name, std::vector<Instruction> program)
    : id_(id),
      name_(std::move(name)),
      createdAt_(timeutil::nowTimestamp()),
      totalInstructions_(executedInstructionCount(program)),
      loaded_(true),
      started_(true),
      program_(std::move(program)) {
    stack_.push_back(Frame{&program_, 0, 1});
}

Process::Process(uint32_t id, std::string name, uint64_t totalInstructions, ProgramLoader loader)
    : id_(id),
      name_(std::move(name)),
      createdAt_(timeutil::nowTimestamp()),
      totalInstructions_(totalInstructions),
      loader_(std::move(loader)) {}

void Process::loadProgramLocked() {
    if (loaded_) {
        return;
    }
    if (loader_) {
        program_ = loader_();
    }
    if (!started_) {
        stack_.push_back(Frame{&program_, 0, 1});
        started_ = true;
    } else {
        // Rebuilt program: point each frame at its block again. A nested frame's block is the
        // body of the FOR its parent just passed (the parent's pc was advanced past it).
        stack_.front().block = &program_;
        for (std::size_t i = 1; i < stack_.size(); ++i) {
            const Frame& parent = stack_[i - 1];
            stack_[i].block = &(*parent.block)[parent.pc - 1].body;
        }
    }
    loaded_ = true;
}

void Process::unloadProgram() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loader_ || !loaded_ || state_ == ProcessState::Finished) {
        return;
    }
    std::vector<Instruction>().swap(program_);
    loaded_ = false;
}

bool Process::isProgramLoaded() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loaded_;
}

const Instruction* Process::seekNextLocked() {
    while (!stack_.empty()) {
        Frame& top = stack_.back();
        if (top.pc < top.block->size()) {
            const Instruction& ins = (*top.block)[top.pc];
            if (ins.op != OpCode::For) {
                return &ins;
            }
            ++top.pc;
            if (ins.repeats > 0 && !ins.body.empty()) {
                // 'top' may be invalidated by push_back, so it is not used after this.
                stack_.push_back(Frame{&ins.body, 0, ins.repeats});
            }
            continue;
        }
        // End of block: repeat it or return to the enclosing block.
        if (--top.remaining > 0) {
            top.pc = 0;
        } else {
            stack_.pop_back();
        }
    }
    return nullptr;
}

StepOutcome Process::executeNext(int coreId) {
    std::lock_guard<std::mutex> lock(mutex_);
    StepOutcome outcome;

    if (state_ == ProcessState::Finished) {
        outcome.kind = StepOutcome::Kind::Finished;
        return outcome;
    }

    loadProgramLocked();
    coreId_ = coreId;

    const Instruction* ins = seekNextLocked();
    if (ins == nullptr) {
        finishLocked();
        outcome.kind = StepOutcome::Kind::Finished;
        return outcome;
    }

    const Access access = execute(*ins, coreId, outcome);
    if (access == Access::PageFault) {
        outcome.kind = StepOutcome::Kind::PageFault;  // restarted on the next step
        return outcome;
    }
    if (access == Access::Violation) {
        violation_ = MemoryViolation{timeutil::nowTime(), ins->address};
        finishLocked();
        outcome.kind = StepOutcome::Kind::Violation;
        return outcome;
    }
    ++stack_.back().pc;
    ++executed_;

    if (seekNextLocked() == nullptr) {
        finishLocked();
        outcome.kind = StepOutcome::Kind::Finished;
    }
    return outcome;
}

Process::Access Process::execute(const Instruction& ins, int coreId, StepOutcome& outcome) {
    const Access prepared = prepareLocked(ins);
    if (prepared != Access::Ok) {
        return prepared;
    }
    // The page fault for this instruction was taken above. A page still missing now (evicted by
    // another core, or there are fewer frames than pages the instruction needs) is loaded in
    // place, so the instruction always completes and cannot keep faulting.
    switch (ins.op) {
        case OpCode::Print: {
            // An empty text stands for the default message, which is only built when displayed.
            std::string text = ins.message;
            if (!ins.printVariable.empty()) {
                uint16_t value = 0;
                if (const Access a = loadVariableLocked(ins.printVariable, value); a != Access::Ok) {
                    return a;
                }
                text += std::to_string(value);  // PRINT(var) with no text prints just the value
            }
            logs_.push_back(RawLog{timeutil::nowTime(), coreId, std::move(text)});
            return Access::Ok;
        }
        case OpCode::Declare:
            return storeVariableLocked(ins.target, ins.value);
        case OpCode::Add:
        case OpCode::Subtract: {
            uint16_t a = 0;
            uint16_t b = 0;
            if (const Access r = readOperandLocked(ins.lhs, a); r != Access::Ok) {
                return r;
            }
            if (const Access r = readOperandLocked(ins.rhs, b); r != Access::Ok) {
                return r;
            }
            const int64_t result = ins.op == OpCode::Add ? int64_t{a} + b : int64_t{a} - b;
            return storeVariableLocked(ins.target, clampToUint16(result));
        }
        case OpCode::Sleep:
            outcome.kind = StepOutcome::Kind::Slept;
            outcome.sleepTicks = ins.sleepTicks;
            return Access::Ok;
        case OpCode::For:
            // Loops are handled by seekNextLocked and never executed directly.
            return Access::Ok;
        case OpCode::Read: {
            if (!memory_) {
                return Access::Violation;
            }
            uint16_t value = 0;
            if (const Access r = memory_->read16(id_, ins.address, value, kInPlace); r != Access::Ok) {
                return r;
            }
            return storeVariableLocked(ins.target, value);
        }
        case OpCode::Write: {
            if (!memory_) {
                return Access::Violation;
            }
            uint16_t value = 0;
            if (const Access r = readOperandLocked(ins.lhs, value); r != Access::Ok) {
                return r;
            }
            return memory_->write16(id_, ins.address, value, kInPlace);
        }
    }
    return Access::Ok;
}

Process::Access Process::prepareLocked(const Instruction& ins) {
    if (!memory_) {
        return Access::Ok;
    }
    std::vector<uint64_t> addresses;
    auto addVariable = [&](const std::string& name) {
        if (const auto address = variableAddressLocked(name)) {
            addresses.push_back(*address);
        }
    };
    auto addOperand = [&](const Operand& operand) {
        if (operand.isVariable) {
            addVariable(operand.name);
        }
    };
    switch (ins.op) {
        case OpCode::Print:
            if (!ins.printVariable.empty()) {
                addVariable(ins.printVariable);
            }
            break;
        case OpCode::Declare:
            addVariable(ins.target);
            break;
        case OpCode::Add:
        case OpCode::Subtract:
            addOperand(ins.lhs);
            addOperand(ins.rhs);
            addVariable(ins.target);
            break;
        case OpCode::Read:
            addresses.push_back(ins.address);
            addVariable(ins.target);
            break;
        case OpCode::Write:
            addOperand(ins.lhs);
            addresses.push_back(ins.address);
            break;
        case OpCode::Sleep:
        case OpCode::For:
            break;
    }
    return addresses.empty() ? Access::Ok : memory_->ensureResident(id_, addresses);
}

Process::Access Process::readOperandLocked(const Operand& operand, uint16_t& value) {
    if (!operand.isVariable) {
        value = operand.literal;
        return Access::Ok;
    }
    return loadVariableLocked(operand.name, value);
}

Process::Access Process::loadVariableLocked(const std::string& name, uint16_t& value) {
    if (!memory_) {
        value = variables_[name];  // operator[] declares a missing variable with a value of 0
        return Access::Ok;
    }
    const auto address = variableAddressLocked(name);
    if (!address) {
        value = 0;  // symbol table full: the variable could not be declared
        return Access::Ok;
    }
    return memory_->read16(id_, *address, value, kInPlace);
}

Process::Access Process::storeVariableLocked(const std::string& name, uint16_t value) {
    if (!memory_) {
        variables_[name] = value;
        return Access::Ok;
    }
    const auto address = variableAddressLocked(name);
    if (!address) {
        return Access::Ok;  // symbol table full: the declaration is ignored
    }
    return memory_->write16(id_, *address, value, kInPlace);
}

std::optional<uint64_t> Process::variableAddressLocked(const std::string& name) {
    auto it = std::find(symbols_.begin(), symbols_.end(), name);
    if (it == symbols_.end()) {
        // A process smaller than 64 bytes only has room for size / 2 variables.
        if (symbols_.size() >= std::min<uint64_t>(kMaxVariables, memorySize_ / 2)) {
            return std::nullopt;
        }
        // A new variable's slot has never been written, so it reads as 0, like an MO1 auto-declare.
        symbols_.push_back(name);
        it = symbols_.end() - 1;
    }
    return static_cast<uint64_t>(it - symbols_.begin()) * 2;
}

void Process::attachMemory(std::shared_ptr<MemoryManager> memory, uint64_t sizeBytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    memory_ = std::move(memory);
    memorySize_ = sizeBytes;
    memory_->addProcess(id_, name_, sizeBytes);
}

uint64_t Process::memorySize() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return memorySize_;
}

std::optional<MemoryViolation> Process::violation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return violation_;
}

void Process::finishLocked() {
    state_ = ProcessState::Finished;
    finishedAt_ = timeutil::nowTimestamp();
    pendingDelay_ = 0;
    // Program and variables are released once the process finishes; logs are kept.
    loader_ = nullptr;
    loaded_ = false;
    stack_.clear();
    std::vector<Instruction>().swap(program_);
    std::unordered_map<std::string, uint16_t>().swap(variables_);
    std::vector<std::string>().swap(symbols_);
    if (memory_) {
        memory_->removeProcess(id_);  // frees its frames and backing store pages
        memory_.reset();
    }
}

ProcessState Process::state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

void Process::setState(ProcessState state) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != ProcessState::Finished) {
        state_ = state;
    }
}

bool Process::isFinished() const { return state() == ProcessState::Finished; }

int Process::coreId() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return coreId_;
}

void Process::setCoreId(int coreId) {
    std::lock_guard<std::mutex> lock(mutex_);
    coreId_ = coreId;
}

uint64_t Process::pendingDelay() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pendingDelay_;
}

void Process::setPendingDelay(uint64_t ticks) {
    std::lock_guard<std::mutex> lock(mutex_);
    pendingDelay_ = ticks;
}

uint64_t Process::executedInstructions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return executed_;
}

std::vector<LogEntry> Process::logs() const {
    std::vector<RawLog> raw;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        raw = logs_;
    }
    const std::string defaultMessage = InstructionGenerator::defaultPrintMessage(name_);
    std::vector<LogEntry> out;
    out.reserve(raw.size());
    for (auto& entry : raw) {
        out.push_back(LogEntry{timeutil::formatTimestamp(entry.when), entry.coreId,
                               entry.text.empty() ? defaultMessage : std::move(entry.text)});
    }
    return out;
}

std::size_t Process::logCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return logs_.size();
}

std::optional<uint16_t> Process::variable(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (memory_) {
        const auto symbol = std::find(symbols_.begin(), symbols_.end(), name);
        if (symbol == symbols_.end()) {
            return std::nullopt;
        }
        return memory_->peek16(id_, static_cast<uint64_t>(symbol - symbols_.begin()) * 2);
    }
    const auto it = variables_.find(name);
    if (it == variables_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::string Process::finishedAt() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return finishedAt_;
}

ProcessSnapshot Process::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    ProcessSnapshot snap;
    snap.id = id_;
    snap.name = name_;
    snap.state = state_;
    snap.createdAt = createdAt_;
    snap.finishedAt = finishedAt_;
    snap.coreId = coreId_;
    snap.executed = executed_;
    snap.total = totalInstructions_;
    snap.memorySize = memorySize_;
    return snap;
}

std::string processStateName(ProcessState state) {
    switch (state) {
        case ProcessState::Ready:
            return "Ready";
        case ProcessState::Running:
            return "Running";
        case ProcessState::Sleeping:
            return "Sleeping";
        case ProcessState::Finished:
            return "Finished";
    }
    return "Unknown";
}
