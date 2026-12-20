# System Architecture

**Mariachii’s runtime was designed for PS5 and PS5 Pro.** The project implements its own execution engine, kernel, memory manager and renderer. It integrates code from PS5_Lichii, including shader translation and texture work by Eden, the yuzu Emulator Project and earlier contributors. See the [component notices](../NOTICE.md) and [file credits](../LICENSES/Lichii-history.txt).

![Mariachii’s game loader, CPU and kernel, guest memory, parallel renderer and three-stage graphics pipeline](artwork/architecture.svg)

The [CPU translator](cpu-jit.md) shares compiled code across six emulated cores. The [kernel](kernel-and-threading.md) schedules game threads and handles system services. The [memory manager](memory-architecture.md) maps guest addresses and tracks writes.

The [graphics pipeline](gpu-architecture.md#frame-ownership-and-overlap) decodes commands in order and groups them into batches. The renderer and three helpers record commands in parallel. The renderer combines their work into one ordered submission. When the active frame’s data is protected, the producer can parse commands for the next frame during recording.

## Measured Frame Budget (60 fps = 16.7 ms, Workload A on PS5 Pro)

The table records a historical development run. Its timings apply to the sampled scenes and build. They do not establish sustained performance on other software, releases or hardware.

| Scene / Subsystem | `PS5_Lichii` (Workload A @ 60 mode) | `PS5_Mariachii` (Verified `fc8e884`, 165s / 8,285–8,400 presents) | Primary Mechanism |
|---|---:|---:|---|
| **Menus / Selection Screens** | ~16–20 ms | **2.85–3.08 ms** CPU (`16.68 ms` locked VSync) | Lockless SVCs + Horizon LIFO `CoreSched` + O(1) caches |
| **Live 3D Scene (Steady-State, ~2,300 draws / 128 passes)** | 25–26 ms (~38–40 fps) | **`16.69 ms` median** (`avg_cpu = 11.63–11.89 ms`, `21+` consecutive `0/30` drop windows) | Basic-block MME64 JIT + prio-384 4W CBs + single-submit async uploads + early post-snapshot wakeup + PGO |
| **Heavy 3D Pack Scenes (`2,500–3,598` draws)** | 28–32 ms | **`16.75 ms` median** (`avg_cpu = 13.55 ms`, `avg_gpu = 5.10 ms`) | 2-bank zero-`WaitIdle()` static VB ring + `384 MiB` SSBO pool + `VK_EXT_descriptor_buffer` |
| **Host GPU (RDNA Pro via RADV)** | 8–12 ms | **5.10–5.32 ms** | `VK_KHR_dynamic_rendering` + zero-copy UNORM WSI + native sparse 2D-arrays + DCC |
| **Stage 1 Parse / VB / Tex / 4W Record** | ~21 ms (single core) | **~4.5 ms** parse + **~1.1 ms** VB + **~3.3 ms** tex + **~1.7 ms** 4W rec | Flat POD `DrawPacket`s + `128 MiB` UBO ring + `544 MiB` 2-bank VB ring |

<details>
<summary>Historical PS5 Pro measurements</summary>

This overview preserves the early reference runs from the project README. Use the [gameplay audit](performance-audit.md) for the workload definitions, subsequent results and limitations. For current resource sizes and synchronization rules, see the [GPU architecture](gpu-architecture.md).

| Reference run | Observations |
|---|---|
| Workload A, three runs at 128–134 passes and 2,400–3,200 draws | Mean frame times of 16.68, 16.71 and 16.69 ms. The runs recorded 0, 1 and 0 stalls over 100 ms respectively. CPU time ranged from 9.8 to 11.2 ms and GPU time from 5.1 to 6.0 ms. |
| Workload B, main mode, presents 9060–9510 | 33.37 ms at swap interval 2, with about 5.6 ms of GPU work. The lighter alternate mode exercises a different workload. |
| Warm caches | Indexing 3,482 graphics shaders and 174 compute shaders took 1.5–1.9 ms. Dynamic vertex input reduced the pipeline count from 1,831 to about 1,022. |
| Texture uploads | Batched ASTC to BC3 conversion brought suspension time from 721 to 18.7 ms across 600 submissions. |
| Guest CPU | 7,580 MIPS on one thread and 29,470 MIPS on four. Inline counter reads took 9.9–10.3 ns. |
| Memory operations | Block-linear deswizzling reached 5.32 GB/s and AVX2 `memcmp` reached 59–60 GB/s. |

</details>

## Thread Topology Across 13 Logical CPUs

PS5 Pro exposes 13 logical CPUs (`cpu_mask=0x1fff`, ~6.5 physical Zen 2 cores across two 4-core CCXs). Hard thread pinning hurt performance in `PS5_Lichii`, so Mariachii keeps guest cores and 4 Stage 2 CCX-1 recording workers cleanly separated via priority bands (`scePthreadSetprio`):

| Tier | Threads | Count | Role |
|---|---|---:|---|
| **Critical (High prio)** | Guest Core 0–5 | 6 | Run guest A64 threads via shared `512 MiB` RX/RW A64 JIT cache |
| **Critical (384)** | Frame producer | 1 | CPU 12 parses GPFIFO and MME64, seals the arena and plans geometry |
| **Critical (384)** | Renderer | 1 | The renderer runs on CPU 9 or 11, owns resource resolution, runs worker 0 inline and submits graphics commands |
| **Critical (384)** | Recording helpers | 3 | CPUs 1, 5 and 7 join the renderer for a total of four workers |
| **Normal** | WSI Present | 1 | Zero-copy `VK_KHR_swapchain` present |
| **Normal** | Audio / HID / Timers | 1–2 | HLE `audren:u` / `audout:u`, DualSense `scePadRead`, `rdtsc` timing |
| **Low (Background)** | Memory / Cache Helpers | 1–2 | Must never preempt critical-path cores during active frames |

## Reuse vs. Build-From-Scratch Boundary (4-Pillar Semantic Layer)

Mariachii keeps its own 60 FPS parallel PS5-native runtime while reusing **pure Tegra math, register semantics, and shader translation** from `PS5_Lichii`:

| Component | Strategy | Location |
|---|---|---|
| **PS5_Mesa (RADV + ACO) & PS5_Vulkan** | **Our open-source companion repos** (`libvulkan_radeon.ps5.a` + open runtime/packaging) | Open-source PS5 RADV (`VK_EXT_descriptor_buffer`, `VK_KHR_dynamic_rendering`, `VK_KHR_display` WSI, native sparse residency) + `PS5_Vulkan` open `libc.prx` stub/title packaging |
| **Tegra Register & Format Semantics (Pillar 1)** | **Reuse pure rules from Lichii** | `gpu/tegra_regs.h`, `gpu/stage1_front.cpp`, `shader/pipeline_cache.cpp` |
| **Tegra Block-Linear Math & Sparse Textures (Pillar 2)** | **Reuse pure math + PS5-native GPU ASTC/BC3 & sparse** | `gpu/tegra_swizzle.{h,cpp}`, `gpu/texture_cache.{h,cpp}`, `gpu/astc_gpu_shaders.h` |
| **Shader Recompiler** | **Reuse Lichii's SM86 SASS → SPIR-V 1.5** | `shader/lichii_sass_bridge.{h,cpp}` (feeds RADV ACO directly via `shader/pipeline_cache.{h,cpp}`) |
| **GPU Parallel Engine (Pillar 3)** | **Built from scratch for PS5 Pro** | `gpu/stage1_front.*`, `gpu/mme64_jit.*`, `gpu/parallel_recorder.*`, `gpu/ubo_ring.*` |
| **CPU JIT** | **Built from scratch** | `cpu/a64_jit.*`, `cpu/x64_emitter.*`, `cpu/jit_memory.*` (shared `512 MiB` RX/RW cache) |
| **Memory & HLE Kernel / Services** | **Built from scratch (Lichii as behavioral spec)** | `memory/guest_memory.*`, `kernel/microkernel.*`, `kernel/ipc_hle.*`, `loader/*` |

## Actual Directory Structure

```text
PS5_Mariachii/
├── AGENTS.md                 # Contributor & AI agent rules, golden laws, debugging & anti-patterns
├── CMakeLists.txt            # Top-level PS5 Payload SDK + RADV + Lichii shader_recompiler build
├── docs/                     # Architecture blueprints, platform facts, lessons & roadmap
├── platform/ps5/             # Open Payload SDK bindings, rdtsc clock, AVX2 memcmp, pad, videoout, toolchain
├── memory/                   # 256 GiB fastmem window (0xa0_0000_0000), 16 GiB backing (0x82_0000_0000)
├── cpu/                      # Shared-cache A64->x64 JIT, x64 emitter, RX/RW direct-memory allocator
├── kernel/                   # 6-core Switch 2 microkernel, lockless SVCs, CMIF/TIPC HLE (nx2:vi2/gpu/gsv/vdec/fs/hid/audio)
├── loader/                   # Multi-NSO (rtld+main+subsdk+sdk), NRO0, NUP/PFS0, cached Virtual RomFS
├── gpu/                      # Stage 1 MME64 JIT, Tegra regs/swizzle, 4W ParallelRecorder, TextureCache, GPU ASTC/BC3, VkContext
├── shader/                   # Lichii SM86 SASS -> SPIR-V 1.5 bridge, SPIR-V builder, RADV ACO PipelineCache
├── src/                      # Entry point (main.cpp), retail bring-up (live_bringup.cpp), phase self-tests
└── tools/                    # build.sh, run.sh, link-title.sh, pull_shots.py, test NSO/NRO builders
```
