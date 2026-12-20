# Texture stream

This open-source libounce/OunceVK workload renders a mosaic through an array material shader and a second composition pass. A mapped vertex buffer pans and rotates each foreground quad. Each foreground draw precedes its background draw, so only correct depth testing preserves the foreground. The materials contain four layers of procedural ASTC 4×4 LDR void-extent blocks with moving stripes. This exercises array indexing, block layout and texture replacement. It does not exercise every ASTC encoding.

Build and check the final frame on the Linux host with the validation layer enabled. The layer exclusion below isolates the direct GPU on the audit desktop.

```sh
scratch=$(mktemp -d)
OUT_DIR="$scratch" ./tools/build_ounce_roms.sh texture_stream
VK_LOADER_LAYERS_DISABLE=VK_LAYER_DUAL3080_offload \
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
./build-host/mariachii-run-nro "$scratch/texture_stream.nro" \
  --arg "texture_stream.nro --ctest" --frames 9 --expect-exit \
  --expect-nonblack --expect-varies --expect-sdmc-file texture_stream.txt:PASS \
  --expect-rgb 100,230,224,32,48,6 --expect-rgb 480,230,32,80,224,6 \
  --expect-rgb 1440,230,224,192,32,6 --expect-rgb 1870,230,32,208,64,6 \
  --expect-rgb 480,765,224,32,48,6 --expect-rgb 1440,765,32,208,64,6 \
  --expect-rgb 100,765,32,80,224,6 --expect-rgb 1870,765,224,192,32,6 \
  --expect-rgb 790,230,32,80,224,6 --expect-rgb 1130,230,224,192,32,6 \
  --expect-rgb 496,257,16,40,112,6 \
  --out "$scratch/stream.png"
python3 tests/ounce/texture_stream/verify.py "$scratch/stream.png"
```

The completion file verifies that the guest finished three resource sets. The first eight RGB probes check foreground and background colors. The next two cover the translated edges and the last one checks a stripe. Check all validation messages even on a successful return.

`verify.py` uses Pillow to check four background corners and four rotated foreground positions on **every** tile. It derives colors from the last scheduled upload and the selected layer. Where a projected foreground block spans at least eight output pixels it also checks the hue and contrast of both stripes, allowing up to half of the contrast to be lost to resampling. It requires at least 80 output pixels per tile along each axis. Specify the same `--dense`, `--stress` and `--grid` options as the guest. Use `--grid 3x2` for all cube modes.

To check an intermediate present, use the host's `--frames N` stop without `--expect-exit`, the completion check or the final-frame RGB probes. Keep the guest's `--ctest` flag. Confirm that the reported present count is N, then use `verify.py IMAGE --frame N`. Present numbers start at one. Independent runs stopped at each of the nine presents verify the camera motion and both scene changes. They cannot establish inter-frame timing or exclude flicker in a continuous run.

## Diagnostic variants

Append these flags inside `--arg`. Use the probes for the selected grid at the 1920×1080 host output size. RGB tolerances are six levels per channel.

| Guest flags | Coverage and expected result |
|---|---|
| `--dynamic-layer` | Sample the interpolated array layer directly. The four fixed layer samples and the direct array lookup must agree at all probes above. |
| `--high-tic` | Keep 16,384 distinct views of a 1×1 array alive before allocating the mosaic. All four tiles must match the normal run in both live rendering and replay. |
| `--grid 3x2` | Six separate square 2D color targets with separate depth images. The first foreground at (320,230) should be blue (32,80,224). Repeat with `--rect` to vary target aspect while keeping the same textures. |
| `--cube` | Render into six 2D face views of one 128×128 cube, then sample the cube by direction. |
| `--cube-mip` | Render all faces of mip 1 of a 256×256 cube. Sample explicit LOD 1 via a two-level view. Mip 0 is cleared magenta to expose wrong LOD selection. |
| `--cube-view` | Render the same six mip 1 faces and sample through a view restricted to mip 1, with implicit LOD and no mip 0 clear. |
| `--grid 8x8 --rect` | 64 depth targets. The last tile should be yellow (224,192,32) at (1800,1012) and green (32,208,64) at (1695,970). Repeat with `--shared-depth` to reuse a single cleared depth attachment. |
| `--wide-array --grid 1x1` | Dynamically sample the final four layers of a 1152×1152×176 ASTC array. On devices with 256×256 sparse tiles the 222.75 MiB payload needs 275 MiB of physical tiles. The test checks all layers are bound before present 1 and validates the final colors after replacements. |
| `--stress` | 192 individual color and depth targets, 193 passes and 576 draws per frame. Run with host flags `--frames 24 --heap-mib 1536 --dm-mib 4096 --timeout-ms 120000`. Check blue (32,80,224) at (1860,315) and red (224,32,48) at (1810,277). Repeat with `--rect`, then `--rect --shared-depth`. |

The stress mode stages 192 MiB of four-layer 512×512 textures at each scene change and replaces a quarter of the arrays on subsequent frames. Color and depth images are 256×256 in square mode. The two scene changes wait for guest device idle before replacing images and reusing the staging and vertex buffers. These are graphics resource transitions. The test does not establish a guest-memory reclaim event or a gameplay frame rate.

## High texture descriptor indices

The open OunceVK driver allocated TIC indices `0x4002` through `0x4009` in the measured 2×2 case, compared with `1` through `8` without `--high-tic`. The material arrays and the sampled color attachments both cross the 512 KiB boundary in the descriptor table. A capture that loses these entries can produce a stable gray replay. Compare both runs against the live reference and check all 12 bindings and five pass probes.

```sh
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
./build-host/mariachii-run-nro "$scratch/texture_stream.nro" \
  --arg "texture_stream.nro --ctest --high-tic" --frames 9 --expect-exit \
  --expect-nonblack --expect-varies --expect-sdmc-file texture_stream.txt:PASS \
  --capture-first "$scratch/high.mframe" --capture-frame 2 --out "$scratch/high.png" &&
python3 tests/ounce/texture_stream/verify.py "$scratch/high.png" &&
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
./build-host/mariachii-replay "$scratch/high.mframe" --out "$scratch/high-replay.png" \
  --repeat 2 --expect-stable --expect-reference --expect-complete --pass-compare &&
python3 tests/ounce/texture_stream/verify.py "$scratch/high-replay.png" --frame 2
```

## Six-face regression commands

The five variants below must produce the same colors. Cube modes select a 3×2 grid of square faces automatically. For CTest use the same host arguments with a separate output path per case. A magenta or missing face is a failure even if the screenshot contains several colors.

```sh
check_faces() {
  name=$1
  shift
  VK_LOADER_LAYERS_DISABLE=VK_LAYER_DUAL3080_offload \
  VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
  ./build-host/mariachii-run-nro "$scratch/texture_stream.nro" \
    --arg "texture_stream.nro --ctest $*" --frames 9 --expect-exit \
    --expect-nonblack --expect-varies --expect-sdmc-file texture_stream.txt:PASS \
    --expect-rgb 75,230,224,32,48,6 --expect-rgb 320,230,32,80,224,6 \
    --expect-rgb 960,230,32,80,224,6 --expect-rgb 1355,230,224,32,48,6 \
    --expect-rgb 1600,230,32,80,224,6 --expect-rgb 320,765,224,192,32,6 \
    --expect-rgb 565,765,32,208,64,6 --expect-rgb 960,765,32,80,224,6 \
    --expect-rgb 1600,765,32,80,224,6 --expect-rgb 1845,765,224,32,48,6 \
    --out "$scratch/$name.png" &&
  python3 tests/ounce/texture_stream/verify.py "$scratch/$name.png" --grid 3x2
}
check_faces square --grid 3x2
check_faces rectangle --grid 3x2 --rect
check_faces cube --cube
check_faces cube_view --cube-view
check_faces cube_mip --cube-mip
```

## Dense indexed draws

`--dense` subdivides both views of each tile into 6×4 indexed patches. Each patch binds a material from the streaming arrays, positions from the current camera transform, static UVs for the selected layer and one of two triangulations. The default 16×12 grid generates 9,216 indexed draws plus 192 composition draws in 193 passes. The rectangular shared-depth control isolates drawing and material changes from pressure on the depth pool.

```sh
VK_LOADER_LAYERS_DISABLE=VK_LAYER_DUAL3080_offload \
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
./build-host/mariachii-run-nro "$scratch/texture_stream.nro" \
  --arg "texture_stream.nro --ctest --dense --rect --shared-depth" \
  --frames 9 --expect-exit --timeout-ms 60000 \
  --expect-nonblack --expect-varies --expect-sdmc-file texture_stream.txt:PASS \
  --expect-rgb 10,5,224,32,48,6 --expect-rgb 51,25,32,80,224,6 \
  --expect-rgb 102,47,32,208,64,6 --expect-rgb 1810,275,32,208,64,6 \
  --expect-rgb 1868,334,224,192,32,6 --expect-rgb 1628,660,32,208,64,6 \
  --expect-rgb 1810,995,32,208,64,6 --expect-rgb 1868,1054,224,192,32,6 \
  --expect-rgb 1868,1020,224,32,48,6 --out "$scratch/dense.png" \
  >"$scratch/dense.log" 2>&1 &&
python3 tests/ounce/texture_stream/verify.py "$scratch/dense.png" \
  --dense --log "$scratch/dense.log"
```

The dense checker samples all 24 foreground patches and four exposed background patches per tile, totaling 5,376 probes. In this mode it avoids narrow stripes. The optional `--log` check requires a successful run, no Vulkan validation errors, the expected pass and draw counts, and 45,000–65,000 MME calls per logged present on the 192-tile dense grid.

| Linux host run | Logged presents | Draws per sample | MME calls at first present | MME calls at subsequent samples |
|---|---:|---:|---:|---:|
| Dense control, RTX 3080 and llvmpipe | 9 of 9 each | 9,408 | 47,058 | 47,055 |
| Dense with 192 square color and 192 independent depth targets, RTX 3080 | 9 of 9 | 9,408 | 47,058 | 47,055 |
| Dense control with `--stress`, RTX 3080 | 10 of 24 | 9,408 | 47,058 | 47,055 |

To exercise independent square targets remove `--rect --shared-depth`. For the combined run add `--stress` to the guest arguments and to the checker. Use the 24-frame host limits from the table above and omit the nine-frame RGB probes, since the final camera and upload phases change. The logger reports presents 1–10 and every 30th present after that. The measurements establish command volume on the host. This path uses CPU-generated indexed geometry and does not measure GPU-written indirect draws, per-opcode macro distribution or console performance.
