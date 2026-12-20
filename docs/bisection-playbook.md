# Disciplined Bisection Playbook

When a regression (missing geometry, ground streaks, periodic flicker, stutter, or OOM) appears across a multi-subsystem commit or refactor, **never guess and patch across subsystems**. Isolate the exact file, feature, and hunk in `O(log N)` console runs using this workflow.

---

## 1. Golden Rules

1. **Prove baseline vs. failing first.** Confirm a known-good commit (`GOOD`) passes and `HEAD` (`BAD`) fails under identical runtime conditions (same `/data/mariachii/config.ini`, same `/data/mariachii/script.txt`, same capture timestamps, same `PS5_PGO` mode).
2. **Never dirty the main working tree for bisect experiments.** Use a detached `git worktree` under `/tmp/` so incremental builds take 5–12 s and your main repo stays clean.
3. **One variable per run — or bundle orthogonal live `:6546` flags.** Every console boot should eliminate roughly half the remaining search space.
4. **Always inspect screenshots AND diff logs.** Pair visual proof (`read_file` on captured PNGs) with normalized klog diffs between adjacent PASS and FAIL runs.
5. **Diff the final tree against the winning bisect tree.** Any feature turned off during bisection (for example, `dirty_ring_` or `PS5_PGO=use`) must be re-verified on the final tree so secondary interactions cannot slip through.

---

## 2. Zero-Pollution Out-of-Tree Bisect Worktree

Create a throwaway worktree under `/tmp/` with symlinks to sibling open-source companion repos (`PS5_Lichii` and `PS5_Vulkan`) so `./tools/build.sh` works out of the box with Ninja incremental builds (~5–12 s per step):

```bash
mkdir -p /tmp/bisect_work
ln -sfn /home/cachyos/Desktop/PS5_Homebrews/PS5_Lichii /tmp/bisect_work/PS5_Lichii
ln -sfn /home/cachyos/Desktop/PS5_Homebrews/PS5_Vulkan /tmp/bisect_work/PS5_Vulkan

cd /home/cachyos/Desktop/PS5_Homebrews/PS5_Mariachii
git worktree add --detach /tmp/bisect_work/wt <GOOD_SHA>
```

Build and deploy from the worktree with `PS5_PGO=off` for fast iteration:

```bash
cd /tmp/bisect_work/wt
PS5_PGO=off ./tools/build.sh
PS5_HOST=192.168.50.115 python3 /home/cachyos/Desktop/PS5_Homebrews/PS5_Vulkan/tools/deploy-title-folder.py \
    --always eboot.bin dist/PPSA99021
```

When finished, always clean up both the worktree and `/tmp/bisect_work`:

```bash
cd /home/cachyos/Desktop/PS5_Homebrews/PS5_Mariachii
git worktree remove --force /tmp/bisect_work/wt
git worktree prune
rm -rf /tmp/bisect_work
```

---

## 3. Coarse-to-Fine Binary Split Sequence

Follow this exact order to collapse thousands of changed lines to a single hunk in 4–5 boots:

### Step 0 — Zero-Rebuild Runtime Toggles
Before rebuilding anything, test existing runtime switches on the failing build via the live `:6546` debug server (see [docs/dev-tools.md](dev-tools.md)) or `/data/mariachii/config.ini`:
- `python3 tools/debug_client.py flag vtx_static 0` (rules out `s_static_vb` static VB caching)
- `python3 tools/debug_client.py flag hle_dp_skip 0` (rules out indirect draw-param cbuf skip)
- `python3 tools/debug_client.py reject <shader_va>` (isolates a specific graphics/compute shader)
- `packer_mode=2` in `config.ini` (rules out `zstd1_packer` compression/swapping; always restore `config.ini` afterwards!)

### Step 1 — Renderer (`gpu/` + `shader/`) vs. System (`cpu/` + `kernel/` + `memory/`)
Start from `GOOD` in `/tmp/bisect_work/wt` and copy **all** of `HEAD`'s `gpu/*`, `shader/*`, and `platform/*` onto it.
- **PASS** → 100% of `gpu/*` and `shader/*` are clean; stop looking at rendering code and move to Step 2.
- **FAIL** → Bug is inside `gpu/*` or `shader/*`; next split `shader/*` vs. `gpu/*`, then split the 6 `gpu/parallel_recorder_*.cpp` TUs.

### Step 2 — CPU JIT (`cpu/`) vs. Kernel & Memory (`kernel/` + `memory/` + `src/`)
Copy `HEAD` everywhere into `/tmp/bisect_work/wt`, keeping only `cpu/` from `GOOD`.
- **FAIL** → `cpu/a64_jit.cpp` is innocent; bug is strictly inside `kernel/`, `memory/`, or `src/`.
- **PASS** → Bug is inside `cpu/` (split codegen passes / peephole optimizations in `cpu/a64_jit.cpp`).

### Step 3 — Single-File Isolation
Revert the largest suspect file (e.g., `kernel/ipc_hle.{h,cpp}`) to `GOOD` while keeping `HEAD` in every other directory (`cpu/`, `kernel/microkernel.*`, `memory/`, `gpu/`, `shader/`).
- **PASS** → Bug is 100% inside that single file (plus any tiny cross-file plumbing toggled with it, such as `dirty_ring_` initialization).
- **FAIL** → Bug is in the remaining files (`kernel/microkernel.*` vs. `memory/guest_memory.*`).

### Step 4 — Feature Split + Multi-Flag Live A/B
Restore `HEAD`'s winning suspect file with one major cross-cutting feature disabled (for example, single dirty table instead of rotating `dirty_ring_`). On the same boot, toggle orthogonal live `:6546` flags (`vtx_static`, `hle_dp_skip`) after capturing baseline screenshots so one 55-second run tests three hypotheses at once.

### Step 5 — Adjacent PASS vs. FAIL Klog Diff
Once Step 3 (`PASS`) and Step 4 (`FAIL`) differ by only one file, immediately diff their normalized klogs before building another binary:

```bash
diff \
  <(grep "RADV ACO" /tmp/bisect_work/pass_klog.txt | sed 's/id=[0-9]*//;s/aco=[0-9.]* ms//' | sort -u) \
  <(grep "RADV ACO" /tmp/bisect_work/fail_klog.txt | sed 's/id=[0-9]*//;s/aco=[0-9.]* ms//' | sort -u) \
  | grep -E "^[<>]"
```

Also compare counts and timestamps of `retired`, `LRU evicted`, `SPARSE_ARRAY`, `zstd1_packer`, `EnsureDepthSlot`, and `PIXEL_VERIFY`. In practice, comparing the adjacent PASS and FAIL logs often reveals the exact offending hunk immediately (e.g. one-shot `task=0` mesh or 1–3 draw terrain bake pipelines compiling as `RADV ACO(ASYNC)` and being skipped with `pipeline_id == 0` on their only execution frame).

### Step 6 — Single-Hunk Confirmation & Final-Tree Parity Check
1. Revert **only** the identified hunk in the FAIL worktree and run once to confirm 100% PASS.
2. Apply the minimal clean fix in the main repository.
3. **Run `diff -u` between the winning bisect worktree and the main repo across every touched file!**
   - Any feature that was OFF in the bisect worktree (e.g. `dirty_ring_`, `PS5_PGO=use`) is now ON in the main repo.
   - Re-verify on `PS5_PGO=use` with **both** steady-state timed captures **and** a rapid consecutive burst (`0.25 s` spacing during live movement) to catch temporal/flicker interactions (e.g. `dirty_ring_` ORing `dp_cur_ | dp_prev_` causing `PreSyncActiveGpuWrittenSsbos` to re-fire blind zero-resets on Frame `N+1`).

---

## 4. Standardized Automated Capture Harness

Use deterministic `/data/mariachii/script.txt` inputs + `tools/run-title.py` + `tools/debug_client.py` so every bisect run captures identical camera positions and telemetry:

- Wait for `ping` → `pong`, then poll `status` until `draws > 1000` (in-game).
- Capture full-res (`--scale 1`) screenshots at fixed offsets from in-game entry (`t=6s, 15s, 25s, 33s`, plus post-movement `t=45s`), logging the `status` JSON alongside each image (`present`, `draws`, `dt_ms`, `p99_ms`, `vram_mib`, `dm_free_mib`).
- For flicker verification, add a 6-shot rapid burst (`--scale 2`, `0.25 s` interval) or use `/data/mariachii/burst.flag` for back-to-back frames.
- End cleanly with `debug_client.py quit` so `run-title.py` exits with status `0` immediately.

---

## 5. Pre-Commit Verification Gate

Before any local commit on `main`:
1. **Host suite:** `cmake --build build-host -j$(nproc) && ctest --test-dir build-host --output-on-failure` (all pass, 0 warnings).
2. **PS5 builds:** Both `PS5_PGO=off ./tools/build.sh` and `PS5_PGO=use ./tools/build.sh` compile with **0 warnings**; deploy final `PS5_PGO=use` `eboot.bin`.
3. **Visual + stress verification on `PS5_PGO=use`:** Steady-state visual check, rapid burst (zero flicker), prolonged area-transition soak (healthy `dm_free`, `largest`, zero OOM/crash), and multi-workload regression gate (Workloads A, B, and C).
4. **Console hygiene:** Remove temporary `/data/mariachii/launch.txt`, `/data/mariachii/script.txt`, `/data/mariachii/*.flag`, and `/data/mariachii/cold_swap.bin`; verify `/data/mariachii/config.ini` is restored.
5. **Repo hygiene:** Zero commercial game titles, commercial Program IDs, or key/decryption references in code, comments, docs, or commit messages — use generic workload profiles (`Workload A`, `Workload B`, `Workload C`) or subsystem descriptions.
