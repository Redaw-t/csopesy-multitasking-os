# CSOPESY Emulator: Multitasking OS

A command-line OS emulator with a multi-core CPU scheduler (FCFS and Round Robin),
a `screen`-style process multiplexer, demand-paged memory with a backing store,
and CPU / memory reports (`screen -ls`, `process-smi`, `vmstat`).

## Group Members

- Jann Miro Quilantang
- VL Kirsten Camille Saguin
- Nathaniel Singh
- Nathan Trinidad

## Entry Point

**`src/main.cpp`** contains `main()`, which starts the console (`src/console/Console.cpp`).

## Documentation

| Document | Contents |
|----------|----------|
| [CONTRIBUTING.md](CONTRIBUTING.md) | Team workflow, code style, threading rules, how to add commands and tests |
| [docs/technical-report/summary.md](docs/technical-report/summary.md) | Technical report summary: the condensed slide content |
| [docs/technical-report/01-command-recognition.md](docs/technical-report/01-command-recognition.md) | Detailed: command recognition |
| [docs/technical-report/02-console-ui-implementation.md](docs/technical-report/02-console-ui-implementation.md) | Detailed: console UI implementation |
| [docs/technical-report/03-command-interpreter-implementation.md](docs/technical-report/03-command-interpreter-implementation.md) | Detailed: command interpreter implementation |
| [docs/technical-report/04-process-representation.md](docs/technical-report/04-process-representation.md) | Detailed: process representation |
| [docs/technical-report/05-scheduler-implementation.md](docs/technical-report/05-scheduler-implementation.md) | Detailed: scheduler implementation |
| [docs/technical-report/06-memory-management.md](docs/technical-report/06-memory-management.md) | Detailed: memory representation, demand paging and the backing store |

---

## Quick Start

From a terminal in the project folder (the one containing `CMakeLists.txt` and `config.txt`):

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
build\csopesy.exe
```

Then inside the emulator:

```text
root:\> initialize
root:\> scheduler-start
root:\> screen -ls
root:\> process-smi
root:\> vmstat
root:\> exit
```

> **Tip:** Run it from the project folder so `config.txt` is found and `csopesy-log.txt` is saved there.

---

## Requirements

| Tool  | Version | Notes |
|-------|---------|-------|
| g++   | C++17, POSIX threads | MSYS2 UCRT64 recommended. `g++ -v` should show `Thread model: posix`. |
| CMake | 3.16+   | Optional if you build with g++ directly (Option B below). |
| Ninja | any     | Optional, used by the CMake command line build. |

Install CMake and Ninja from the **MSYS2 UCRT64** terminal if you don't have them:

```bash
pacman -S mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
```

---

## Building and Running

### CLion

1. Open the project folder. CLion loads `CMakeLists.txt` automatically.
2. Pick the **`csopesy`** run configuration and press **Run**.

The executable is built into `cmake-build-debug\` (or `cmake-build-release\` for a Release profile).

### VS Code

1. Install the **C/C++** and **CMake Tools** extensions.
2. Open the project folder and select the **GCC (UCRT64)** kit when prompted.
3. Use **Build** and **Run** in the status bar.

### Command Line (Windows)

Works in Command Prompt, PowerShell, Windows Terminal, or the MSYS2 UCRT64 shell.

**1. Check that the tools are on your PATH**

```bat
g++ --version
cmake --version
```

If `g++` is not found, add `C:\msys64\ucrt64\bin` to your PATH
(Start → *Edit the system environment variables* → *Environment Variables* → *Path*), then open a new terminal.

**2. Go to the project folder**

```bat
cd "C:\path\to\csopesy-multitasking-os"
```

**3. Build, using either option**

*Option A: CMake (also builds the tests)*

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Without Ninja, use `-G "MinGW Makefiles"` instead (requires `mingw32-make`).

*Option B: g++ only, no CMake*

```bat
g++ -std=c++17 -O2 -Isrc src/*.cpp src/config/*.cpp src/console/*.cpp src/memory/*.cpp src/process/*.cpp src/report/*.cpp src/scheduler/*.cpp src/util/*.cpp -static-libgcc -static-libstdc++ -pthread -o csopesy.exe
```

**4. Run**

| Built with | Command Prompt | PowerShell |
|------------|----------------|------------|
| Option A   | `build\csopesy.exe` | `.\build\csopesy.exe` |
| Option B   | `csopesy.exe`       | `.\csopesy.exe` |

To change parameters, exit the emulator, edit `config.txt`, and run the `.exe` again. **No rebuild is needed.**

### Command Line (Linux / macOS)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/csopesy
```

> **Recording demos:** clearing the screen (`screen -s`, `exit`, `clear`) needs a real terminal.
> Use Windows Terminal / PowerShell / Command Prompt, or enable
> *Emulate terminal in the output console* in CLion's run configuration.

---

## Commands

### Main Menu

All commands except `initialize`, `help` and `exit` require `initialize` to be run first.

| Command | Description |
|---------|-------------|
| `initialize` | Load `config.txt` and start the CPU scheduler |
| `screen -s <name> <memory>` | Create a process with `<memory>` bytes (power of 2 in 1 – 65536, otherwise `invalid memory allocation`) and open its screen. Without a size, one is rolled from `min-mem-per-proc` – `max-mem-per-proc` |
| `screen -c <name> <memory> "<instructions>"` | Create a process that runs 1 – 50 `;`-separated instructions (otherwise `invalid command`) and open its screen. Quotes inside are written as `\"`. Without a size, the process gets `max-overall-mem` bytes (all of main memory) |
| `screen -r <name>` | Re-open the screen of a process that has not finished. A process shut down by a memory access violation prints when and at which address it happened |
| `screen -ls` | Show CPU utilization, cores used/available, running and finished processes |
| `scheduler-start` | Start generating processes (`p01`, `p02`, …). `scheduler-test` is an alias |
| `scheduler-stop` | Stop generating processes |
| `report-util` | Save the `screen -ls` report to `csopesy-log.txt` (next to the loaded `config.txt`) |
| `process-smi` | CPU utilization, memory used / total, memory utilization, and the memory each process holds in frames |
| `vmstat` | Total / used / free memory, active / inactive processes, idle / active / total CPU ticks, pages paged in / out |
| `clear` | Clear the screen |
| `help` | List commands |
| `exit` | Quit the emulator |

### Inside a Process Screen

| Command | Description |
|---------|-------------|
| `process-smi` | Show process name, ID, PRINT logs and progress, or `Finished!` |
| `exit` | Return to the main menu |

---

## Configuration (`config.txt`)

Space-separated, one parameter per line:

```text
num-cpu 4
scheduler "rr"
quantum-cycles 5
batch-process-freq 1
min-ins 1000
max-ins 2000
delay-per-exec 0
max-overall-mem 16384
mem-per-frame 256
min-mem-per-proc 1024
max-mem-per-proc 4096
```

| Parameter | Range | Description |
|-----------|-------|-------------|
| `num-cpu` | 1 – 128 | Number of CPU cores |
| `scheduler` | `"fcfs"` or `"rr"` | Scheduling algorithm |
| `quantum-cycles` | 1 – 2³² | Round Robin time slice, in CPU ticks |
| `batch-process-freq` | 1 – 2³² | A new process is generated every N ticks during `scheduler-start` |
| `min-ins` | 1 – 2³² | Minimum instructions per process |
| `max-ins` | 1 – 2³² | Maximum instructions per process |
| `delay-per-exec` | 0 – 2³² | Busy-wait ticks after each instruction (`delays-per-exec` also accepted) |
| `max-overall-mem` | 2⁰ – 2¹⁶, power of 2 | Physical memory in bytes |
| `mem-per-frame` | 2⁰ – 2¹⁶, power of 2 | Frame size in bytes (also the page size); frames = `max-overall-mem / mem-per-frame` |
| `min-mem-per-proc` | 2⁰ – 2¹⁶, power of 2 | Smallest memory a generated process can get |
| `max-mem-per-proc` | 2⁰ – 2¹⁶, power of 2 | Largest memory a generated process can get |
| `tick-ms` | 0 – 1000 | *Optional, default 10.* Real milliseconds per CPU tick (0 = as fast as possible) |

`initialize` looks for `config.txt` in this order:

1. the current working directory
2. the folder containing the executable
3. the parent of that folder (the project folder when building into `build/` or `cmake-build-*/`)

---

## How It Works

After `initialize`, a **clock thread** advances the CPU tick counter every `tick-ms` milliseconds,
and **each CPU core runs on its own thread**. On every tick:

1. Processes whose `SLEEP` has ended return to the ready queue.
2. Free cores take the next processes from the ready queue (first come, first served).
3. Each busy core executes one instruction, or busy-waits for `delay-per-exec` ticks after one.
4. **RR:** a process that has used `quantum-cycles` ticks goes to the back of the ready queue
   (if another process is waiting). **FCFS:** it keeps the core until it finishes or sleeps.
5. While `scheduler-start` is active, a new process is created every `batch-process-freq` ticks.
6. Any cores freed during the tick are refilled immediately.

### Process Instructions

| Instruction | Effect |
|-------------|--------|
| `PRINT(msg)` | Adds a log line (default: `Hello world from <name>!`) |
| `DECLARE(var, value)` | Creates a uint16 variable |
| `ADD(var1, var2/value, var3/value)` | `var1 = var2 + var3`, clamped to 0 – 65535 |
| `SUBTRACT(var1, var2/value, var3/value)` | `var1 = var2 - var3`, clamped to 0 – 65535 |
| `SLEEP(X)` | Gives up the CPU for X ticks |
| `FOR([instructions], repeats)` | Repeats a block; nested up to 3 levels |
| `READ(var, address)` | Reads the uint16 at a hex address (e.g. `0x500`) into `var`; never-written memory reads 0 |
| `WRITE(address, value)` | Writes a uint16 (variable or literal) to a hex address |

Undeclared variables are automatically created with a value of 0.
Variables live in the first 64 bytes of the process's memory (2 bytes each, at most 32 variables;
later declarations are ignored). An address outside the process's memory shuts the process down
with a memory access violation.
"Lines of code" counts the instructions a process actually executes, with `FOR` loops unrolled.

### Memory Management (Demand Paging)

- Physical memory is `max-overall-mem` bytes split into frames of `mem-per-frame` bytes.
  A page is the same size as a frame.
- Each process has its own address space `[0, size)`. Bytes `0x00 – 0x3F` are its symbol table;
  `READ` / `WRITE` may use any address whose 2 bytes fit inside the space.
- Pages get a frame only when first touched, and only while the process holds a CPU core.
  Touching a page that isn't in a frame is a **page fault**: the instruction does not run,
  the page is loaded from the backing store (or zero-filled the first time), and the
  instruction is restarted on the next tick. All pages an instruction needs are brought in
  by one fault.
- When no frame is free, the page loaded longest ago is evicted (**FIFO**) to the backing store.
- A process with more pages than main memory has frames (bigger than `max-overall-mem`) is never
  given a core: its memory could never be allocated. It waits forever while smaller processes
  still run; if every process is too big, the CPU stays at 0%. `vmstat` counts them as
  `processes bigger than main memory (can never run)`.
- The backing store is **`csopesy-backing-store.txt`** next to `config.txt`: a hex dump of every
  page currently paged out, refreshed every 10 ticks. A process's pages and frames are
  released when it finishes or is shut down.
- `vmstat` counts a core-tick as active when the core holds a process (running, busy-waiting
  or paging) and idle otherwise.

### Program Storage

A process's instructions are not stored in emulated memory. Generated programs are built from
a random seed the first time the process gets a core, and released whenever it leaves the core
(sleep, preemption, or finish). When it returns, the same program is rebuilt from the seed and
execution continues exactly where it stopped, so thousands of waiting processes use very little
host memory.

---

## Project Structure

```text
csopesy-multitasking-os/
├── CMakeLists.txt
├── config.txt
├── README.md
├── README.txt                    Names, how to build and run, entry point
├── CONTRIBUTING.md               Workflow, code style, threading rules
├── docs/
│   └── technical-report/         Technical report
│       ├── summary.md            Condensed slide content
│       └── 01-…06-*.md           Detailed write-up of each section
├── src/
│   ├── main.cpp                  Entry point
│   ├── config/                   config.txt parsing and validation
│   ├── console/                  Main menu, screen sessions, command parsing, header
│   ├── memory/                   Demand paging memory manager and backing store
│   ├── process/                  Process, instructions, instruction generator and parser
│   ├── scheduler/                CPU clock, cores, FCFS / RR scheduling
│   ├── report/                   screen -ls / report-util, process-smi and vmstat output
│   └── util/                     Time and path helpers
└── tests/
    └── test_main.cpp             Unit tests
```

---

## Tests

Build and run the `csopesy_tests` target, or from the command line (Option A):

```bat
build\csopesy_tests.exe
```

---

## Troubleshooting

| Problem | Fix |
|---------|-----|
| `libwinpthread-1.dll was not found` | Add `C:\msys64\ucrt64\bin` to PATH, or copy `libwinpthread-1.dll` from there next to `csopesy.exe`. |
| `Could not find config.txt` | You're not in the project folder. `cd` there first. |
| `CMAKE_MAKE_PROGRAM is not set` | The `-G` generator isn't installed. Install Ninja (see Requirements) or use Option B. |
| Build errors after switching generators | Delete the `build` folder and configure again. |
| Screen doesn't clear in CLion | Enable *Emulate terminal in the output console*, or run from a real terminal. |
