# SPDX-License-Identifier: GPL-3.0-only
# Build the editable inputs directly. No object or profile in a sibling build
# directory is needed for the standalone source distribution.
set(cpm "${MARIACHII_LICHII_DIR}/.cache/cpm")
set(sirit "${cpm}/sirit/v1.0.5")
set(fmt "${cpm}/fmt/12.1.0")
set(zbic "${cpm}/zbic/11b08f2712264bbed731545085cbd9702096ceb7/src")
set(zstd "${cpm}/zstd/33618c8")
set(spirv "${cpm}/spirv-headers/vulkan-sdk-1.4.341.0/include")
set(lichii_src "${MARIACHII_LICHII_DIR}/src")
set(MARIACHII_LICHII_BUILD "${CMAKE_CURRENT_BINARY_DIR}/external")

# Keep assertions from exposing the build machine's account or project paths.
get_filename_component(source_parent "${CMAKE_SOURCE_DIR}" DIRECTORY)
get_filename_component(lichii_real "${MARIACHII_LICHII_DIR}" REALPATH)
set(path_maps
    "-ffile-prefix-map=${source_parent}=."
    "-ffile-prefix-map=${lichii_real}=PS5_Lichii")
target_compile_options(mariachii-ps5 PRIVATE ${path_maps})
add_compile_options(${path_maps})

# The source archive uses the CPM snapshot name instead of an Opus release tag.
set(OPUS_PACKAGE_VERSION "0.0.0-a3f0ec02b3")
add_subdirectory("${cpm}/opus/a3f0ec02b3" external/opus EXCLUDE_FROM_ALL)
set(MARIACHII_OPUS_LIB opus)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "")
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "")
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "")
add_subdirectory("${zstd}/build/cmake" external/zstd EXCLUDE_FROM_ALL)
set(MARIACHII_ZSTD_LIB libzstd_static)

file(GLOB_RECURSE sirit_files CONFIGURE_DEPENDS "${sirit}/src/*.cpp")
file(GLOB_RECURSE shader_files CONFIGURE_DEPENDS "${lichii_src}/shader_recompiler/*.cpp")
list(FILTER shader_files EXCLUDE REGEX "/backend/(glsl|glasm)/")
# These five files are built on the main target with Mariachii's settings shim.
list(REMOVE_ITEM shader_files ${shader_config_sources})

add_library(sirit STATIC ${sirit_files})
target_include_directories(sirit PRIVATE "${sirit}/include" "${sirit}/src" "${spirv}")
add_library(fmt STATIC "${fmt}/src/format.cc" "${fmt}/src/os.cc")
target_include_directories(fmt PRIVATE "${fmt}/include")
add_library(shader_recompiler STATIC ${shader_files}
    "${lichii_src}/video_core/textures/astc.cpp"
    "${lichii_src}/video_core/textures/workers.cpp"
    "${lichii_src}/common/zbic_compression.cpp")
target_include_directories(shader_recompiler PRIVATE
    "${lichii_src}" "${sirit}/include" "${spirv}" "${fmt}/include"
    "${MARIACHII_LICHII_DIR}/externals/stb" ${MARIACHII_BOOST_INCS})
set_source_files_properties("${lichii_src}/common/zbic_compression.cpp" PROPERTIES INCLUDE_DIRECTORIES "${zbic}")
target_compile_definitions(shader_recompiler PRIVATE ARCHITECTURE_x86_64=1 LICHII_BOOST_v1)
target_compile_options(shader_recompiler PRIVATE -fwrapv -fno-rtti)
set(MARIACHII_SHADER_RECOMPILER_LIB shader_recompiler)
set(MARIACHII_SIRIT_LIB sirit)
set(MARIACHII_FMT_LIB fmt)
set(MARIACHII_TEXTURE_OBJECTS "")
# The payload SDK's libc++ gates C++20 thread cancellation behind this flag.
set_source_files_properties("${lichii_src}/video_core/textures/astc.cpp"
    "${lichii_src}/video_core/textures/workers.cpp" PROPERTIES COMPILE_OPTIONS "-fexperimental-library")
