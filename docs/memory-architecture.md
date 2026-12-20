# Memory Architecture

Memory is the tightest resource on PS5 (~13.5 GiB shared pool for an NX2 title expecting 12 GiB) and the source of both hitches (faults/unpacks) and CPU overhead (`OnCPUWrite` lock contention). **PS5_Mariachii** designs the entire memory hierarchy around PS5's 16 KiB kernel page and 2 µs map / 40 µs unmap-mprotect rule.

## Virtual Address Map

| Virtual Range | Size | Purpose |
|---|---:|---|
| `0x2_0000_0000` | 4 GiB | RADV 32-bit window (shaders, descriptor buffers, push constants) |
| `0x40_0000_0000` | 256 GiB | `RADV_PS5_REGION_BASE` (Vulkan device allocations — never overlap!) |
| `0x81_0000_0000` | 4 MiB | Fixed packer/zero-stock staging window (cleanly above RADV's `0x40_0000_0000` VA range) |
| `0x82_0000_0000` | 16 GiB | Touch-backed guest DRAM backing store (`memory/guest_memory.cpp`) with hole-skipping zstd-1 cold packer |
| `0xa0_0000_0000` | 256 GiB | **Fastmem guest VA window** (`[r13 + guest_va]`) |

> **Live Status (`memory/guest_memory.cpp`):** `16 GiB` backing (`0x82_0000_0000`) + `256 GiB` fastmem (`0xa0_0000_0000`) + `4 MiB` staging (`0x81_0000_0000`) + hole-skipping zstd level-1 cold packer + lazy-on-demand `512 MiB` JIT cache (`4 MiB` initial commit, 64 KiB fragmentation fallback) are live on PS5 Pro, running large multi-module 3D workloads (`205,781` RomFS files / `21.70 GiB` cached index) with `0` OOMs and `swap = 0`.

## 16 KiB Alignment by Construction

In `PS5_Lichii`, retrofitting fastmem onto 4 KiB-aligned guest stacks, NSOs, and `svcMapPhysicalMemory` allocations required moving pages and maintaining `OwnPhysical` remaps. In **PS5_Mariachii**:
1. **NSO executables** are loaded at 16 KiB-aligned guest VAs (`0x8000_0000 + align_down(aslr, 16 KiB)`).
2. **Guest kernel allocations (`svcMapMemory`, `svcMapPhysicalMemory`, thread stacks)** allocate backing physical pages whose `(physical_offset & 0x3fff) == (guest_va & 0x3fff)` whenever possible, so the fastmem view maps directly without copying or moving pages.
3. **Fallback plain page table** (one 64-bit host-minus-guest displacement per 4 KiB page, `0` = slow path) handles only unaligned aliases and GPU-tracked pages.

## 64 KiB Unit Lifecycle (Per-Unit Locks)

Guest DRAM is managed in **64 KiB units** (~229k units for 14 GiB):
- **Unbacked:** Virtual range reserved (`sceKernelReserveVirtualRange`). First touch grabs a pre-zeroed 64 KiB unit from the **Zero-Unit Stock Helper** (512 units pre-mapped in staging) and maps it at the target address in **1 syscall (~2 µs)**.
- **Warm (Active):** Mapped `CPU_READ | CPU_WRITE` (and `GPU_READ | GPU_WRITE` if GPU-eligible).
- **Parked (Cold, RAM retained):** Replaced by a fixed `sceKernelReserveVirtualRange` over 64-unit batches (~23 µs for 64 units). Direct memory is retained; re-touching maps it back in **~2 µs** (no decompression, no `mprotect`).
- **Packed (Cold, compressed):** Compressed with zstd level 1 into an in-memory slab (~2.5:1 ratio); direct memory released back to the pool.
- **Swapped (Incompressible cold):** Written once by content hash to an SSD swap store (kept across launches; never write-and-rename mid-frame).

### Eliminating `PS5_Lichii`'s Trim Mutex Bottleneck
In `PS5_Lichii`, `commit_copy` and unpacking still serialized on a shared trim mutex (~70 µs floor per unit across 4 threads). In **PS5_Mariachii**:
- Each 64 KiB unit has a **64-bit atomic state word** (state + lock bit + pin tick / generation).
- Unpacking, warming, and SSD read-back operate **completely lock-free relative to other units**, allowing 4+ threads (guest cores + GPU pre-warmers) to fault and restore units in parallel with zero cross-unit contention.
- **GPU read-ahead:** Before any texture/buffer upload > 256 KiB (only *after* deciding the upload is actually needed, never before!), dispatch parallel pre-warming across helper threads.

## Lock-Free CPU-Write Tracking (Solving `OnCPUWrite`)

In `PS5_Lichii`, guest threads spent **1.28–2.4 ms/frame** on the critical path waiting on `buffer_cache.mutex` inside `OnCPUWrite` (~6.7 µs per write) because the GPU thread held that mutex through every draw.

In **PS5_Mariachii**:
1. **Pages tracked by the GPU stay permanently out of the fastmem window** (`Ps5WindowExclude` rule — zero `mprotect` syscalls when tracking starts/stops).
2. **Writes to GPU-tracked pages take a lock-free atomic fast path:**
   - Guest thread writes the bytes into guest RAM, then executes an **atomic OR** into a flat per-4 KiB-page dirty bitmap (`gpu_dirty_pages[page >> 6].fetch_or(1ULL << (page & 63))`) + bumps a per-region generation counter.
   - **Zero mutex acquisition on the guest thread.**
   - Only if the page is marked `GPU_MODIFIED_PENDING_READBACK` (rare: CPU reading/writing a page the GPU itself just wrote and hasn't flushed) does the guest thread synchronize.
3. The GPU engine consumes dirty bits at draw/batch boundaries without blocking guest CPU execution.
