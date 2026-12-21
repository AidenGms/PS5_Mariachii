# HLE Kernel, Timing & Threading

In `PS5_Lichii`'s live 60-fps race chain trace (`chain60.bin`), the non-JIT portion of the guest critical path took **~7.0 ms/frame**:
- Kernel / SVCs (434 calls): **1.58 ms** (dominated by `SignalToAddress` `0x35` at 0.465 ms / 3.20 µs per call, and `SleepThread` `0x0b` at 0.317 ms / 1.18 µs per call)
- Guest sleeps (62 calls): **1.32 ms**
- Cached memory writes (`OnCPUWrite`): **1.28 ms**
- Wait: IPC (4 calls): **0.95 ms**
- Ready without a core + yields: **1.76 ms** (0.40 ms host wake-up at 3.9 µs avg; 1.36 ms guest core-sharing)

**PS5_Mariachii** eliminates the unnecessary kernel/scheduling tax while keeping exact guest semantics.

> **Live Implementation Status (`kernel/microkernel.cpp`, `kernel/ipc_hle.cpp`, `src/live_bringup.cpp`):**
> - 6-core Switch 2 microkernel + lockless bucketed `SVC 0x34`/`0x35` (`WaitForAddress`/`SignalToAddress`, `0.10–0.30 µs`), `ArbitrateLock`/`Unlock`, `CreateThread`, `MapSharedMemory`, and `rdtsc` clocks (`10.5 ns` vs `818 ns` kernel).
> - Full CMIF/TIPC HLE for complex multi-module NX2 applications (`sm:`, `nx2:vi2`, `nx2:gpu`, `nx2:gsv`, `nx2:syncpt`, `nx2:vdec`, `nvdrv`, `fsp-srv` cached RomFS, `appletOE`, `hid` DualSense, `time:u`, `audren:u`/`audout:u`, `apm`, `pctl`, `acc:u0`, `ectx:aw`, `lm`).
> - **Important GPU Sync Note:** `nx2:gpu` syncpoint signaling and `nx2:vi2` `QueueBuffer` / `Present` handoff directly govern whether guest CPU threads can overwrite in-flight dynamic VBs/TICs before `ParallelRecorder` reads them (key focus of Phase 9).

## 1. Lockless User-Space SVC Fast Paths

A pure user-space HLE SVC on Zen 2 should take **200–500 ns**, not 3.2 µs:
- **`svcSignalToAddress` (`0x35`) & `svcWaitForAddress` (`0x34`):** Maintain a per-address-bucket spinlock/hash table (256 buckets, cache-line padded) instead of taking a global `KScopedSchedulerLock`. When `SignalToAddress` finds no waiters in its bucket (common case), it returns in **< 150 ns** with zero global lock contention and zero reschedule.
- **`svcArbitrateLock` / `svcArbitrateUnlock` / `svcSignalProcessWideKey`:** Same bucketed wait-queue fast path — avoid full kernel scheduler lock and context-switch checks when uncontended.
- **`svcSleepThread(0)` (Yield):** Fast-path check if another runnable thread of equal/higher priority exists on the same core; if not, return immediately without entering the scheduler lock.
- **`svcSleepThread(ns)` (Short sleeps, e.g. 20 µs):** Use calibrated `rdtsc` spin-wait for sleeps ≤ 50 µs on idle cores rather than blocking through host `nanosleep`/condvar timedwait.

## 2. Counter-Based Clocks Everywhere

- Wrap **both** `CLOCK_MONOTONIC` and `CLOCK_REALTIME` (anchored to the kernel clock once per second, never stepping backward) so no library, service, or RADV path ever pays the 826 ns `clock_gettime` syscall.
- Guest `CNTPCT_EL0` reads `rdtsc` inline inside JIT code.

## 3. Zen 2 Scheduling Without Hard Pinning

- `PS5_Lichii` proved that hard-pinning threads to specific logical CPUs (`scePthreadSetaffinity`) **hurt** performance (FreeBSD's scheduler balances Zen 2 SMT siblings better).
- Instead, use **three explicit priority bands** (`scePthreadSetprio`):
  1. **High:** 6 Guest Cores + GPU State Thread + GPU Recording Workers.
  2. **Normal:** GPU Submitter + Fencing Thread + Present + Audio.
  3. **Low:** Memory Packer + Zero-Unit Stock Helper + Shader Compiler Workers + Texture Transcoder.
- This guarantees background packing/compiling never preempts a critical-path guest or GPU thread while letting the OS spread active threads across physical cores.

## 4. HLE Service Boundaries

The add-on service can identify a local package’s base ID. Count and list return an empty inventory because the service cannot prepare or mount add-ons. A player profile or file on disk does not establish ownership. Preparation, mounting and unimplemented rights requests return unsupported. Both session and domain purchase managers report no purchase information and generate no purchase notifications. Test these boundaries with `mariachii_local_content_status`. The loader still combines local files automatically and cannot verify the right to use an additional layer.

- Use `PS5_Lichii` as the behavioral specification for Switch 2 (`nx2:*`) services (`nx2:vi2`, `nx2:gsv`, `nx2:gpu`, `nvdrv`, `fs`, `hid`, `audio`).
- **Async present decoupling:** Keep the presenting thread (`t30` / `vi2`) lightweight so it never blocks a guest worker core (in `PS5_Lichii`, `t30` was the #1 core-sharing blocker on its target core at 0.21 ms/frame plus 0.50 ms of kernel time).
- **Never write/rename on `/data` during gameplay:** Buffer save writes, shader caches, AOT caches, and texture store indices in memory and flush cleanly at session end (avoids PS5's ~2 s global `/data` I/O stall).
