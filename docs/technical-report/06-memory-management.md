# 6. Memory Management

How processes use memory: their address space, how addresses map to frames, what happens on a
page fault, and how the backing store works. Code: `src/memory/MemoryManager.*`,
`src/process/Process.*`, `src/scheduler/Scheduler.*`.

---

## Configuration

| Parameter | Meaning |
|-----------|---------|
| `max-overall-mem` | Physical memory in bytes |
| `mem-per-frame` | Frame size in bytes; also the page size |
| `min-mem-per-proc` / `max-mem-per-proc` | Range a generated process's memory size is rolled from |

All four must be powers of 2 in [1, 65536] (2^0 to 2^16). A process smaller than 64 bytes has room for only size / 2 variables. `initialize` also rejects
`min-mem-per-proc > max-mem-per-proc` and `mem-per-frame > max-overall-mem`.
The number of frames is `max-overall-mem / mem-per-frame`. A generated process rolls a power of
2 between the two limits; `screen -s` / `screen -c` take the size from the command (with no
size, `screen -s` rolls one and `screen -c` uses 65536 bytes, the largest allowed, so the spec's
example can write to `0x500` even when `max-mem-per-proc` is smaller).

---

## Process Address Space

Each process has its own address space `[0, size)`, split into pages of `mem-per-frame` bytes
(a process smaller than a frame has one partly used page).

| Range | Use |
|-------|-----|
| `0x00 – 0x3F` | Symbol table: 32 slots of 2 bytes |
| `0x40 – size−1` | Free for `READ` / `WRITE` |

- **Variables** get the next free slot the first time they are used (`DECLARE`, or any read or
  write of an undeclared variable, which reads 0). The variable at slot *i* lives at address
  `2i`. When all 32 slots are taken, further variables are ignored: they read as 0 and writes
  to them are dropped.
- **Values** are uint16, stored little-endian (low byte first).
- **Addresses** in `READ` / `WRITE` are hexadecimal. A value needs 2 bytes, so the valid
  addresses are `0` to `size − 2`. Odd addresses are allowed; a value may straddle two pages.
- `READ` / `WRITE` may touch the symbol table; it is ordinary memory of the process.
- **Access violation:** an address past `size − 2` shuts the process down before the
  instruction changes anything. Its time and address are recorded, and `screen -r` prints
  `Process <name> shut down due to memory access violation error that occurred at <HH:MM:SS>. <0xADDR> invalid.`

Instructions themselves are not stored in emulated memory. Generated programs are rebuilt from
their seed whenever the process returns to a core (see section 4).

---

## Page Tables and Frames

`MemoryManager` keeps:

- `physical_`: one byte array of `max-overall-mem` bytes
- `frames_`: for each frame, whether it is used and which (process, page) it holds
- per process, a page table: page → frame index, or "not resident"
- `loadOrder_`: used frames in the order their pages were loaded (for FIFO)
- the backing store: (process, page) → the page's bytes

A process gets its page table when it is created, but **no frames**. Frames are only taken when
a page is first touched, and that only happens while the process holds a CPU core.

---

## Page Faults

Before an instruction runs, `Process::prepareLocked()` lists every address it will touch (its
variables' slots and any `READ` / `WRITE` address) and calls `MemoryManager::ensureResident()`:

1. If any address is outside the process, the result is a **violation**.
2. If every page is resident, the instruction runs.
3. Otherwise every missing page is loaded in **one page fault**, and the instruction does
   **not** run. The process keeps its core, the step is not counted as an executed
   instruction, and the same instruction is tried again on the next tick.

Loading a page:

1. Take a free frame, or evict one (below).
2. Copy the page from the backing store if it was paged out before, or fill it with zeros.
3. Record the frame in the page table and at the back of `loadOrder_`; count one **page in**.

If another core evicts one of those pages before the instruction runs, the access faults again
and the instruction restarts; nothing is changed until all of its reads have succeeded, so a
restart is always safe.

---

## Page Replacement (FIFO)

When no frame is free, the victim is chosen in FIFO order (the page loaded longest ago first):

1. pages of processes that are off the CPU, and the faulting process's own pages that the
   current instruction does not need;
2. otherwise, a spare frame of a running process that holds more than one.

A running process's **last frame is never taken**. The victim's bytes are copied to the backing
store, its page table entry is cleared, and one **page out** is counted.

When the process cannot get another frame for an instruction that needs two pages (for example,
a single frame in total), the bytes are accessed one page at a time, swapping pages as needed,
so it still completes.

## Memory and Dispatching

A process may only hold a CPU core while it owns at least one frame. When the scheduler
dispatches a process, `MemoryManager::reserveFrame()` checks for a frame: one it already holds,
a free one, one of a process off the CPU, or a spare of a running process. If there is one, the
process's page 0 (its symbol table) is loaded into it and the process runs. If not, the process
waits at the front of the ready queue and the remaining cores stay idle for that tick. When a
process leaves its core (SLEEP, RR preemption), its pages stay loaded but become evictable, so
the next process can take its frame.

With frames ≥ cores this never holds anything back. With fewer frames than cores, only as many
processes run as there are frames; with one frame, exactly one process runs and CPU utilization
is 1 / num-cpu.

---

## Backing Store File

The backing store is mirrored to **`csopesy-backing-store.txt`**, in the folder of the loaded
`config.txt`. It is rewritten every 10 ticks (and on exit) when it has changed, and holds every
page that is currently paged out:

```text
CSOPESY backing store
Page size: 256 bytes | Pages stored: 3

[p01 | pid 1 | page 0 | 0x0000 - 0x00FF]
0x0000: E8 00 3E 00 00 00 47 00 00 00 00 00 00 00 00 00
...

[p07 | pid 7 | page 3 | 0x0300 - 0x03FF]
(all zero)
```

A page leaves the file when it is loaded back into a frame. When a process finishes or is shut
down, its frames are freed and its pages are removed from the backing store.

---

## Reports

**`process-smi`** (main menu)

```text
--------------------------------------------
| PROCESS-SMI V01.00 Driver Version: 01.00 |
--------------------------------------------
CPU-Util: 25%
Memory Usage: 256B / 16384B
Memory Util: 2%

============================================
Running processes and memory usage:
--------------------------------------------
a         256B
--------------------------------------------
```

Used memory is the number of frames in use times the frame size. Each process listed holds at
least one frame; the number is how many bytes of frames it holds.

**`vmstat`**

| Line | Meaning |
|------|---------|
| total / used / free memory | Physical memory, frames in use, the rest |
| active / inactive processes | Processes on a core / waiting in the ready queue or sleeping |
| idle / active / total cpu ticks | Summed over cores: each core, each tick, is active if it holds a process (running, busy-waiting or paging), otherwise idle |
| num paged in / out | Pages loaded into frames / pages evicted to the backing store |

---

## Thread Safety

`MemoryManager` has one mutex and never calls back into a process or the scheduler, so it is
always the last lock taken: core threads go `Process` → `MemoryManager`, and the scheduler and
console go `Scheduler` → `MemoryManager`. The backing store text is built under the lock and
written to the file after it is released.
