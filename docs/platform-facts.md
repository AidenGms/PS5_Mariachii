# PS5 / PS5 Pro Platform Facts

Every number below was measured directly on a PS5 Pro running the open PS5 Payload SDK and our open-source `PS5_Mesa` (RADV) and `PS5_Vulkan` companion stacks. All subsystems in **PS5_Mariachii** must be designed around these exact facts rather than PC/Linux assumptions.

## Hardware

- **CPU:** 8-core Zen 2 class (two 4-core CCXs, 4 MiB L3 per CCX), x86-64, AVX2, FMA, CLFLUSHOPT, invariant TSC (~1.596 GHz).
- **Logical CPUs visible to title:** 13 (`scePthreadGetaffinity` mask `0x1fff` — ~6.5 physical SMT cores).
- **Memory:** Unified GDDR6 shared between CPU and GPU. Title direct-memory pool on PS5 Pro is **13.19 GiB** stock, and **12.81 GiB** (`13,120 MiB`) with `platform/ps5/sce_sys/param.json` configured for `flexibleMemorySize = 768 MiB` (FW 13.60+ dual-view JIT headroom), `cpuPageTableSize = 128 MiB` (`32,768` CPU page tables, 4× default), and `gpuPageTableSize = 64 MiB` (`16,384` GPU page tables). Shared across guest DRAM, textures, shaders, JIT caches, emulator heap, and RADV.
- **FW 13.60+ JIT Portability:** On firmware 13.60+, direct memory cannot execute (`sceKernelMprotect(R+X)` silently demotes to `R`). `cpu/jit_memory.cpp` tries lazy-on-demand direct-memory RWX first (FW 10.01) and automatically steps down (`512 → 384 → 256 → 128 MiB`) via `sceKernelJitCreateSharedMemory` (`PS5_EXEC_DUAL_VIEW`) from the `768 MiB` flexible-memory pool.
- **GPU:** RDNA-class Pro GPU driven via our open-source `PS5_Mesa` (RADV + ACO) driver and `PS5_Vulkan` runtime over the open payload SDK's AGC submission layer. Host GPU is fast (**3.8–6.0 ms/frame** measured across Workload B and Workload A at full 1080p) and is **not** the 60 fps bottleneck.
- **Console FTP Quirks:** The PS5 FTP server (`port 2121`) rejects `NLST` (`502 Command not recognized`). Always download or delete `/data/mariachii/*` files by exact path (`RETR` / `STOR` / `DELE`), or parse `saved /data/mariachii/...` lines from the run log (as `tools/pull_shots.py` does).

## FreeBSD-Derived Kernel Costs

| Operation | Measured Cost | Design Rule |
|---|---|---|
| `sceKernelMapDirectMemory` (fixed, 16 KiB) | **1.6–2.1 µs** | Map freely (e.g., warming parked units, zeroed stock). |
| `sceKernelMprotect` (to more access) | **26 µs / call** (size-independent) | Never `mprotect` per-page on hot paths. |
| `sceKernelMprotect` (to less access) | **43 µs / call** (64 pages = 52 µs) | Only batch in large ranges on background threads. |
| `sceKernelMunmap` (16 KiB) | **40–54 µs / call** | Unmap rarely; use fixed `sceKernelReserveVirtualRange` to park memory without losing VA reservation. |
| `sceKernelReserveVirtualRange` (fixed over mapping) | **3–46 µs** (64 units = 23 µs) | Use to park cold units while retaining direct memory and VA ownership. |
| `clock_gettime(CLOCK_MONOTONIC)` | **826 ns / call** (real syscall) | Always replace with calibrated `rdtsc` (~10.7 ns). |
| Large pages (2 MiB aligned, both ends) | 10–18% faster scattered reads | Useful for large static ranges; do **not** force 2 MiB alignment on small heap segments (doubles heap footprint). |

## Virtual Address Space Layout

- **GPU-accessible VA limit:** `< 2^47` (`0x8000_0000_0000`). CPU VA == GPU VA in `PS5_Mesa`.
- **RADV 32-bit window:** `0x2_0000_0000` (4 GiB) — used for shader code, descriptor sets, push constants, and vertex-buffer descriptors.
- **RADV device-memory region:** `0x40_0000_0000` (`RADV_PS5_REGION_BASE`, 256 GiB).
- **Direct memory mapping range:** `~0x10_0000_0000` to `~0x100_0000_0000`. Note: fixed reservations replace whatever was previously reserved there, so our guest DRAM and fastmem window **must never overlap** `0x40_0000_0000..0x80_0000_0000`.
- **Recommended Mariachii layout:**
  - `0x80_0000_0000` up: Touch-backed guest DRAM + staging ranges.
  - `0xa0_0000_0000` (256 GiB): Fastmem guest VA window (covers full 38-bit NX2 user address space including heaps at `0x21_xxxx_xxxx`).

## Cache Coherency & RADV Winsys

- **Direct memory is CPU-cached (WB) and NOT automatically GPU-coherent:** `PS5_Mesa` explicitly runs `clflushopt` + `mfence` (`radv_ps5_cpu_flush`) before GPU reads of CPU-written memory (and after GPU writes before CPU reads).
- **`VK_EXT_external_memory_host` (`radv_ps5_buffer_from_ptr`):** Implemented in `PS5_Mesa`. Any 16 KiB-aligned CPU pointer `< 2^47` with `GPU_READ | GPU_WRITE` protection can be imported as a `VkBuffer` at its exact CPU virtual address (`bo->base.va == (uint64_t)ptr`).

## Toolchain & Standard Library Quirks

- **`thread_local` is emulated (`__emutls_get_address`):** Every read is a function call. Never use `thread_local` in hot loops; pass explicit thread/context pointers.
- **System `memcmp` is byte-at-a-time (5–6× slower than 32-byte AVX2):** Link our own hidden `memcmp` and `bcmp` across the entire executable (including RADV).
- **System `memcpy` is fast; `rep movsb` is very slow** (8 KiB: 140 ns vs. 1,196 ns).
- **Storage (`/data`) stalls:** A write + rename on `/data` stalls all file I/O across every thread for ~2 s. Never save caches/configs mid-gameplay; flush only at session end. Read large files with the native syscall in 8 MiB chunks (~1.2 GB/s ceiling).
- **Frame pointers:** Omit `-fno-omit-frame-pointer` in Release builds (reserve it for sampling builds only).
- **LTO:** Full LTO broke boot in `PS5_Lichii`; validate ThinLTO per-library with automated boot tests before adopting.
