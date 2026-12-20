# Gameplay engineering log

The target is native output at the guest's intended cadence, with each new frame shown at the expected display interval. None of the samples below proves that all scenes meet this target. See [the earlier audit](performance-audit.md) for the historical runs, including the limitations of the 30-frame window summaries.

## 2026-12-12 · Baseline

Independently reanalyzed the private logs. Workload B stationary runs measured 35.46 and 50.86 FPS. In motion, presents 3660–7200 of repro_b3 measured 34.82 FPS. Of 119 sampled endpoints, 53 had at least 8,500 draws. The selected windows averaged 30.85 FPS, with median Stage 1 at 8.62 ms and 52,071 macro calls at the sampled endpoints. Workload C in repro_c3 measured 59.69 FPS in moving Forest with nine reported drops, then 4.37 FPS for 123.56 s in moving Town after repeated transitions. Reported individual swap waits reached 941.94 ms. Eight slow logged destination pins account for only 5.70 s of that interval. Overwrite handling alone cannot explain the slowdown.

The previous capture reader could not place 4,352 storage bytes in B or 49,344 in C. The bytes were present and zero in the archived buffer payloads. Three B and eleven C ranges crossed holes or padding in the CPU mappings. The live GPU views and CPU pages have different ownership. Replaying one by writing it into the other can corrupt aliases. Keep the old reader strict and validate the v4 pool offsets separately.

## Host findings and procedures

- The v4 stream saves fenced image history, storage views at pool offsets, ordered CPU patches, packet data and guest pages, binding identities, intermediate samples, the same present before the performance overlay, and used texture views with mip and sparse data. Checksums cover the resource sections. The receiver publishes only a complete stream. A negative coverage test, a failed reference comparison and a nondeterministic replay are separate failures.
- The generated two-present GPU history application provides 9,600 indirect draws, 800 dispatches with eight write targets each, 6,400 disjoint storage ranges and one dependency on a previous render target. Color probes and all 2,073,600 RGB pixels are checked. This is a resource lifetime test. Its guest instruction mix does not establish hardware throughput.
- Software Vulkan passed the original indirect path. On a desktop RTX 3080, one run rendered only 999,471 nonblack pixels. A captured replay recorded 5,312 rejected draws while reporting 4,288 of 16,777,216 budget units used. The prior shader retried a global reservation 64 times and lost entire groups of 64 draws under contention. Direct consumption of plain indirect draws and per-command bounds checks for indexed draws and compute dispatches restored the full image on five replays with zero differing RGB pixels between restored runs. Replaying the old, broken reference still fails the live comparison as expected.
- The Linux residency test injects cold pages, partial and failed overwrites, alias reuse, concurrent restoration, stale snapshots, corrupt compressed input and near exhaustion of the shared physical pool. Physical allocation on the host is simulated.

Run locally from the project root, keeping all diagnostic outputs in private scratch storage.

```bash
./tools/build_ounce_roms.sh
cmake -S host -B build-host -G Ninja
cmake --build build-host -j"$(nproc)"
ctest --test-dir build-host --output-on-failure
VK_LOADER_LAYERS_DISABLE=VK_LAYER_DUAL3080_offload VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation ctest --test-dir build-host -V
PS5_PGO=off ./tools/build.sh
PS5_PGO=use ./tools/build.sh
```

## Measuring an active route

Verify the intended gameplay state before starting. Enter Main Game with A and Continue with A on B. Use the System Load control for C, preserving the existing save list. After the route, allow asynchronous presents to retire before exporting. Keep all visual probes outside the timed interval. The example uses a new name in a private directory.

```bash
umask 077
export PS5_HOST=192.168.50.115
export MARIACHII_RUN_DIR="$HOME/.local/state/mariachii/runs"
R="$MARIACHII_RUN_DIR"; C="$HOME/.local/state/mariachii/captures"
mkdir -p "$R" "$C"
name="sample_$(date +%s)"
sha256sum dist/PPSA99020/eboot.bin > "$R/$name.sha"
python3 -u tools/debug_client.py motion --cycles 16 --route sweep > "$R/$name.motion"
sleep 1
python3 tools/debug_client.py timeline --out "$R/$name.bin"
python3 tools/frame_metrics.py "$R/$name.bin" --motion "$R/$name.motion" --min-draws 8500 \
    --build-sha256 "$(cut -c1-64 "$R/$name.sha")" --workload B --scene "moving cave" \
    --input "motion --cycles 16 --route sweep" --csv "$R/$name.csv" --json > "$R/$name.json"
python3 tools/debug_client.py burst 16 --out "$C/$name"
python3 tools/compare_burst.py "$C/$name" --exclude 0 0 170 95
python3 tools/debug_client.py capture_mframe --out "$C/$name.mframe"
build-host/mariachii-host-tests "$C/$name.mframe"
build-host/mariachii-replay "$C/$name.mframe" --coverage --expect-complete --manifest "$C/$name.tsv"
build-host/mariachii-replay "$C/$name.mframe" --repeat 3 --expect-stable --expect-complete \
    --expect-reference --expect-nonblack --pass-compare --reference-out "$C/$name.reference.png" \
    --diff-out "$C/$name.delta.png" --out "$C/$name.replay.png"
```

A plain `--repeat N` measures warm reuse. `--restored` rebuilds the captured resource state before each render. `--expect-stable` requires at least two renders and checks exact RGB and sample equality between them. `--expect-reference` requires matching bindings, sampled pass data and RGB against the recorded output. The difference image multiplies maximum channel error by eight for visibility. This scaling has no effect on the check.

## First hardware series with the per-present recorder

Build `b02f7f917bf7f5d11735d9d84f291ef49c91d17105df4a7c011b4d5484c729ab` used PGO. The [full measurement tables](measurements/movement-01.md) give the distributions, sample counts, input hashes, overlap, memory, swap activity and texture rates. Every segment below ended with a 16-frame consecutive burst. These are diagnostic runs with separate post-segment captures. Captures pause the emulator and can influence memory headroom before subsequent measured segments.

| Segment | Movement | Complete intervals | Display FPS | Missed / comparable | Longest observed display interval |
|---|---|---:|---:|---:|---:|
| B cave | 16 sweeps, ended facing a wall | 4,643 | 36.15 | 82 / 4,548 | 183.55 ms |
| B cave | 16 arcs, clear view | 4,174 | incomplete | 173 / 3,952 | 50.08 ms |
| C Forest | 5 arcs | 2,399 | 59.82 | 4 / 2,399 | 50.10 ms |
| C Town | 6 arcs | 1,334 | 28.25 | 694 / 1,334 | 517.15 ms |
| C Forest reload | 6 crosses | 284 | 5.99 | 267 / 284 | 984.33 ms |
| C Town reload | 24 arcs | 1,360 | 7.08 | 1,203 / 1,360 | 2,802.79 ms |

- B requested intervals of one, two and sometimes three refreshes. The sweep included 2,737 high-draw intervals averaging 29.66 displayed FPS. The open route had 3,169 high-draw intervals and averaged 31.79 guest FPS for those intervals, with 32.52 guest FPS overall. One missed flip marker invalidated two display intervals. Neither B route needed swap. On the second route the median CPU path was 24.01 ms, with median useful next-parser overlap of zero. First queued work arrived a median 12.70 ms after the window opened. Three separate live profiles during motion showed several thousand GPU-written ranges drained per frame.
- C used the first existing save, then System Load to switch to the second, back to the first and then to the second again. Two 16-frame bursts after Forest and Town reloads captured white surfaces, loss of distant detail and changes in lighting. A separate screenshot showed the gray minimap on the console after reloading. The timed final Town route included 2,823 disk reads, 6,365 writes and 1,666 texture evictions. Aggregate read time was 81.81 s across threads. The slowest observed read in the session exceeded 940 ms. Separate moving profiles after this route spent 264–313 ms in serial resource resolution, with 332–434 texture misses forwarded by parallel workers. Even frames with no disk activity could be slow.
- At one pressure sample near present 17,594, physical usage was 13,095.78 MiB out of 13,120 MiB. Guest backing accounted for 7,071.69 MiB, packed backing 492 MiB, SDK 1,466 MiB, RADV 4,014.09 MiB and presentation 50 MiB. The remaining 2 MiB were outside the tracked allocations. The 24.22 MiB free space was divided among 570 ranges. Its largest range was only 48 KiB. Physical samples and cached per-present gauges have distinct update times.
- Post-run cache diagnostics exposed an active 975 ms write and rename during the original session. The replacement defers pipeline persistence to shutdown and keeps a bounded set of compressed shader additions. The debugger now requests kernel stop to let workers join and caches flush. The new cache pair uses separate versioned files.

## Replay and regression findings

A v4 Town frame at present 10,124 occupied 744.51 MiB on the wire and took 38.53 s to capture. The host restored the scene but lacked depth shading and part of the HUD. All sampled shader pairs validated. The first raw sample mismatch was a small FP16 difference in pass 3. All 16 probes differed in the depth downsample at pass 32. Its source depth had been captured, but draw 1,923 used texture descriptor index 0x611e, outside the old 0x4000-entry range. HUD indices also exceeded that range. The binding diagnostic found 5,332 newly substituted views across draw and compute storage and images. The pass readback alone did not expose why.

The `texture_stream --high-tic` control reserves 16,384 array views before drawing. With the old capture every one of 12 sampled bindings was lost and all 2,073,600 pixels differed. Recording the actual CPU pages touched during resolution restored the 12 bindings and the exact image in the host regression. A separate B capture was missing 942 bytes of direct indices because a still-bound host slice could outlive a deduplication key. Record the union of actual draw offsets and lengths, including older references. New hardware captures must independently verify both corrections.

The expanded host suite exercises 192 color and depth attachments, cube faces and mip views, a dynamically indexed array, scene replacements and a 9,408-draw case with 47,055 steady-state macro calls. It detected a depth slot limit at tile 63, a vector texture register decode error, a missing warm compilation input and a conversion-mode issue. The MME differential suite found two independent JIT errors. DWRITE exposed a scratch offset as an ALU output. A taken branch at a continuing loop end overrode the counted back edge. Both minimal cases now pass against the interpreter.

## Direct Town loads and manual movement

The [three movement runs](measurements/town-direct.md) used 24 cycles of arcs with both sticks. The first includes a diagnostic capture before the timed section, allowing additional background reclaim. The other two include early screenshot samples. Each run ended with a separate 16-frame burst. The first two runs averaged 47.62 and 47.37 displayed FPS. The third averaged 47.29 guest requests per second and lacks six complete display intervals. None of those measured sections recorded a swap operation or an eviction.

The first direct load showed white streets and bright green foreground shading. A subsequent load waited for queued graphics pipelines before vertex slicing. Cold draws were resolved again after publication. The log recorded 1,289 pending draws at present 1,878, with 152 pipelines published and zero unresolved. Vertex preparation including pipeline work took about 2.75 s on that first heavy present. The next visible samples had normal foreground shading. A separate control exercises command-buffer allocation failure during begin and end, recording the affected chunk on the primary command buffer with query boundaries intact.

The third build restored the top mip of a 1365×1365×90 array and processed required layers across multiple upload batches. A second size check silently counted Vulkan tile padding against the logical payload limit. It stopped at 80 layers and reported nothing pending. A new 1152×1152×176 host control reproduced the error at 163 layers on NVIDIA. Charging physical tiles as they bind let all 176 layers become resident before the first present. The next console load bound all 90 layers with 11 mip levels and 286.875 MiB of physical tiles. Some early samples differed in distant lighting. The evidence does not establish complete frame-to-frame accuracy.

The [first manual run](measurements/town-manual.md) used direct controller input after loading. It covers presents 2,191 through 12,930, including movement, pauses and direction changes. A timeline export during the run is included. There is no recorded controller trace, so these intervals cannot establish a paired speedup against the scripted routes. Of 43 display intervals above 50.5 ms, 42 included at least 1 ms of accumulated pipeline compilation. Totals include concurrent workers. The sole background swap write completed at present 2,955 with 737.74 ms of storage time and a 16.71 ms display interval. No demand reads occurred. The 600.33 ms worst display interval was at present 2,531. There were 69 evictions, two reuploads and a minimum sampled free capacity of 240.33 MiB.

The next build shares queued cold pipeline work between the existing compiler and the submitting thread when memory permits. Helpers also snapshot deferred constants while the submitter groups vertex intervals. They join before the next parallel job, with the guest still blocked. This moves part of the reported resolve time into the vertex stage. Compare the combined time and exposed CPU interval. Direct straight-line macros use constant FIFO offsets with zero on exhausted input. Branches and DMA retain the dynamic cursor. Outside transitions, speculative writes now use the same 224 MiB threshold during early and later gameplay. Emergency reclaim remains independent.

### Combined build on hardware

The second entry in the [manual measurements](measurements/town-manual.md) covers the combined build. PS5 Pro confirmed the same full 90-layer array. Both PS5 builds compiled without warnings. All 42 Linux tests passed on software Vulkan and NVIDIA with validation on the latter. The native macro differential test covered 539 programs and 2,122 calls.

The manual sample at presents 2,401–3,510 averaged **44.71 displayed FPS** with 297 misses in 1,110 intervals. The peak display interval was 450.45 ms at present 2,687. Compiling pipelines accounted for 37.7 ms of reported aggregate work during that interval, so attributing the entire spike to driver compilation would be unjustified. The host logging process ended before the application closed through the shell. The saved log and console backlog cover 119 consecutive 30-present windows through 5,970. All 119 exceeded 16.75 ms. The longer log gives an estimated 45.81 requests per second. It lacks per-present display evidence beyond the exported sample.

Measure the guest cycle between consecutive returns from present. Split each cycle at the request, start of vertex preparation and guest snapshot. This avoids counting concurrent parse and recording work twice. Stage boundaries require ordered timestamps. Compare distributions per interval rather than adding median values.

| Manually controlled sample | Intervals with at least 4,000 draws and no measured compilation, uploads, evictions or swap | Median guest cycle | Median request to vertex | Median vertex to snapshot | Median GPU primary |
|---|---:|---:|---:|---:|---:|
| First | 349 | 21.27 ms | 6.86 ms | 7.07 ms | 11.17 ms |
| Combined | 588 | 21.00 ms | 6.34 ms | 6.58 ms | 11.00 ms |

Every interval in both subsets exceeded 16.67 ms on the producer. Each subset excludes shader compilation time and event counts greater than zero, including reads and writes. In the second subset, even subtracting the entire request-to-vertex interval leaves 117 cycles above 16.67 ms. This arithmetic is a sensitivity check, not a predicted speedup. The next experiment needs to reduce both the parser backlog and the time spent preparing resources while the guest waits. No graphics or synchronization checks were relaxed.

## 2026-12-14 · Persistent frame producer and renderer

The third [manual session](measurements/town-manual.md) used the new MME64 compiler with the previous frame handoff. Straight-line macro programs now use a bounded value graph with explicit input consumption and register allocation. The control-flow compiler tracks liveness through branches, loops, predication and carry dependencies. The full manual sample measured 48.887 displayed FPS over 2,583 intervals with 545 missed deadlines. It had no measured swap reads, writes or texture evictions.

On the 1,236 intervals with at least 4,000 draws, no measured compilation, uploads, evictions or swap and ordered timestamps, the median producer cycle was 20.199 ms. Of those intervals 1,232 exceeded 16.67 ms. The median Stage 1 active time was 9.329 ms. Its work overlapped guest execution. Median request to vertex preparation was 6.382 ms and vertex preparation to snapshot was 6.342 ms. The primary GPU command buffer took 11.513 ms. Manual paths vary, so changes between these sessions cannot isolate the compiler effect.

The next build moves arena exchange to the seal boundary and separates parser and renderer ownership. See [frame ownership](gpu-architecture.md#frame-ownership-and-overlap) for the synchronization rules. Release build hashes follow.

| Configuration | SHA-256 |
|---|---|
| PGO off | `cba45b2c4aed6ca45640ac8f1e5015aee5b2b52cf874d01341f4aeaa309296fd` |
| PGO use | `d3f51f93838e0bca3cac09efc17ef0730ab67a667d33bb616aaaf01e474648e3` |

Both PS5 builds were warning-free. All 42 Linux tests passed on software Vulkan and with Vulkan validation on the desktop GPU. Four alternating pairs of dense indexed runs had byte-identical final PNGs. For frames 3–9 of each pair, median combined vertex and resolve time was 3.16 ms before the handoff change and 3.04 ms after. Median geometry planning was 1.021 ms, of which 0.339 ms overlapped resolve. Median join time was 0.691 ms. Moving the join past compute preparation gave no clear gain on the software control. Neither path establishes console throughput.

Use private scratch storage for diagnostics. The host input includes 9,408 draws per frame. The live command starts only after the save has loaded. The motion log defines the measurement boundaries using console time.

```bash
build-host/mariachii-run-nro build-host/ounce_roms/texture_stream.nro \
  --arg 'texture_stream.nro --ctest --dense' --frames 9 --timeout-ms 90000 \
  --expect-exit --expect-varies --expect-nonblack --timeline "$R/dense.bin" --out "$R/dense.png"
python3 -u tools/debug_client.py motion --cycles 24 --route arcs > "$R/town.motion"
python3 tools/debug_client.py timeline --out "$R/town.bin"
python3 tools/debug_client.py burst 16 --out "$R/town-burst"
python3 tools/frame_metrics.py "$R/town.bin" --motion "$R/town.motion" --min-draws 4000 \
  --build dist/PPSA99020/eboot.bin --workload C --scene 'Town direct load' \
  --input 'motion --cycles 24 --route arcs' --json > "$R/town.json"
python3 tools/compare_burst.py "$R/town-burst" --exclude 0 0 170 95
```

The existing 4,408-draw capture still fails restored replay repeatability. Two desktop iterations differed at 35,550 RGB pixels despite identical results at all 171 pass probes. The previous replay also differed at 22,184 pixels. Both iterations of the current test reported 1,225 image binding differences against the console. The first reported live probe difference was pass 3. Isolate those inputs before using this capture as an image oracle. The dense generated workload provides independent coverage of the live handoff that post-parse replay skips.

### Hardware result and first-present affinity

The [fourth automated route](measurements/town-direct.md) used the PGO build above. All 96 stick commands and the neutral release were acknowledged. The host log collector exited with status 143 during gameplay. The independently exported console timeline covers the complete route at presents 3,006–12,210. Two missing display markers prevent a whole-route displayed FPS value. The guest issued 47.684 requests per second. Of 9,201 comparable display intervals, 2,342 missed the deadline. The median producer cycle was 20.439 ms and P95 was 24.000 ms. Every producer cycle exceeded the budget.

| Same 24-cycle route | Previous automated run | Persistent renderer |
|---|---:|---:|
| Guest requests per second | 47.285 | 47.684 |
| Median active parse | 10.126 ms | 9.747 ms |
| Median vertex and resolve | 7.089 ms | 6.984 ms |
| Median primary GPU time | 11.442 ms | 11.747 ms |
| Median queued wait inside preceding recording window | 0.010 ms | 2.081 ms |
| Recording windows with active next-frame parsing | 7,711 of 9,111 | 8 of 9,205 |

The runs include other compiler changes and slightly different draw counts. The small rate difference cannot establish a speedup. There were no recorded swap reads, writes or texture evictions. Sampled free direct memory reached a minimum of 445.234 MiB. The 90-layer array was fully bound. The post-route burst covered frames 12,329–12,344 with no visible green placeholders. Excluding the overlay, 58 of 214,250 pixels exceeded a 32-level difference between even and odd averages. This short sample cannot rule out transient rendering errors elsewhere.

Commands were available before the preceding recording ended on 8,107 intervals, yet the planner began at or after the join request on 8,951 frames. The first synchronous present temporarily assigned the caller to CPU 5 to initialize the driver flip thread, then unconditionally assigned it to CPU 12. That put both producer and renderer on the same logical CPU. On frame 4,000 geometry started 11 µs after the join request. The next submission queued 2.662 ms before recording ended and started parsing 15 µs after it ended.

The fix reads the actual calling mask before first present and restores it afterward, including failed presents. An unreadable mask skips migration. The next hardware run should log `before=8 after=8` for the dedicated renderer. The synchronous fallback on CPU 12 should retain `1000`. Twelve local checks with simulated scheduling calls covered single and multi-CPU masks, read failures and later presents. Both corrected PS5 configurations built without warnings. All 42 host tests passed again on software Vulkan and under desktop GPU validation. The corrected binaries have **not** been run on the console.

| Corrected configuration | SHA-256 |
|---|---|
| PGO off | `a7adc5cd476b1f50b6c7edb80f4a3b58c8de8767c01b12e7e3148beb2f4412a7` |
| PGO use | `603d1cd0e921e50bde1f60e4c23f91d81ce7717318c4890b10b0964fca830321` |

As a sensitivity check, subtract the queued wait inside the previous recording window and the current geometry join from each measured producer cycle. The resulting median is 17.775 ms and 6,555 of 9,205 cycles still exceed 1/60 s. This calculation assumes every removed wait saves the same elapsed time. Dependencies, concurrent work and scheduling can change the result. It is not a prediction of corrected throughput.

Next verify the caller mask, actual parse overlap, planner start and guest contention together. The measured median time from present request to parse completion was 6.886 ms, followed by 6.979 ms from vertex start to snapshot. Investigate the late parsing and dependencies that require dynamic guest bytes before shortening either barrier. Preserve the snapshot guarantee and verify the captured image bindings separately.

### Workload C on the original engine, December 15

The first hardware test after restoring the renderer mask logged `before=8 after=8`. The geometry join became almost free, yet the first guest submission arrived later. During 4,918 intervals with movement and camera input, the display averaged 43.717 FPS and held 1,812 presents longer than requested.

A second build (`14cbdee0db202ae27b3230de8ee2d04aa24fd7b757d638891c0de8d0657f6e86`) changed renderer affinity only at sealed frame boundaries. Each leg used three cycles of identical stick commands. The order below includes both repeated controls. These are **request** rates measured within one load. Position and cache contents can change between legs.

| Renderer CPU | Requests/s | Median delay to first submission (ms) | Median producer cycle (ms) |
|---|---:|---:|---:|
| 3 | 43.20 | 4.67 | 22.89 |
| 12 | 48.39 | 0.97 | 20.28 |
| 9 | 48.64 | 1.72 | 20.22 |
| 11 | 48.67 | 1.90 | 20.43 |
| 9 or 11 | 48.83 | 1.88 | 20.31 |
| 3, 9 or 11 | 46.26 | 2.98 | 21.30 |
| 12 | 48.18 | 0.97 | 20.31 |
| 3 | 44.26 | 4.56 | 22.47 |

The selected mask leaves CPU 12 with the parser and keeps the renderer off the pair used by guest core 1. The runtime placement experiment was removed. The combined build also preserves graphics constants before overlapping writes, bounds proven shader reads and specializes fixed FIFO prefixes. Attachment preservation now includes depth/stencil and color read access when required.

The [third run](measurements/town-ownership.md) logged `before=a00 after=a00`. It averaged 49.146 displayed FPS over 80 movement legs, with 1,697 missed deadlines over 7,896 intervals. The median producer cycle was 20.151 ms. The slowest cycle took 180.536 ms, with 160.3 ms in vertex preparation including cold pipeline work. There were no swap reads, swap writes or texture evictions during the route. This remains below target. The timed runner killed the application at its deadline before shutdown could persist the new shader records. End future measurements with `debug_client.py quit` and verify cache save and reload separately.

Two subsequent 16-frame bursts covered a stationary view and a camera turn. No full-frame flash was visible. A short sample cannot establish absence of transient flicker. Strict restored Linux replay of the 4,408-draw capture still diverges in a color output at pass 88. Count pixel and binding mismatches independently.

### Workload C channel ordering and replay, December 15

An empty submission queue can be a pause between a consumer and its producer. Stage 1 now retains known GPU waits across the 1.5 ms external pacing check. Frame sealing and a separate one-frame watchdog still permit recovery. A host regression covers delayed equality, threshold and mask waits, including a command stream split immediately after the acquire.

The [measured route](measurements/town-channel-order.md) ran for 160.618 seconds. The 45th input hold expired 32.841 ms before the next acknowledgment. The strict motion selector rejected the route. The manual range includes both affected presents, 6726 and 6727, and every other complete interval between the first movement and neutral. All 7,937 intervals have display evidence. There were 4,597 fallback attempts and zero measured bypasses. There were no swap reads, writes or texture evictions. The display averaged 49.352 FPS with 1,686 missed deadlines. An earlier comparable 64-leg route averaged 49.501 FPS. There is no demonstrated steady throughput gain from the ordering fix.

The median producer cycle was 20.111 ms. Median guest time to the request was 8.464 ms, followed by a 5.863 ms parse tail and 5.716 ms from vertex preparation to the snapshot. The primary GPU command buffer took 11.231 ms at the median. These medians are independent. The GPU overlaps the CPU. The longest producer cycle took 35.711 ms. Shader persistence now uses chunked pending records. A warm launch hit 766 of the first 768 lookups. An earlier launch spent 165.831 ms on its worst cold pipeline path. This run peaked at 11.007 ms on that path. Cache coverage and motion differed.

Nine consecutive-frame bursts of 16 frames each showed no persistent alternation outside the overlay. An earlier run showed a one-frame lighting change. Its cause is unresolved. On the latest private capture, two Linux restores matched all 37,719 binding identities and 174 probes but differed at 40,297 final RGB pixels. The first difference affected 23 bytes of color at pass 94. An earlier capture first diverged in depth at pass 30 and in color at pass 32. These are restore comparisons on Linux. Live parity remains a separate check.

### Workload C lookup provenance, December 15

The worktree supplied the attachment access helpers and the idea of joining overlapping storage views before allocating their backing. In the original host suite synchronization validation found 44 depth and 44 stencil read-after-write hazards and 28 of 42 tests failed. With corrected barrier scopes the same suite passed 42 of 42. The expanded suite passes 45 of 45. The storage implementation here is limited to shadowed ranges up to 512 KiB. The worktree's full memory model has not been ported.

Separate shader analysis on the original runtime reduced the planned constant snapshot size in a 4,408-draw Linux capture from 22,568,960 to 2,605,568 bytes. This sums the largest required extent at each distinct guest address. It excludes existing snapshots and is not a console bandwidth or frame-rate measurement. Four alternate dirty tracking sequences left the long CPU test flat or slower. The compact version reduced generated code from 253,152 to 222,256 bytes but raised the long test from about 180 to 194 microseconds. The production emitter is unchanged by that experiment.

The [latest route](measurements/town-lookup.md) completed 64 acknowledged legs in 128.477 seconds. The input timeout now allows a 500 ms delivery margin on each two-second leg. Guest requests averaged 49.684 per second. Missing evidence for two display intervals prevents stating a full display rate. Of 6,379 comparable intervals 1,315 missed their deadline. No swap operations, texture evictions or forced semaphore bypasses occurred. The 48.646 ms worst cycle included 23.92 ms joining constant copies. The median cycle was 19.968 ms and primary GPU work was 11.439 ms. Six bursts (96 frames) including a camera turn showed no persistent alternating pixels outside the overlay. One-frame lighting stability is still unverified.

Both builds compiled without warnings. Only the profile-guided package was tested on hardware.

| Configuration | Package SHA-256 |
|---|---|
| PGO off | `140a56769de8c76168e5da4e5005b09baea90286c12a10de4bf6e2e3c9e0434f` |
| PGO use | `1873658a3657a15a483dec7f98bf7ec5096542f4547a079a3d14d8ea752c4029` |

The executable returned by the console was an ELF. Every loadable segment matched the local linked ELF. Two non-loadable records on the last page differed. The PS5 was idle afterward with its original launch selection and no temporary input or capture flags.

The new lookup fingerprint links a sampled image to its shader stage, constant-buffer expression and handle bytecode. The private 4,549-draw frame had 41,120 traced bindings. All 1,201 changed sampled slots preserved the lookup and resource pair within the same draw. This does not prove shader equivalence. The strict check still fails. Live versus replay had 79 of 183 different probes. Between two Linux restores all binding slots matched but 94 of 343 output planes differed. The first difference occurred in depth at pass 30 (1,588 bytes). Final RGB differed at 46,959 pixels, including 706 with a channel difference greater than 32.

Reproduce after loading the same scene. Set `RUN` to an unused prefix in a private scratch directory. Keep capture outside the timed route.

```bash
python3 tools/debug_client.py motion --route arcs --cycles 16 > "$RUN.motion"
python3 tools/debug_client.py timeline --out "$RUN.bin"
python3 tools/frame_metrics.py "$RUN.bin" --motion "$RUN.motion" --build dist/PPSA99020/eboot.bin --workload C --scene 'Town direct load' --input 'movement and camera arcs' --json > "$RUN.json"
python3 tools/gameplay_report.py "$RUN.json"
python3 tools/debug_client.py burst 16 --out "$RUN-burst"
python3 tools/compare_burst.py "$RUN-burst" --exclude 0 0 170 95
python3 tools/debug_client.py capture_mframe --out "$RUN.mframe"
build-host/mariachii-replay "$RUN.mframe" --restored --repeat 2 --compare-targets --pass-compare
```

Next isolate the producer of the varying depth at the first affected draw. On the CPU, measure worker queue delay versus time spent copying constants. Preserve the guest snapshot barrier until all referenced bytes have independent ownership.

The shader sweep for this capture compiled and validated all 64 sampled shader pairs with `spirv-val`. The full-frame replay difference above persists.

### Narrowing the Workload C mesh discrepancy, December 15

In the 4,549-draw frame, the first 1,600 draws in pass 30 had matching depth at each 100-draw checkpoint. Two restores first differed at the 1,635th draw. The 1,636th draw amplified the variation. Its indirect list had 993 workgroups, while its reservation based on a historical CPU value was 797. Both pass 30 and pass 111 consumed this list with that limit. The preparation shader clamps execution to the reservation. The contents of the list changed between restores even when the group count matched.

Giving one quarter of the spare capacity to larger lists left pass 111 limited to 913 groups. This made the final RGB difference worse in the tested restores. The retained host experiment instead restores the cold 1,024-group allocation where it fits. Across four restores of this frame, none of the 22 checked indirect lists exceeded capacity. The depth plane after draw 1,636 changed in 0, 51 and 17 bytes against the first restore. Final RGB still varied by 46,795 to 61,717 pixels. The check intentionally returns a failure. It only covers indirect inputs matched to a storage binding. The result does not establish the cause of any particular console flicker.

```bash
build-host/mariachii-replay "$RUN.mframe" --restored --repeat 3 --depth-window 30 1634 1 4 --pass-compare
build-host/mariachii-replay "$RUN.mframe" --restored --repeat 4 --depth-window 30 1634 1 4 --pass-compare --mesh-reserve
```

The reserve option is confined to the host replay tool. For production, measure demand on the GPU and account for all readers of each work list and the shared task output. Never use an earlier frame's count as proof of the current upper bound.

Two earlier Town captures were each restored twice with and without the reserve using `--compare-targets`. In the first capture the reserve eliminated both overflows among 22 checked inputs. Pass 30 depth differences fell from 1,657 to 61 bytes, but 31,338 final RGB pixels still differed. In the second capture all 22 inputs already fit. Even with the reserve, 26,251 final RGB pixels differed. All four strict comparisons failed. The reservation limit explains only part of the variation.
