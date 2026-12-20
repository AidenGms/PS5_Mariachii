# Lessons & Dead Ends from PS5_Lichii

Every item below was actually built, deployed, and measured on a **PS5 Pro** in `PS5_Lichii` (across Workload A and Workload C). Read this before designing any optimization in **PS5_Mariachii** so we never spend a week repeating a proven dead end.

## Proven Dead Ends (Do Not Repeat)

| Idea | Measured Result on PS5 Pro | Root Cause / Lesson |
|---|---|---|
| **Bolting a 4th `GPURender` thread onto a mutable single-threaded `video_core`** (both buffered `Nx2RenderFollower` and upstream Lichii #2425) | **Regressed +3 to +4 ms** (25.35 -> 29.37 ms; #2425: 25 -> 28–30 ms) | Per-draw hand-off + cross-thread heap allocs + Zen 2 CCX cacheline bouncing cost more than the work moved. Parallelism must be **batch-level (50–100 draws)** with flat POD arenas and read-only lock-free caches. |
| **Batching Vulkan queue submits (`DeferFlush` in `SignalFence`)** | Cut submits 38.5% (87.2 -> 53.6/frame), **frame time -0.06 ms** (noise) | RADV / `vk_worker` is 73% idle; Vulkan submission overhead is not a multi-ms bottleneck on PS5. |
| **Per-page `mprotect` on GPU-cached pages** | 146,000 syscalls/run at 26–43 µs each -> **+9 ms/frame** | Keep GPU-tracked pages permanently out of the fastmem window; never `mprotect` on hot paths. |
| **Unconditional JIT side-exits (blocks continuing past conditional branches)** | **Regressed +9 to +29 ms** summed JIT time (68 -> 77–99 ms) | Code bloat hurts Zen 2 L1I & op-cache (+64 dead bytes/block cost +15%). Use whole-function CFG/SSA compilation instead of duplicating fall-throughs. |
| **Hard thread pinning (`scePthreadSetaffinity`)** | Worse on every core pair tested (5.64–6.12 s vs. 5.22 s unpinned) | FreeBSD's scheduler balances Zen 2 SMT siblings better than static pinning. Use priorities, not hard masks. |
| **Large pages (2 MiB) for JIT caches or emulator heap** | No frame gain; heap doubled (1.8 -> 3.5 GiB) and OOM'd | Translation is not what the frame waits for; 2 MiB rounding wastes precious pool RAM. |
| **Longer spin-waits before sleeping (GPU split / guest cores / Vulkan worker)** | Worse or neutral (spins waste SMT throughput) | Short spins (≤ 100 µs on guest cores, short pause loop on ring) are already optimal. |
| **Draw templates kept across frames (Lichii #1447)** | Neutral twice (replay and live) | State comparison/validation overhead matched the savings. |
| **Zero-copy guest buffers *without* solving in-place uniform overwrites** | Correctness bug (caught in review) | Games overwrite small UBOs between draws while earlier draws are still in flight on the host GPU. Mutable uniforms *must* be snapshotted into a ring buffer at draw-parse time. |
| **Full LTO (`CMAKE_INTERPROCEDURAL_OPTIMIZATION`)** | Broke boot at 21 s | Validate ThinLTO per-library with automated boot tests rather than enabling full LTO globally. |
| **Lower resolution** | Zero frame gain | Host GPU (8–12 ms) is not the bottleneck, and quality loss is unacceptable. |

## Proven Big Wins (Carry Forward from Day 1)

| Lever | Measured Impact in `PS5_Lichii` |
|---|---|
| **256 GiB fastmem window** (16 KiB-aligned stacks, NSO, heap; GPU-cached pages excluded) | Cut Workload A guest CPU code on critical path in half (**26.7 -> 13.2 ms**) |
| **64 KiB touch-backed units + zeroed stock + parked cooling + zstd/SSD swap** | Took Workload C (large streaming open world) from OOM crash to 1.5–2 GiB free; faults down to **0.1–0.2 ms/frame** |
| **Custom AVX2 `memcmp` / `bcmp`** | 5–6× faster than PS5 system `memcmp` (which runs byte-at-a-time) |
| **Calibrated `rdtsc` `CLOCK_MONOTONIC`** | 826 ns -> 10.7 ns; removed 5–14% of samples across GPU & CPU threads |
| **BC7 disk texture store** | 4× less VRAM than ASTC->RGBA with full visual quality; read in 8 MiB chunks at 1.2 GB/s |
| **Profile-guided optimization (PGO)** | **-12%** on GPU trace replay |

## Hard-Won Lessons from PS5_Mariachii (PS5 Pro Visual & Runtime Bugs)

Every bug below was reproduced and root-caused directly on PS5 Pro in Workload A (`128–134` passes, `2,400–3,200` draws):

| Symptom | Root Cause | Permanent Rule / Fix |
|---|---|---|
| **Fullscreen solid `(0,0)` color overlays, 1px H/V streaks, broken SMAA** | Lichii's `BlitConstantsPass` lowers Switch 2 bank-24/17 constants to `RenderAreaLayout` push constants (`offset = 0`, 16 B), which Mariachii never declared or pushed → shaders divided by `0` and sampled `(0,0)`. | Always declare `48 B` `VkPushConstantRange` on every graphics/compute/mesh pipeline layout (matching `stageFlags`) and push `RescalingLayout` + `RenderAreaLayout` (`{pass.width, pass.height, 0, 0}`) on bind. |
| **Washed-out / milky 3D scenes while 2D black stayed black** | `vk_context.cpp` picked `VK_FORMAT_B8G8R8A8_SRGB` (`fmt=50`) for the WSI swapchain → double-gamma encoding on already-tonemapped frames. | Always prefer `VK_FORMAT_B8G8R8A8_UNORM` / `VK_FORMAT_R8G8B8A8_UNORM` (`fmt=44`) for WSI swapchains (matching Lichii `vk_swapchain.cpp`). |
| **Black backgrounds on Selection Menus & Stage Loading Screen** | Two bugs compounded: (1) NVN2 toggles `render_enable.mode` (`0x556`) to `0` (`False`) around suppressed clears — Mariachii ignored `0x556` and cleared `0x810fa00000` right after copying the scene into it; (2) `rt_pool_` retired unused slots after 45 frames (0.75 s), evicting frozen menu snapshots (`0x811e04d000`) 150 frames before the selection screen opened. | Default `regs_[0x556] = 1` (`True`), gate `ClearSurface` on `render_enable` (`0x556`) & `render_enable_override` (`0x651`), and keep `rt_pool_` retirement at `600` frames (10 s) so frozen snapshots survive while old scenes free VRAM before stage load. |
| **Wrong `ClearRect` coordinates breaking partial clears** | `stage1_front.cpp` read `regs_[0x360]/regs_[0x361]` (which is `CLEAR_COLOR_0`!) instead of `0x35B`/`0x35C` (`0x0D6C`/`0x0D70`). | Always verify Maxwell3D method indices against `PS5_Lichii/src/video_core/engines/maxwell_3d.h` (`ASSERT_REG_POSITION(field, byte_offset)` → `method = byte_offset / 4`). |
| **Frozen swapchain after ~2,500 frames (`DYN OVERFLOW`)** | `vtx_ring_` dynamic half overflowed during dense 3D race frames. | Sized `vtx_ring_` to `448 MiB` (`256 MiB` static with `WaitIdle()` reclaim + `2 × 96 MiB` dynamic) and `ubo_ring_` to `128 MiB` (`2 × 64 MiB`). |
| **`tex_cache` LRU thrashing vs. Course Load OOM (`svcBreak mod=1 desc=125`)** | Non-sparse cap of `1.4 GiB` thrashed mid-race, while `3.5 GiB` + `1800`-frame `rt_pool_` could exceed PS5 Pro's `12.00 GiB` Direct Memory during Course Load. | Balanced non-sparse cap to `2.25–2.75 GiB` (`2304 / 2560 / 2816 MiB`) with `600`-frame `rt_pool_` retirement: zero Course Load OOMs while preserving menu snapshots. |
| **Titles at 2x speed, menus at 120 FPS** | `param.json` declares high frame rate, so once the console offers 119.88 Hz the driver switches the output to it and flips on every vblank whatever mode the swapchain uses; titles pace on the FIFO flip, not on the 60 Hz vsync ticker. | When a 119.88 Hz mode is listed and a ~60 Hz mode is chosen, `vk_context.cpp` calls `wsi_videoout_set_flip_rate(1)` (each flip shows two vblanks). Check `presents=` per 2 s heartbeat (120 = 60 FPS) before blaming timing code. |
| **WSI `vkCmdBlitImage` scanout race & semaphore reuse** | `pWaitDstStageMask` only waited at `COLOR_ATTACHMENT_OUTPUT_BIT` (so `vkCmdBlitImage` at `TRANSFER_BIT` raced HDMI scanout), `target_image` transitioned at `TOP_OF_PIPE`, and 3 swapchain images shared only 2 `render_done_sems_`. | Always wait on `TRANSFER_BIT \| COLOR_ATTACHMENT_OUTPUT_BIT`, transition `target_image` (`UNDEFINED → TRANSFER_DST_OPTIMAL`) right before the blit, and index `render_done_sems_[swap_idx % kMaxSwapImages]`. |
| **Blocking `PresentClientBuffer` until `ResolveDrawTextures` finishes** | Serialized guest CPU (~8 ms) behind GPU resolve (~12 ms), regressing steady-state 60 FPS → ~33 FPS (`dt = 29 ms`) without solving guest-side ring reuse. | Keep `kFramesInFlight = 2` async overlap; snapshot mutable guest resources at `SubmitGpfifo` parse time rather than stalling `Present`. |
| **Testing `RADV_DEBUG=nodcc` for SMAA corruption** | DCC was NOT the cause; disabling DCC only wastes memory bandwidth. | Never disable RADV DCC as a speculative workaround — prove the first failing pass first. |
| **1-FPS screenshots hiding 60 Hz flickering** | Sampling 1 frame/sec (`capture.flag`) only catches 1 in 60 frames, missing alternating-frame or 1-frame synchronization flickers that look severe on a live 60 Hz TV. | Always use **consecutive-frame burst captures** (`/data/mariachii/burst.flag`, 16–30 back-to-back frames) when investigating flicker or frame-to-frame instability. |

---

## Benchmarking Rules for PS5_Mariachii

Live multi-agent gameplay runs in `PS5_Lichii` had ±2 ms run-to-run variance (from AI simulation, dynamic spawns, and 2,800 dynamic 30/60 fallback switches per run), which hid 0.5–1.5 ms gains. Build deterministic benchmarks from day one:
1. **Gameplay GPU Trace Replay (with copy-on-write snapshot blob eviction):** Records an actual gameplay window (not menus!) and replays it deterministically on the PS5 Pro with **< 1% (~0.1 ms) variance** for all GPU changes.
2. **Solo Time-Trial / Deterministic Input Replay held in 60 fps mode:** Eliminates AI/item RNG and 30/60 fallback toggling for live end-to-end A/B tests.
3. **Component-level metrics always reported alongside wall-clock frame time:**
   - GPU CPU ms/frame (per stage: State, Workers, Submitter)
   - Host GPU busy ms/frame
   - Summed 6-core JIT ms/frame
   - Chain-trace critical path breakdown (game code, kernel/SVC, writes, ready, GPU wait)
4. **Never bake measurement overhead into release baselines:** Keep `-fno-omit-frame-pointer` and per-drain timers gated to profiling builds.
