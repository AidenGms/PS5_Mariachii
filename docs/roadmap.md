# Engineering roadmap and historical measurements

Mariachii aims to render accurately and meet the 16.67 ms frame budget for 60 FPS on PS5 Pro. The figures below describe specific builds, scenes and test windows. Performance across an entire session can vary. See the [performance audit](performance-audit.md) for the limits of earlier measurements.

---

## Milestones and PS5 Pro observations

| Stage | Status | Measured on PS5 Pro |
|---|---|---|
| **Phase 0** — PS5 Platform + 64 KiB Memory Core + RADV Zero-Copy | **DONE** (`f0d821c`) | `10.5 ns` `rdtsc` (`76×`), `59 GB/s` AVX2 `memcmp`, `7.3 µs/unit` 4T faults, RADV 1.4 `VK_EXT_external_memory_host` + `clflushopt` PASS |
| **Phase 1a–1b + 2a** — Shared-Cache A64 JIT + Lock-Free Microkernel + `NRO0` | **DONE** (`321efae`, `038c0d4`) | Shared direct-memory RX/RW cache (`compiles=1` across cores), `10.0 ns` inline `CNTVCT_EL0`, **`7,580` 1T / `29,470` 4T A64 MIPS**, `0.10–0.30 µs` `SVC 0x34`/`0x35` |
| **Phase 2b–2c** — Horizon CMIF IPC + LZ4 `NSO0` Loader + Core SVCs | **DONE** (`11de16a`, `fd4cacf`) | 1080p60 VideoOut + live DualSense + `fsp-srv`/`appletOE`/`time:u`/`set`/`audout:u`/`hid` |
| **Phase 3a–3d** — `VK_EXT_descriptor_buffer` + 4W CCX-1 Secondary CB + Zero-Copy WSI + MME64 | **DONE** (`c160114`..`8e008cd`) | Zero-copy `VK_KHR_swapchain` (`1920×1080 @ 59.94 Hz`), 4-worker parallel recording, 96-bit NX2 MME64 interpreter |
| **Phase 4a–4e** — SM86 SASS → SPIR-V 1.5 + `.lxtrace` Restore + MME64 Memoizer | **DONE** (`e988070`..`e56c5c7`) | `19.5 µs` SASS→SPIR-V, real Switch 2 game shaders compiled on RADV ACO, bit-exact MME64 execution |
| **Phase 5a–5d** — MME64 Zen 2 JIT + Multi-NSO + PFS0/RomFS + Tegra Block-Linear | **DONE** (`3da8836`..`5cc7dbb`) | `65` MME64 slots JIT-compiled (`3.63×` Stage 1 speedup), `rtld`+`main`+`subsdk0`+`sdk` loader, `5.32 GB/s` Tegra GOB deswizzle |
| **Phase 6–6b** — NVN2 HLE + Multi-NSO 3D Application Bring-Up | **DONE** (`c5160a5`..`5c61fd5`) | Workload A (`128–134` passes) boots through `nnMain()` to live `PresentClientBuffer` frames on PS5 Pro |
| **Phase 7** — Live SM86 Shaders, MME64, Descriptors, VBs/IBs, Depth, ASTC/BCn | **DONE** (`6079c40`) | First live SM86 graphics/compute shaders & textures executing on PS5 Pro RADV |
| **Phase 8a–8e** — Full-RGB 3D Rendering, 6-Core Kernel, HDR RTs, 3D/Cube/Array TICs, SSBOs, DualSense | **DONE** (`650be27`..`5268f71`) | Full 6-core interactive flow (Title → Menus → Selection → Live 3D Scene), 18 cbufs, depth pool, blend, primitive restart |
| **Phase 8f** — Break 16.67 ms (60 FPS) Live 3D Barrier on PS5 Pro | **DONE** (`5db84e3`) | Dropped live 3D frame time from **`65.40 ms` → `16.64 ms`** via O(1) caches, VLIW MME64 JIT, and GPU compute ASTC→BC3 |
| **Path B + 4-Pillar Tegra Graphics Accuracy** — Exact Maxwell3D State, Native Sparse 2D-Arrays, `RenderArea` Push Constants, UNORM WSI, `RenderEnable` | **DONE** (`0038b1a`, `b9bb2fc`) | Visually verified across all 118 1-FPS captures (`Boot` → `Background Map` → `Title` → `Menus` → `Selection Screens` → `Stage Preview` → `Live 3D Scene`); clean 165.2s / **6,210-present** run: **`avg30 = 13.15–15.73 ms`** (`gpu = 4.72–4.91 ms`), **0 crashes / 0 faults / 0 overflows / 0 fallbacks** |
| **Phase 9–13** — **Frame synchronization and visual checks** | **DONE** (`c26b60c`, `502622c`) | Deferred GPU semaphore flushing, guest snapshot barrier, WSI `TRANSFER_BIT` + per-image semaphores, and 7-window consecutive-frame live-gameplay burst verification (`f2701..f7210`): **`0/70` flickers**, **`0.00000` cyan**, pixel-perfect 1080p60 |
| **Phase 14–15b** — **Steady-state frame pacing, PGO and cold packer** | **DONE** (`c26b60c`, `502622c`, `fc8e884`) | Horizon LIFO `CoreSched` + `STXR` fix (0 64-frame stalls), CPU-5 WSI flip thread (`0.0 ms` acquire stalls), DualSense `scePadReadState` + A/B/X/Y mapping + input recorder, single-submit `{upload_cb_, primary_cb_}`, prio-384 Stage 2 workers, 2-bank zero-`WaitIdle()` static VB ring, early post-snapshot guest wakeup, basic-block MME64 JIT, lazy-committed 512 MiB JIT cache, hole-skipping zstd-1 cold packer (85s boot/active cutoff), refreshed full-session PGO. Verified 165s / **8,285–8,400 presents**: **`16.69 ms` median (60.0 FPS)**, **`11.63–11.89 ms` CPU**, **`5.10–5.32 ms` GPU**, **`21+` consecutive `0/30` drop windows**, **0 crashes / 0 OOM / 0 resets / `swap=0`** |
| **Phase 16** — Native 60 FPS RADV Frontend, Library Manager, Settings & Live HUD | **DONE** (`6800ad9`) | Ground-up GPU-accelerated 2D SDF Vulkan frontend (`ui/`), Library Manager, persistent `config.ini`, System Info, Animated Loader, `< 0.08 ms` live HUD |
| **Milestone 3** — Tier-2 Accuracy Fixes, Hardware GPU-Indirect BaseVertex/BaseInstance & Multi-Workload Bring-Up | **DONE** (`c6a4c0f`) | Scene-specific voxel and geometry fixes, hardware `vkCmdDrawIndexedIndirect` + SPIR-V `BaseVertex`/`BaseInstance` |
| **Milestone 4** — Multi-workload performance and developer tools | **OPEN** | Earlier Workload B measurements used the alternate mode. Main Game and Workload C Town still miss the frame budget. See the [hardware audit](performance-audit.md). |
| **Phase 17** — Tier-2 Function-Level SSA JIT + SSD AOT Code Cache + Broader Workload Matrix | **PLANNED** | Whole-function SSA + host regalloc, persistent SSD AOT block caches, broader NX2 compatibility |

---

## Next Focus: Phase 17 — Tier-2 SSA JIT, AOT Caches & Broader NX2 Compatibility

1. **Tier-2 Function-Level SSA A64 JIT:** Whole-function register allocation and inter-block constant propagation to expand guest CPU headroom further on heavy titles.
2. **Persistent SSD AOT Code Cache:** Save compiled A64/MME64 blocks at session end to eliminate first-run compilation overhead.
3. **Broader NX2 Title Matrix:** Extend live PS5 Pro verification to additional Switch 2 titles using the live TCP debug server, `.mframe` host replay, and host CTest suite.
