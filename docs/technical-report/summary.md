# Technical Report: CSOPESY Emulator (Multitasking OS)

**Group members:** Jann Miro Quilantang, VL Kirsten Camille Saguin, Nathaniel Singh, Nathan Trinidad

Slide content for the technical report. Each `### Slide N` heading is one slide.

---

### Slide 1: System Overview

- Command-line OS emulator in **C++17**: CLI, `screen` multiplexer, multi-core CPU scheduler,
  demand-paged memory with a backing store
- **Threads:** console (main), 1 clock thread, 1 thread per CPU core (1–128)
- Only the console prints; the CPU threads run in the background

```text
 user ─► Console ─► ConfigLoader (config.txt)
            │
            └────► Scheduler ─► clock thread + core threads ─► Process objects
                                                                   │ every variable / READ / WRITE
                                                                   ▼
                                     MemoryManager (frames, page tables, FIFO) ◄─► csopesy-backing-store.txt
```

---

## 1. Command Recognition

### Slide 2: From Text to Command

```text
input line ─► tokenize ─► look up command table ─► run handler
```

- **Tokenizer** splits on whitespace and groups `"quoted words"`. The command name is
  lower-cased; arguments keep their case.
- **Command table**: `std::map<name, {handler, requiresInitialize, usage}>`
- Main menu: `initialize`, `screen`, `scheduler-start` (alias `scheduler-test`), `scheduler-stop`,
  `report-util`, `process-smi`, `vmstat`, `clear`, `help`, `exit`
- Process screen: `process-smi`, `exit`
- `screen -c` reads the **raw line**, since its instructions contain `\"` escapes; they are
  split on `;` (outside quotes) and parsed one by one

### Slide 3: Validation and Feedback

| Input | Response |
|-------|----------|
| Any command before `initialize` (except `exit`/`help`) | `Please run "initialize" first.` |
| Unknown command | `'foo' is not recognized as a command.` |
| `screen -s p 100` (not a power of 2 in [64, 65536]) | `invalid memory allocation` |
| `screen -c p 256 ""`, 51 instructions, or a malformed one | `invalid command` |
| `screen -r p` after an access violation | `Process p shut down due to memory access violation error that occurred at 01:53:41. 0x1000 invalid.` |
| Bad memory value in `config.txt` | `Error: mem-per-frame must be a power of 2 in the range [64, 65536] (got 100).` |

---

## 2. Process Representation and Memory Addressing

### Slide 4: The Process

| Part | Contents |
|------|----------|
| Identity | ID, name, creation time |
| Program | Instruction list (generated from a seed, or parsed from `screen -c`) |
| Position | Stack of frames: which instruction, inside which FOR loop |
| Memory | Address space size and a **symbol table** (variable name → slot) |
| Output | PRINT logs with timestamp and core |
| Progress | Instructions executed / total; violation time and address if shut down |

```text
READY ──dispatch──► RUNNING ──last instruction──► FINISHED
  ▲                  │ │ │
  └── RR preempt ────┘ │ └── SLEEP(X) ──► SLEEPING ── X ticks ──► READY
        page fault ◄───┘ (keeps the core, retries)     access violation ──► FINISHED (shut down)
```

### Slide 5: Address Space

```text
 process address space [0, size)            size = power of 2 in [64, 65536]
 ┌──────────────────────┬─────────────────────────────────────────────┐
 │ 0x00 – 0x3F          │ 0x40 – size-1                               │
 │ symbol table         │ data for READ / WRITE                       │
 │ 32 slots × 2 bytes   │                                             │
 └──────────────────────┴─────────────────────────────────────────────┘
   page 0                 page 1 … page (size / mem-per-frame) − 1
```

- A variable's address is **2 × its slot**, in order of first use; a 33rd variable is ignored
- Values are uint16, stored **little-endian** in 2 bytes; never-written memory reads 0
- `READ` / `WRITE` take hex addresses (`0x500`); valid if both bytes fit: `addr ≤ size − 2`
- Anything outside is an **access violation**: the process is shut down at once

### Slide 6: Instructions

| Instruction | Memory touched |
|-------------|----------------|
| `DECLARE(var, v)` | var's slot |
| `ADD` / `SUBTRACT(var, a, b)` | slots of a, b, var (clamped to 0 – 65535) |
| `PRINT("text" + var)` | var's slot |
| `READ var 0xADDR` | `0xADDR`, var's slot |
| `WRITE 0xADDR value` | value's slot, `0xADDR` |
| `SLEEP(X)`, `FOR([...], n)` | none |

- Generated programs: PRINT 25%, ADD 20%, SUBTRACT 15%, DECLARE 15%, READ 10%, WRITE 10%,
  SLEEP 5%, plus FOR loops; addresses are even and past the symbol table
- Program text is **not** in emulated memory; it is rebuilt from its seed after preemption

---

## 3. Scheduler Implementation

### Slide 7: One CPU Tick

```text
1. Wake sleepers     SLEEP done ─► ready queue
2. Dispatch          free cores take processes from the ready queue (FIFO)
3. Execute           all busy cores run one step in parallel (own threads)
4. Handle results    finished / shut down / slept / page fault / ran (then delay-per-exec)
5. Preempt (RR)      quantum used up and someone waiting ─► back of the queue
6. Generate          every batch-process-freq ticks ─► new process with a rolled memory size
7. Refill            cores freed this tick get the next waiting process
```

- A **page fault uses the tick**: the process keeps its core, the instruction is not counted
  and runs again next tick (no delay-per-exec, since nothing executed)
- Memory is only allocated and paged **while the process holds a core**

### Slide 8: FCFS vs Round Robin

| | FCFS | Round Robin |
|---|------|-------------|
| Queue | FIFO | FIFO |
| Gives up the core when | finished, shut down or SLEEP | finished, shut down, SLEEP, or `quantum-cycles` used |
| Preemption | No | Yes, only if another process is waiting |

- Page-fault ticks count toward the RR quantum
- **CPU utilization** = busy cores ÷ total cores
- `vmstat` ticks: each core, each tick, is **active** if it holds a process, otherwise **idle**

### Slide 9: Page Fault, Step by Step

`screen -c faulty_process "DECLARE varA 10; DECLARE varB 5; ADD varA varA varB; WRITE 0x500 varA; READ varC 0x500; PRINT(\"Result: \" + varC)"`
with physical memory already full:

```text
tick  instruction        result
 t    DECLARE varA 10    page 0 (symbol table) missing ─► evict oldest frame, load ─► fault
 t+1  DECLARE varA 10    runs
 …
 t+k  WRITE 0x500 varA   page of 0x500 missing ─► evict, load ─► fault
 t+k+1 WRITE 0x500 varA  runs (restarted)
 …                       PRINT logs "Result: 15"
```

---

## 4. Memory Management

### Slide 10: Demand Paging

- **Frames** = `max-overall-mem / mem-per-frame`; page size = frame size
- Each process has a **page table**: page → frame, or "not resident"
- Before an instruction runs, every page it touches is checked; all missing pages are
  brought in by **one page fault**, so the instruction then runs completely or not at all
- Load source: the backing store if the page was paged out, otherwise zero-filled

```text
access ─► page resident? ──yes──► read / write
              │ no
              ▼
          free frame? ──no──► evict oldest page (FIFO) ─► backing store
              │ yes                        │
              ▼                            ▼
          load page from backing store (or zeros) ─► fault: restart instruction
```

### Slide 11: Replacement and Backing Store

- **FIFO**: frames are queued in load order; the victim is the oldest page of a process off the
  CPU (or the faulting process's own unneeded page), then a running process's spare frame
- A process holds a core only if it owns a frame, and a running process's **last frame is never
  taken**: with 1 frame and 16 cores, 1 process runs and utilization is about 6%
- Evicted pages are written to `csopesy-backing-store.txt` (refreshed every 10 ticks):

```text
CSOPESY backing store
Page size: 256 bytes | Pages stored: 536

[p01 | pid 1 | page 0 | 0x0000 - 0x00FF]
0x0000: E8 00 3E 00 00 00 47 00 00 00 00 00 00 00 00 00
...
```

- A finished or shut-down process frees its frames and its backing store pages

### Slide 12: Memory Visualization

```text
--------------------------------------------           16384 B total memory
| PROCESS-SMI V01.00 Driver Version: 01.00 |             256 B used memory
--------------------------------------------           16128 B free memory
CPU-Util: 25%                                              1   active processes
Memory Usage: 256B / 16384B                                0   inactive processes
Memory Util: 2%                                            3   idle cpu ticks
                                                           1   active cpu ticks
============================================               4   total cpu ticks
Running processes and memory usage:                        1   num paged in
--------------------------------------------               0   num paged out
a         256B
--------------------------------------------
```

`process-smi` (left) lists processes holding frames; `vmstat` (right) gives the counters.

### Slide 13: Verification

- Unit tests (242 checks): page faults and restarts, FIFO order, backing store round trips,
  straddling values, the 32-variable limit, access violations, `screen -c` parsing,
  `process-smi` / `vmstat` output, and every MO1 scheduler test unchanged
- End-to-end: the spec's `faulty_process` prints `Result: 15` with physical memory smaller than
  one process, and an out-of-range WRITE gives the exact `screen -r` violation message
- Every process finishes under memory pressure, and all frames are free at the end
