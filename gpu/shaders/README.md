# Embedded graphics shaders

The files here are editable GLSL. The renderer loads the precompiled arrays, so users do not need a shader compiler on the console. These arrays belong to Mariachii’s renderer and interface. They are separate from the shader cache created on a player’s console while running software. The release exporter rejects raw SPIR-V files and frame captures. Use the following commands from the repository root.

```sh
python3 tools/build_gpu_shaders.py --check
# After editing one shader, regenerate its own array and check the full set.
python3 tools/build_gpu_shaders.py --write kBcEncoderSpv
python3 tools/build_gpu_shaders.py --check
```

The check recompiles and validates the eight renderer modules and seven interface modules. It compares every byte, including the generator ID, against the arrays in the tree. The reference tools are glslangValidator 16.6.0, shaderc glslc 2026.4 and SPIRV-Tools 2026.4. Other versions can generate different bytes. Review any change before updating an array. The script lists all module names with `--help` and stores their exact compiler flags in `SHADERS`.

| Editable source | Embedded array | Use |
| --- | --- | --- |
| [astc_decoder.comp](astc_decoder.comp) | `kAstcDecoderSpv` | Decode texture blocks and place layers in an atlas |
| [bc_encoder.comp](bc_encoder.comp) | `kBcEncoderSpv` | Read each tile and encode BC1 or BC3 |
| [mesh_ind_prep.comp](mesh_ind_prep.comp) | `kMeshIndPrepSpv` | Prepare indirect commands in `parallel_recorder_init.cpp` |
| [mesh_dist_atomic.comp](mesh_dist_atomic.comp) | `kMeshDistAtomicSpv` | Assign mesh output space across draws |
| [test.vert](test.vert) and [test.frag](test.frag) | `kTestVertSpv` and `kTestFragSpv` | Draw the diagnostic triangle |

The texture shaders adapt the identically named files in `PS5_Lichii/src/video_core/host_shaders` at revision `9b50adb7b4dc23d575434709ed9fff7ecae50131`. Mariachii’s atlas and batched layer changes are marked in both files. All six sources were reconstructed on 19 December 2026 and verified against the previously embedded SPIR-V. The ASTC shader also carries the yuzu Emulator Project notice from the [earlier source](../../LICENSES/Lichii-history.txt), restored on 20 December 2026.

The other two compute sources live [one directory up](../). The interface sources live under [ui/shaders](../../ui/shaders/). These are Mariachii’s own render and display modules. No captured application shaders are needed.
