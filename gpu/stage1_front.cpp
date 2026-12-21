#include "gpu/stage1_front.h"
#include "cpu/cpu_state.h"
#include "gpu/debug_server.h"
#include "gpu/parallel_recorder.h"
#include "gpu/tegra_regs.h"
#include "gpu/tegra_swizzle.h"
#include "platform/hot_loader.h"
#include "platform/ps5/log.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <optional>
#ifdef __AVX2__
#include <immintrin.h>
#endif
#include <sys/mman.h>

namespace mariachii::gpu {

namespace {

// Fallible scratch buffer: reuses pre-reserved vector capacity with zero syscalls/allocations,
// and falls back to mmap/munmap (Flexible Memory on PS5, 0 MiB DM) for oversized (>4 MiB) transfers
// so -fno-exceptions builds never abort on std::bad_alloc or bloat ps5_heap.
struct ScopedDmaScratch {
    uint8_t* ptr = nullptr;
    size_t len = 0;
    bool mapped = false;

    bool Acquire(std::vector<uint8_t>& pool, size_t bytes, bool zero = false) {
        Release();
        if (bytes == 0) return true;
        if (bytes <= pool.capacity()) {
            pool.resize(bytes);
            ptr = pool.data();
            len = bytes;
            if (zero) std::memset(ptr, 0, bytes);
            return true;
        }
        void* m = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED || m == nullptr) {
            static uint32_t s_oom_logs = 0;
            if (s_oom_logs < 8u) {
                ++s_oom_logs;
                platform::Log("stage1: DMA scratch mmap(%zu bytes) failed (errno=%d), skipping SW copy",
                              bytes, errno);
            }
            return false;
        }
        ptr = static_cast<uint8_t*>(m);
        len = bytes;
        mapped = true;
        return true;
    }

    void Release() {
        if (mapped && ptr != nullptr) {
            munmap(ptr, len);
        }
        ptr = nullptr;
        len = 0;
        mapped = false;
    }

    ~ScopedDmaScratch() { Release(); }
};

// Maxwell3D method indices (byte_offset / 4 from maxwell_3d.h)
constexpr uint32_t kM3dMmeCodePtr = 0x045;
constexpr uint32_t kM3dMmeCodeData = 0x046;
constexpr uint32_t kM3dMmeBindPtr = 0x047;
constexpr uint32_t kM3dMmeBindData = 0x048;
constexpr uint32_t kM3dMmeShadowRamControl = 0x049;
constexpr uint32_t kM3dRt0AddrHi = 0x200;
constexpr uint32_t kM3dViewportScaleX = 0x280;
constexpr uint32_t kM3dViewportScaleY = 0x281;
constexpr uint32_t kM3dViewportScaleZ = 0x282;
constexpr uint32_t kM3dViewportTransX = 0x283;
constexpr uint32_t kM3dViewportTransY = 0x284;
constexpr uint32_t kM3dViewportTransZ = 0x285;
constexpr uint32_t kM3dViewportSwizzle = 0x286;
constexpr uint32_t kM3dVertexFirst = 0x35D;
constexpr uint32_t kM3dVertexCount = 0x35E;
constexpr uint32_t kM3dRasterizeEnable = 0x0DF;   // byte 0x037C
constexpr uint32_t kM3dXfbBufBase = 0x0E0;        // byte 0x0380 (4 x 8 regs)
constexpr uint32_t kM3dXfbCtrlBase = 0x1C0;       // byte 0x0700 (4 x 4 regs)
constexpr uint32_t kM3dXfbEnable = 0x1D1;         // byte 0x0744
constexpr uint32_t kM3dStreamOutLayout = 0xA00;   // byte 0x2800 (4 x 32 regs)
constexpr uint32_t kM3dDepthMode = 0x35F;
constexpr uint32_t kM3dClearColor0 = 0x360;
constexpr uint32_t kM3dClearDepth = 0x364;
constexpr uint32_t kM3dScissor0Enable = 0x380;
constexpr uint32_t kM3dScissor0Horiz = 0x381;
constexpr uint32_t kM3dScissor0Vert = 0x382;
constexpr uint32_t kM3dColorMaskCommon = 0x3E4;
constexpr uint32_t kM3dZetaAddrHi = 0x3F8;
constexpr uint32_t kM3dZetaAddrLo = 0x3F9;
constexpr uint32_t kM3dZetaFormat = 0x3FA; // 0x0FE8 (Tegra::DepthFormat: 0x13=Z16_UNORM, 0x19=Z32_FLOAT_X24S8)
constexpr uint32_t kM3dSurfaceClipX = 0x3FD;
constexpr uint32_t kM3dSurfaceClipY = 0x3FE;
constexpr uint32_t kM3dClearControl = 0x43E;
constexpr uint32_t kM3dMeshControl = 0x453;
constexpr uint32_t kM3dMeshShaderA = 0x454;
constexpr uint32_t kM3dMeshShaderB = 0x455;
constexpr uint32_t kM3dMeshInitShader = 0x456;
constexpr uint32_t kM3dVertexAttribBase = 0x458; // 32 regs: buf[4:0], const[6], off[20:7], size[26:21], type[29:27]
constexpr uint32_t kM3dRtControl = 0x487;
constexpr uint32_t kM3dZetaWidth = 0x48A;
constexpr uint32_t kM3dZetaHeight = 0x48B;
constexpr uint32_t kM3dZetaDepth = 0x48C;
constexpr uint32_t kM3dDepthTestEnable = 0x4B3;
constexpr uint32_t kM3dDepthWriteEnable = 0x4BA;
constexpr uint32_t kM3dDepthTestFunc = 0x4C3;
constexpr uint32_t kM3dBlendColorR = 0x4C7;
constexpr uint32_t kM3dBlendBase = 0x4CF;
constexpr uint32_t kM3dBlendEnable0 = 0x4D8;
constexpr uint32_t kM3dWindowOrigin = 0x4EB;
constexpr uint32_t kM3dBlendPerTarget0 = 0x780;
constexpr uint32_t kM3dGlobalBaseVertex = 0x50D;
constexpr uint32_t kM3dGlobalBaseInstance = 0x50E;
constexpr uint32_t kM3dTscPoolHi = 0x557;
constexpr uint32_t kM3dTscPoolLo = 0x558;
constexpr uint32_t kM3dSlopeScaleDepthBias = 0x55B;
constexpr uint32_t kM3dTicPoolHi = 0x55D;
constexpr uint32_t kM3dTicPoolLo = 0x55E;
constexpr uint32_t kM3dDepthBias = 0x56F;
constexpr uint32_t kM3dDrawInlineIndex = 0x57A;
constexpr uint32_t kM3dProgramRegionHi = 0x582;
constexpr uint32_t kM3dProgramRegionLo = 0x583;
constexpr uint32_t kM3dDrawEnd = 0x585;
constexpr uint32_t kM3dDrawBegin = 0x586;
constexpr uint32_t kM3dPointSize = 0x546;
// Macro DMA read: 0x157 loads `value` words from GPU memory at (0x154:0x155) into data RAM at [0x156];
// 0x158 (MME_DMA_READ_FIFOED) feeds `value` words from (0x154:0x155) into the MME64 load FIFO.
constexpr uint32_t kM3dMmeDmaSrcHi = 0x154;
constexpr uint32_t kM3dMmeDmaSrcLo = 0x155;
constexpr uint32_t kM3dMmeDmaRamIndex = 0x156;
constexpr uint32_t kM3dMmeDmaRead = 0x157;
constexpr uint32_t kM3dMmeDmaReadFifoed = 0x158;
constexpr uint32_t kM3dZetaLayerOffset = 0x5E7;
constexpr uint32_t kM3dIndexAddrHi = 0x5F2;
constexpr uint32_t kM3dIndexAddrLo = 0x5F3;
constexpr uint32_t kM3dIndexFormat = 0x5F6;
constexpr uint32_t kM3dIndexFirst = 0x5F7;
constexpr uint32_t kM3dIndexCount = 0x5F8;
constexpr uint32_t kM3dIndex32First = 0x5F9;
constexpr uint32_t kM3dIndex16First = 0x5FA;
constexpr uint32_t kM3dIndex8First = 0x5FB;
constexpr uint32_t kM3dIndex32Subseq = 0x5FC;
constexpr uint32_t kM3dIndex16Subseq = 0x5FD;
constexpr uint32_t kM3dIndex8Subseq = 0x5FE;
constexpr uint32_t kM3dVertexStreamInstBase = 0x620; // 16 regs: is_instanced per stream
constexpr uint32_t kM3dCullFaceEnable = 0x646;
constexpr uint32_t kM3dFrontFace = 0x647;
constexpr uint32_t kM3dCullFace = 0x648;
constexpr uint32_t kM3dViewportScaleOffsetEnable = 0x64B;
constexpr uint32_t kM3dClearSurface = 0x674;
constexpr uint32_t kM3dColorMask0 = 0x680;
constexpr uint32_t kM3dSemAddrHi = 0x6C0;
constexpr uint32_t kM3dSemAddrLo = 0x6C1;
constexpr uint32_t kM3dSemPayload = 0x6C2;
constexpr uint32_t kM3dSetZpassPixelCount = 0x545;
constexpr uint32_t kM3dClearReportValue = 0x54C;
constexpr uint32_t kM3dSemReport = 0x6C3;
constexpr uint32_t kM3dVertexStreamBase = 0x700; // 16 streams x 4 regs: stride, hi, lo, freq
constexpr uint32_t kM3dPipelineBase = 0x800; // 6 stages x 0x10 regs; +5/+6 = Switch 2 40-bit shader VA
constexpr uint32_t kM3dCbSize = 0x8E0;
constexpr uint32_t kM3dCbAddrHi = 0x8E1;
constexpr uint32_t kM3dCbAddrLo = 0x8E2;
constexpr uint32_t kM3dCbPos = 0x8E3;
constexpr uint32_t kM3dCbDataFirst = 0x8E4;
constexpr uint32_t kM3dCbDataLast = 0x8F3;
constexpr uint32_t kM3dCbBindVs = 0x904;
constexpr uint32_t kM3dCbBindTe = 0x914;
constexpr uint32_t kM3dCbBindGs = 0x91C;
constexpr uint32_t kM3dCbBindFs = 0x924;
constexpr uint32_t kM3dMacroBase = 0xE00;

// Ampere / Switch 2 (NVC597 / NVC797) compact draw, topology, and stream-size registers
constexpr uint32_t kAmpereIbSizeHi = 0x08Eu;
constexpr uint32_t kAmpereIbSizeLo = 0x08Fu;
constexpr uint32_t kAmpereDrawCtrl = 0x098u;
constexpr uint32_t kAmpereDrawInstCount = 0x099u;
constexpr uint32_t kAmpereDrawFirstIndex = 0x09Au;
constexpr uint32_t kAmpereDrawIndexCount = 0x09Bu;
constexpr uint32_t kAmpereDrawFirstVertex = 0x09Cu;
constexpr uint32_t kAmpereDrawVertexCount = 0x09Du;
constexpr uint32_t kAmpereRootTableSelect = 0x141u;
constexpr uint32_t kAmpereRootTableLoad = 0x142u;
constexpr uint32_t kAmpereVbSizeBase = 0x180u; // 16 streams x {hi, lo} = 0x180..0x19F
constexpr uint32_t kAmpereDrawTopology = 0x65Cu;

inline uint32_t AmpereToMaxwellTopology(uint32_t v) {
    const uint32_t lo = v & 0xFFFFu;
    if (lo == 1u) return 0u; // POINT_LIST -> Maxwell 0
    if (lo == 2u) return 1u; // LINE_LIST  -> Maxwell 1
    if (lo == 0x1015u || lo == 0x15u) return 6u; // TRIANGLE_FAN -> Maxwell 6
    return lo & 0xFu; // 3=LINE_STRIP, 4=TRIANGLES, 5=TRI_STRIP, 0xA..0xE=Adj/Patch
}

struct DefaultDrawUbo {
    float offset_scale[4];
    float color[4];
    float pad[24];
};
static_assert(sizeof(DefaultDrawUbo) == 128);

} // namespace

void Stage1FrontEnd::Init(DeviceBumpBuffer* ubo_ring, size_t desc_stride) {
#ifndef MARIACHII_PUBLIC_BUILD
    macro_loader_ = &hot::GlobalHotLoader();
#endif
    ubo_ring_ = ubo_ring;
    desc_stride_ = desc_stride > 0 ? desc_stride : 16;
    std::memset(regs_, 0, sizeof(regs_));
    std::memset(shadow_regs_, 0, sizeof(shadow_regs_));
    std::memset(shadow_saved_, 0, sizeof(shadow_saved_));
    std::memset(shadow_excluded_, 0, sizeof(shadow_excluded_));
    std::memset(all_action_table_, 1, sizeof(all_action_table_));
    shadow_dirty_cnt_ = 0;
    shadow_ram_mode_ = 1u;
    jit_ctx_.shadow_ram_mode_plus1 = 2u;
    regs_[kM3dMmeShadowRamControl] = 1u;
    shadow_ram_special_ = false;
    shadow_active_ = false;
    std::memset(method_needs_action_, 0, sizeof(method_needs_action_));
    for (uint32_t m = 0u; m < 0x80u; ++m) shadow_excluded_[m] = 1;
    for (uint32_t m = kM3dCbDataFirst; m <= kM3dCbDataLast; ++m) shadow_excluded_[m] = 1;
    const uint32_t shadow_excl_methods[] = {
        kM3dMmeDmaRead, kM3dMmeDmaReadFifoed,
        kM3dCbPos, kM3dCbBindVs, kM3dCbBindTe, kM3dCbBindGs, kM3dCbBindFs,
        kM3dClearSurface, kM3dSetZpassPixelCount, kM3dClearReportValue, kM3dSemReport,
        kM3dVertexCount, kM3dIndexCount,
        kM3dIndex32First, kM3dIndex16First, kM3dIndex8First,
        kM3dIndex32Subseq, kM3dIndex16Subseq, kM3dIndex8Subseq,
        kM3dDrawBegin, kM3dDrawEnd, kM3dDrawInlineIndex,
        kAmpereDrawCtrl, kAmpereDrawInstCount,
        kAmpereDrawFirstIndex, kAmpereDrawIndexCount,
        kAmpereDrawFirstVertex, kAmpereDrawVertexCount,
        kAmpereRootTableSelect, kAmpereRootTableLoad,
        0x087u, 0x0A5u, 0x369u, 0x3DDu, 0x4A2u, 0x4CEu, 0x5A6u,
    };
    for (uint32_t m : shadow_excl_methods) shadow_excluded_[m] = 1;
    for (uint32_t m = kM3dMmeCodePtr; m <= kM3dMmeShadowRamControl; ++m) method_needs_action_[m] = 1;
    for (uint32_t m = 0x60u; m <= 0x6Du; ++m) method_needs_action_[m] = 1;
    for (uint32_t m = kM3dCbDataFirst; m <= kM3dCbDataLast; ++m) method_needs_action_[m] = 1;
    // RT descriptors (0x200..0x27F) and kM3dRtControl are pure register writes tracked via kDirtyRt
    // and flushed lazily before draw / clear / zeta / compute / copy / EndFrame.
    const uint32_t action_methods[] = {
        0x000u, 0x004u, 0x005u, 0x006u, 0x007u, 0x009u, 0x00Bu, 0x00Du, 0x01Bu, 0x01Eu,
        0x044u, 0x05Au, 0x087u, 0x0A5u, 0x369u, 0x3DDu, 0x4A2u, 0x4CEu,
        kM3dProgramRegionLo, kM3dTscPoolLo, kM3dTicPoolLo,
        kM3dCbBindVs, kM3dCbBindTe, kM3dCbBindGs, kM3dCbBindFs,
        kM3dZetaAddrLo, kM3dZetaLayerOffset, kM3dClearSurface, kM3dSetZpassPixelCount, kM3dClearReportValue, kM3dSemReport,
        kM3dVertexCount, kM3dIndexCount,
        kM3dIndex32First, kM3dIndex16First, kM3dIndex8First,
        kM3dIndex32Subseq, kM3dIndex16Subseq, kM3dIndex8Subseq,
        kM3dDrawBegin, kM3dDrawEnd, kM3dDrawInlineIndex,
        kAmpereDrawFirstIndex, kAmpereDrawIndexCount,
        kAmpereDrawFirstVertex, kAmpereDrawVertexCount,
        kAmpereRootTableSelect, kAmpereRootTableLoad,
        kAmpereDrawTopology,
        0x8C4u, // falcon[4] -> ProcessFirmwareCall4 (sets shadow_scratch[0] = 1)
    };
    for (uint32_t m : action_methods) method_needs_action_[m] = 1;
    method_needs_action_[kM3dMmeDmaRead] = 1;
    method_needs_action_[kM3dMmeDmaReadFifoed] = 1;
    for (uint32_t m = kNumRegs; m < kJitRegCap; ++m) method_needs_action_[m] = 1;
    std::memset(reg_dirty_bits_, 0, sizeof(reg_dirty_bits_));
    for (uint32_t s = 0; s < kMaxVbStreams; ++s) {
        const uint32_t sb = kM3dVertexStreamBase + s * 4u;
        reg_dirty_bits_[sb] |= kDirtyVbStride;
        reg_dirty_bits_[sb + 1u] |= kDirtyVbAddr;
        reg_dirty_bits_[sb + 2u] |= kDirtyVbAddr;
        reg_dirty_bits_[sb + 3u] |= kDirtyVbStride;
    }
    for (uint32_t m = kM3dVertexAttribBase; m < kM3dVertexAttribBase + kMaxVtxAttribs; ++m) reg_dirty_bits_[m] |= kDirtyVtxAttrib;
    for (uint32_t m = kM3dVertexStreamInstBase; m < kM3dVertexStreamInstBase + kMaxVbStreams; ++m) reg_dirty_bits_[m] |= kDirtyVbStride;
    for (uint32_t r = 0; r < 8u; ++r) {
        const uint32_t b = kM3dRt0AddrHi + r * 0x10u;
        for (uint32_t w = 0; w < 16u; ++w) reg_dirty_bits_[b + w] |= kDirtyRt;
    }
    reg_dirty_bits_[kM3dRtControl] |= kDirtyRt;
    for (uint32_t m = kM3dViewportScaleX; m <= kM3dViewportSwizzle; ++m) reg_dirty_bits_[m] |= kDirtyVp;
    reg_dirty_bits_[kM3dWindowOrigin] |= kDirtyVp | kDirtySc | kDirtyRaster;
    reg_dirty_bits_[kM3dSurfaceClipX] |= kDirtyVp;
    reg_dirty_bits_[kM3dSurfaceClipY] |= kDirtyVp | kDirtySc;
    reg_dirty_bits_[kM3dViewportScaleOffsetEnable] |= kDirtyVp;
    reg_dirty_bits_[kM3dDepthMode] |= kDirtyVp | kDirtyRaster;
    for (uint32_t m = kM3dScissor0Enable; m <= kM3dScissor0Vert; ++m) reg_dirty_bits_[m] |= kDirtySc;
    reg_dirty_bits_[tegra::kM3dBlendPerTargetEnable] |= kDirtyBlend;
    for (uint32_t m = kM3dBlendEnable0; m < kM3dBlendEnable0 + 8u; ++m) reg_dirty_bits_[m] |= kDirtyBlend;
    reg_dirty_bits_[kM3dBlendEnable0] |= kDirtyRaster;
    for (uint32_t m = kM3dBlendBase; m < kM3dBlendBase + 8u; ++m) reg_dirty_bits_[m] |= kDirtyBlend;
    for (uint32_t m = kM3dBlendPerTarget0; m < kM3dBlendPerTarget0 + 64u; ++m) reg_dirty_bits_[m] |= kDirtyBlend;
    for (uint32_t m = kM3dBlendColorR; m < kM3dBlendColorR + 4u; ++m) reg_dirty_bits_[m] |= kDirtyBlend;
    reg_dirty_bits_[tegra::kM3dZetaEnable] |= kDirtyRt | kDirtyStencil | kDirtyRaster;
    reg_dirty_bits_[tegra::kM3dStencilEnable] |= kDirtyStencil;
    reg_dirty_bits_[tegra::kM3dStencilTwoSideEnable] |= kDirtyStencil;
    reg_dirty_bits_[tegra::kM3dViewportClipControl] |= kDirtyStencil;
    reg_dirty_bits_[tegra::kM3dAlphaToCoverage] |= kDirtyStencil;
    for (uint32_t k = 0; k < 4u; ++k) {
        reg_dirty_bits_[tegra::kM3dStencilFrontOp + k] |= kDirtyStencil;
        reg_dirty_bits_[tegra::kM3dStencilBackOp + k] |= kDirtyStencil;
    }
    reg_dirty_bits_[tegra::kM3dStencilFrontRef] |= kDirtyStencil;
    reg_dirty_bits_[tegra::kM3dStencilFrontFuncMask] |= kDirtyStencil;
    reg_dirty_bits_[tegra::kM3dStencilFrontMask] |= kDirtyStencil;
    reg_dirty_bits_[tegra::kM3dStencilBackRef] |= kDirtyStencil;
    reg_dirty_bits_[tegra::kM3dStencilBackFuncMask] |= kDirtyStencil;
    reg_dirty_bits_[tegra::kM3dStencilBackMask] |= kDirtyStencil;
    reg_dirty_bits_[kM3dColorMaskCommon] |= kDirtyCmask;
    for (uint32_t m = kM3dColorMask0; m < kM3dColorMask0 + 8u; ++m) reg_dirty_bits_[m] |= kDirtyCmask;
    reg_dirty_bits_[kM3dDepthTestEnable] |= kDirtyRaster;
    reg_dirty_bits_[kM3dDepthWriteEnable] |= kDirtyRaster;
    reg_dirty_bits_[kM3dDepthTestFunc] |= kDirtyRaster;
    reg_dirty_bits_[kM3dCullFaceEnable] |= kDirtyRaster;
    reg_dirty_bits_[kM3dFrontFace] |= kDirtyRaster;
    reg_dirty_bits_[kM3dCullFace] |= kDirtyRaster;
    reg_dirty_bits_[kM3dPointSize] |= kDirtyRaster;
    reg_dirty_bits_[kM3dDepthBias] |= kDirtyRaster;
    reg_dirty_bits_[kM3dSlopeScaleDepthBias] |= kDirtyRaster;
    reg_dirty_bits_[tegra::kM3dDepthBiasClamp] |= kDirtyRaster;
    reg_dirty_bits_[tegra::kM3dPolygonOffsetPointEnable] |= kDirtyRaster;
    reg_dirty_bits_[tegra::kM3dPolygonOffsetLineEnable] |= kDirtyRaster;
    reg_dirty_bits_[tegra::kM3dPolygonOffsetFillEnable] |= kDirtyRaster;
    std::memset(same_dirty_span_, 0, sizeof(same_dirty_span_));
    std::memset(pure_reg_span_, 0, sizeof(pure_reg_span_));
    for (uint32_t m = 0; m < kM3dMacroBase; ++m) {
        if ((method_needs_action_[m] & 1u) != 0u) continue;
        const uint16_t db = reg_dirty_bits_[m];
        uint32_t span = 1u;
        while (m + span < kM3dMacroBase &&
               (method_needs_action_[m + span] & 1u) == 0u &&
               reg_dirty_bits_[m + span] == db) {
            ++span;
        }
        same_dirty_span_[m] = static_cast<uint16_t>(span);
        uint32_t pspan = span;
        while (m + pspan < kM3dMacroBase && (method_needs_action_[m + pspan] & 1u) == 0u) {
            ++pspan;
        }
        pure_reg_span_[m] = static_cast<uint16_t>(pspan);
    }
    auto init_default_m3d_regs = [](uint32_t* r) {
        std::memset(r, 0, kNumRegs * sizeof(uint32_t));
        r[kM3dColorMaskCommon] = 0u; // Maxwell3D hardware reset: per-RT color masks enabled (matches Lichii maxwell_3d.cpp)
        for (uint32_t i = 0; i < 8u; ++i) r[kM3dColorMask0 + i] = 0x1111u;
        r[kM3dViewportScaleOffsetEnable] = 1u;
        r[kM3dRasterizeEnable] = 1u;
        r[tegra::kM3dZetaEnable] = 1u;
        r[tegra::kM3dStencilFrontFuncMask] = 0xFFu;
        r[tegra::kM3dStencilFrontMask] = 0xFFu;
        r[tegra::kM3dStencilBackFuncMask] = 0xFFu;
        r[tegra::kM3dStencilBackMask] = 0xFFu;
        r[tegra::kM3dStencilFrontOp + 3u] = 0x207u;
        r[tegra::kM3dStencilBackOp + 3u] = 0x207u;
        r[tegra::kM3dViewportClipControl] = (3u << 11);
        r[0x556u] = 1u; // render_enable.mode = True (Maxwell3D hardware default)
        r[kM3dPointSize] = 0x3F800000u; // point_size = 1.0f (Maxwell3D hardware default)
        // Maxwell3D power-on blend defaults (matching Lichii maxwell_3d.cpp & nouveau nvc0):
        // separate_alpha=1, Add_D3D(1), One_D3D(2), Zero_D3D(1) for global and all 8 MRTs.
        r[kM3dBlendBase + 0u] = 1u;
        r[kM3dBlendBase + 1u] = 1u;
        r[kM3dBlendBase + 2u] = 2u;
        r[kM3dBlendBase + 3u] = 1u;
        r[kM3dBlendBase + 4u] = 1u;
        r[kM3dBlendBase + 5u] = 2u;
        r[kM3dBlendBase + 7u] = 1u;
        for (uint32_t i = 0; i < 8u; ++i) {
            const uint32_t b = kM3dBlendPerTarget0 + i * 8u;
            r[b + 0u] = 1u;
            r[b + 1u] = 1u;
            r[b + 2u] = 2u;
            r[b + 3u] = 1u;
            r[b + 4u] = 1u;
            r[b + 5u] = 2u;
            r[b + 6u] = 1u;
        }
    };
    init_default_m3d_regs(regs_);
    discovered_shaders_.clear();
    mme_code_ram_.assign(0x8000, 0u);
    std::memset(mme_positions_, 0, sizeof(mme_positions_));
    compute_mme_code_ram_.assign(0x8000, 0u);
    std::memset(compute_mme_positions_, 0, sizeof(compute_mme_positions_));
    last_mme_bank_hash_ = 0;
    channels_.assign(kMaxChannels, ChannelState{});
    for (auto& ch : channels_) init_default_m3d_regs(ch.regs);
    channel_count_ = 1;
    cur_channel_ = 0;
    BindChannel();
    std::fill_n(qmd_sched_, 4096u, QmdSchedEntry{});
    qmd_sched_used_ = 0;
    compute_mme_write_offset_ = 0;
    compute_mme_bind_ptr_ = 0;
    compute_mme_dirty_ = false;
    compute_tex_cb_index_ = 2u;
    mme_write_offset_ = 0;
    mme_bind_ptr_ = 0;
    mme_dirty_ = false;
    pending_macro_method_ = 0;
    pending_macro_subch_ = 0;
    pending_macro_count_ = 0;
    pending_macro_p1_gva_ = 0;
    pending_macro_p1_indirect_ = false;
    pending_indirect_gva_ = 0;
    pending_fifo_indirect_gva_ = 0;
    pending_indirect_kind_ = 0;
    pending_indirect_bv_hint_ = 0;
    pending_hle_cb_bank_ = 0;
    pending_hle_bv_off_ = UINT32_MAX;
    pending_hle_bi_off_ = UINT32_MAX;
    std::memset(mme_indirect_kind_, 0, sizeof(mme_indirect_kind_));
    for (uint32_t i = 0; i < 256u; ++i) {
        mme_indirect_bv_delta_[i] = -1;
        mme_indirect_bi_delta_[i] = -1;
    }
    rem_words_ = 0;
    rem_mode_ = 0;
    rem_method_ = 0;
    rem_subch_ = 0;
    st_cache_raw_valid_ = false;
    ReserveFrame();
    dma_scratch_src_.reserve(256u * 1024u);
    dma_scratch_dst_.reserve(256u * 1024u);
    dma_scratch_mid_.reserve(256u * 1024u);
    dma_scratch_lin_.reserve(128u * 1024u);
    std::memset(inline_cbuf_bits_, 0, sizeof(inline_cbuf_bits_));
    std::memset(inline_cbuf_bits_prev_, 0, sizeof(inline_cbuf_bits_prev_));
    std::fill_n(cbuf_hints_, sizeof(cbuf_hints_) / sizeof(cbuf_hints_[0]), ShaderCbufHint{});
    std::fill_n(hint_l1_, kHintL1Slots, HintL1Slot{});
    last_hint_vs_ = 0;
    last_hint_gs_ = 0;
    last_hint_fs_ = 0;
    last_hint_ptr_ = nullptr;
    mme64_.ReserveDmaFifo();
    if (mme64_jit_.Init(4 * 1024 * 1024)) {
        mme64_jit_.SetFastActionTable(method_needs_action_, kJitRegCap);
        mme64_jit_.SetFastDirtyTable(reg_dirty_bits_);
        mme64_jit_.SetEnableCbFastFns(true);
        mme64_jit_.SetTrustFastTables(true);
        mme64_.AttachJit(&mme64_jit_);
        platform::Log("stage1: MME64 Zen 2 JIT attached (4 MiB)");
    }
    std::memset(&jit_ctx_, 0, sizeof(jit_ctx_));
    jit_ctx_.shadow_ram_mode_plus1 = shadow_ram_mode_ + 1u;
    jit_ctx_.data_ram = channels_[cur_channel_].dram;
    jit_ctx_.read_fn = [](uint32_t m, void* u) -> uint32_t {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        return m < kNumRegs ? self->regs_[m] : 0u;
    };
    jit_ctx_.emit_fn = [](uint32_t m, uint32_t v, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        if (m < kNumRegs) {
            if (__builtin_expect(self->shadow_active_, 0) &&
                (self->shadow_ram_special_ || self->shadow_saved_[m]) &&
                !self->shadow_excluded_[m]) {
                if ((self->method_needs_action_[m] & 1u) == 0u) {
                    self->ApplyShadowRam(m, v);
                    self->regs_[m] = v;
                    if (m >= kM3dCbSize && m <= kM3dCbPos) self->jit_ctx_.cb_fast_rem = 0u;
                    self->jit_ctx_.state_dirty_mask |= self->reg_dirty_bits_[m];
                    return;
                }
                self->jit_ctx_.cb_fast_rem = 0u;
                self->WriteMethod(m, v, 0);
                return;
            }
            // Ultra-hot Maxwell3D cbuf bind fast-path FIRST (0xe02/0xe3a compute bind method dynamically!)
            const uint32_t cb_d = m - kM3dCbBindVs;
            if (cb_d <= 0x20u && (cb_d & 7u) == 0u && cb_d != 0x08u) {
                static constexpr uint8_t kCbStLut[5] = {0u, 0u, 3u, 2u, 1u};
                self->regs_[m] = v;
                const uint32_t st_idx = kCbStLut[cb_d >> 3];
                const uint32_t slot = (v >> 4) & 0x1Fu;
                if (slot < 18u) {
                    const uint32_t bit = 1u << slot;
                    const uint64_t cb_va = (static_cast<uint64_t>(self->regs_[kM3dCbAddrHi]) << 32) |
                                           self->regs_[kM3dCbAddrLo];
                    const uint32_t cb_sz = self->regs_[kM3dCbSize];
                    if ((v & 1u) != 0 && cb_va != 0) {
                        const bool was_bound = (self->cbuf_bound_mask_[st_idx] & bit) != 0u;
                        self->cbuf_bound_mask_[st_idx] |= bit;
                        if (!was_bound || self->bound_cbuf_va_[st_idx][slot] != cb_va ||
                            self->bound_cbuf_size_[st_idx][slot] != cb_sz) {
                            self->IndexCbuf(st_idx, slot, cb_va, cb_sz);
                            self->bound_cbuf_va_[st_idx][slot] = cb_va;
                            self->bound_cbuf_size_[st_idx][slot] = cb_sz;
                            self->cbuf_dirty_mask_[st_idx] |= bit;
                            self->cbuf_tracked_size_[st_idx][slot] = 0;
                            if (self->IsInlineCbuf(cb_va)) self->cbuf_is_inline_mask_[st_idx] |= bit;
                            else self->cbuf_is_inline_mask_[st_idx] &= ~bit;
                            ++self->cbuf_ver_;
                        }
                    } else if ((self->cbuf_bound_mask_[st_idx] & bit) != 0u) {
                        self->cbuf_bound_mask_[st_idx] &= ~bit;
                        self->cbuf_dirty_mask_[st_idx] &= ~bit;
                        self->OnCbufUnbound(st_idx, bit);
                        self->cbuf_tracked_size_[st_idx][slot] = 0;
                        self->cbuf_is_inline_mask_[st_idx] &= ~bit;
                        self->bound_cbuf_va_[st_idx][slot] = 0;
                        self->bound_cbuf_size_[st_idx][slot] = 0;
                        self->cbuf_host_va_[st_idx][slot] = 0;
                        ++self->cbuf_ver_;
                    }
                }
                return;
            }
            if (!self->method_needs_action_[m]) {
                if (self->regs_[m] != v) {
                    self->regs_[m] = v;
                    if (m >= kM3dCbSize && m <= kM3dCbPos) self->jit_ctx_.cb_fast_rem = 0u;
                    self->jit_ctx_.state_dirty_mask |= self->reg_dirty_bits_[m];
                }
                return;
            }
            if (m == kM3dMmeShadowRamControl) {
                self->jit_ctx_.cb_fast_rem = 0u;
                self->regs_[kM3dMmeShadowRamControl] = v;
                self->SetShadowRamMode(v);
                return;
            }
            // Ultra-hot Maxwell3D inline cbuf word upload fast-path inside MME64 macros
            if (m >= kM3dCbDataFirst && m <= kM3dCbDataLast) {
                self->jit_ctx_.cb_fast_rem = 0u;
                ++self->stats_.cb_inline_words;
                const uint64_t cb_va = (static_cast<uint64_t>(self->regs_[kM3dCbAddrHi]) << 32) |
                                       self->regs_[kM3dCbAddrLo];
                const uint32_t cb_sz = self->regs_[kM3dCbSize];
                uint32_t& cb_pos = self->regs_[kM3dCbPos];
                if (cb_va != 0 && self->gpu_va_fn_ != nullptr) {
                    // Inside GPU-indirect macros (m=0xe50), BaseVertex/BaseInstance cbuf slots are
                    // replaced by SPIR-V BuiltIn::BaseVertex/BaseInstance (GetReplaceConstBuffer),
                    // so avoid invalidating and re-copying the entire driver cbuf on every draw!
                    const bool is_hle_dp_write =
                        __builtin_expect(self->pending_indirect_gva_ != 0, 0) &&
                        (cb_pos == self->pending_hle_bv_off_ || cb_pos == self->pending_hle_bi_off_) &&
                        self->hle_dp_skip_cached_;
                    if (!is_hle_dp_write && (cb_sz == 0 || cb_pos + 4u <= cb_sz)) {
                        const uint64_t gva = cb_va + cb_pos;
                        const uint64_t page = gva & ~0xFFFull;
                        uint8_t* page_ptr = self->ResolveCbPage(page);
                        bool is_gpu_ssbo = false;
                        if (__builtin_expect(self->current_cb_page_may_ssbo_, 0) &&
                            self->MayTouchGpuWrittenSsbo(gva, 4u)) {
                            self->RecordInlineSsboWrite(gva, &v, 4u);
                            is_gpu_ssbo = self->IsInsideGpuWrittenSsbo(gva, 4u);
                        }
                        if (page_ptr != nullptr) {
                            uint8_t* dst_p = page_ptr + (gva & 0xFFFu);
                            uint32_t old_v = 0;
                            std::memcpy(&old_v, dst_p, 4);
                            if (old_v == v) {
                                cb_pos += 4u;
                                return;
                            }
                            self->PrepareInlineCbufFast(cb_va, cb_sz);
                            std::memcpy(dst_p, &v, 4);
                            if (!is_gpu_ssbo &&
                                (self->last_dirty_cb_page_va_ != page ||
                                 self->last_dirty_cb_epoch_ != self->cb_inline_epoch_)) {
                                self->MarkDirtyHostPtr(self->current_cb_page_ptr_, 4u);
                                self->last_dirty_cb_page_va_ = page;
                                self->last_dirty_cb_epoch_ = self->cb_inline_epoch_;
                            }
                        }
                    }
                    cb_pos += 4u;
                }
                return;
            }

            if (m >= kM3dIndex32First && m <= kM3dIndex8Subseq) {
                self->regs_[m] = v;
                if (m >= kM3dIndex32Subseq) {
                    ++self->cur_instance_idx_;
                    const uint32_t vcnt = (v >> 16) & 0xFFFu;
                    const uint32_t ifirst = v & 0xFFFFu;
                    const uint32_t topo = (v >> 28) & 0xFu;
                    if (!self->draws_.empty() && !self->passes_.empty() &&
                        self->draws_.back().pass_index == self->passes_.back().pass_index &&
                        self->draws_.back().vertex_count == (vcnt > 0 ? vcnt : 3u) &&
                        self->draws_.back().first_vertex == ifirst &&
                        self->draws_.back().topology == topo) {
                        ++self->draws_.back().instance_count;
                        return;
                    }
                    ++self->stats_.direct_draws;
                    self->regs_[kM3dIndexFirst] = ifirst;
                    self->regs_[kM3dIndexCount] = vcnt;
                    self->regs_[kM3dIndexFormat] = (m == kM3dIndex32Subseq) ? 2u : (m == kM3dIndex16Subseq ? 1u : 0u);
                    self->regs_[kM3dDrawBegin] = topo;
                    self->EmitDrawPacket(vcnt > 0 ? vcnt : 3u, 1, true);
                    self->regs_[kM3dVertexCount] = 0;
                    self->regs_[kM3dIndexCount] = 0;
                    return;
                }
                self->cur_instance_idx_ = 0;
                self->cur_draw_subsequent_ = false;
                ++self->stats_.direct_draws;
                self->regs_[kM3dIndexFirst] = v & 0xFFFFu;
                const uint32_t vcnt = (v >> 16) & 0xFFFu;
                self->regs_[kM3dIndexCount] = vcnt;
                self->regs_[kM3dIndexFormat] = (m == kM3dIndex32First) ? 2u : (m == kM3dIndex16First ? 1u : 0u);
                self->regs_[kM3dDrawBegin] = (v >> 28) & 0xFu;
                self->EmitDrawPacket(vcnt > 0 ? vcnt : 3u, 1, true);
                self->regs_[kM3dVertexCount] = 0;
                self->regs_[kM3dIndexCount] = 0;
                return;
            }
            if (m == kM3dSetZpassPixelCount) {
                self->regs_[m] = v;
                const bool en = (v & 1u) != 0u;
                self->zpass_ever_set_ = true;
                if (self->zpass_enabled_ && !en) self->FlushOpenOccSpan();
                self->zpass_enabled_ = en;
                return;
            }
            if (m == kM3dClearReportValue) {
                self->regs_[m] = v;
                if ((v & 0xFFu) == 0x01u) {
                    self->FlushOpenOccSpan();
                    self->zpass_acc_first_span_ = static_cast<uint32_t>(self->occ_spans_.size());
                    self->zpass_cleared_this_frame_ = true;
                }
                return;
            }
            if (m == kM3dSemReport) {
                self->regs_[m] = v;
                const uint32_t op = v & 3u;
                const uint32_t rpt = (v >> 23) & 0x1Fu;
                const bool long_rep = ((v >> 28) & 1u) == 0u;
                if (op == 2u && (rpt == 21u || rpt == 2u)) {
                    self->FlushOpenOccSpan();
                    const uint64_t sem_va = (static_cast<uint64_t>(self->regs_[kM3dSemAddrHi]) << 32) |
                                            self->regs_[kM3dSemAddrLo];
                    const uint32_t fsp = self->zpass_acc_first_span_;
                    const uint32_t spc = (self->occ_spans_.size() >= fsp)
                                             ? (static_cast<uint32_t>(self->occ_spans_.size()) - fsp)
                                             : 0u;
                    if (sem_va >= 0x100000ull && self->occ_queries_.size() < 4096u) {
                        self->occ_queries_.push_back({fsp, spc, sem_va, long_rep});
                        self->channels_[self->cur_channel_].producer_mask |= kProdOccQuery;
                        self->RecordOccFrameAddr(sem_va, spc);
                        if (long_rep) self->RecordOccFrameAddr(sem_va + 4ull, 0u);
                        return;
                    }
                } else if (op == 0u || (op == 2u && rpt == 0u)) {
                    const uint64_t sem_va = (static_cast<uint64_t>(self->regs_[kM3dSemAddrHi]) << 32) |
                                            self->regs_[kM3dSemAddrLo];
                    self->ReleaseSemaphore(sem_va, self->regs_[kM3dSemPayload], long_rep);
                    return;
                }
            }
            if (m == kM3dIndexCount) {
                self->regs_[kM3dIndexCount] = v;
                self->regs_[kM3dVertexCount] = 0;
                return;
            }
            if (m == kM3dVertexCount) {
                self->regs_[kM3dVertexCount] = v;
                self->regs_[kM3dIndexCount] = 0;
                return;
            }
            if (m == kM3dDrawBegin) {
                self->regs_[kM3dDrawBegin] = v;
                const uint32_t inst_id = (v >> 26) & 3u;
                if (inst_id == 0u) {
                    self->cur_instance_idx_ = 0;
                    self->cur_draw_subsequent_ = false;
                } else if (inst_id == 1u) {
                    ++self->cur_instance_idx_;
                    self->cur_draw_subsequent_ = true;
                } else {
                    self->cur_draw_subsequent_ = false;
                }
                return;
            }
            if (m == kM3dDrawEnd) {
                self->regs_[kM3dDrawEnd] = v;
                const bool indexed = (self->regs_[kM3dIndexCount] > 0 || self->pending_indirect_kind_ == 2u);
                uint32_t vcnt = 3u;
                if (indexed && self->regs_[kM3dIndexCount] > 0) {
                    vcnt = self->regs_[kM3dIndexCount];
                } else if (self->pending_indirect_kind_ != 0u) {
                    vcnt = 0u;
                } else if (self->regs_[kM3dVertexCount] > 0) {
                    vcnt = self->regs_[kM3dVertexCount];
                }
                if (self->pending_indirect_kind_ == 0u && (vcnt == 0 || vcnt > 1048576u)) vcnt = 3u;
                if (self->cur_draw_subsequent_ && !self->draws_.empty() && !self->passes_.empty() &&
                    self->draws_.back().pass_index == self->passes_.back().pass_index &&
                    self->draws_.back().vertex_count == vcnt &&
                    ((self->draws_.back().draw_flags & 1u) != 0u) == indexed) {
                    ++self->draws_.back().instance_count;
                } else {
                    ++self->stats_.direct_draws;
                    self->EmitDrawPacket(vcnt, 1, indexed);
                }
                self->cur_draw_subsequent_ = false;
                self->regs_[kM3dVertexCount] = 0;
                self->regs_[kM3dIndexCount] = 0;
                return;
            }
            if (m == kAmpereRootTableSelect) {
                self->root_table_sel_ = v & 7u;
                self->root_table_off_ = (v >> 8) & 0xFFu;
                return;
            }
            if (m == kAmpereRootTableLoad) {
                if (self->root_table_off_ < 256u && (self->root_table_off_ & 3u) == 0u) {
                    uint32_t& cell = self->root_tables_[self->root_table_sel_][self->root_table_off_ >> 2];
                    if (!self->root_tables_loaded_ || cell != v) {
                        cell = v;
                        self->root_tables_loaded_ = true;
                        self->root_tables_dirty_ = true;
                    }
                }
                self->root_table_off_ += 4u;
                return;
            }
            if (m == kAmpereDrawTopology) {
                self->regs_[kAmpereDrawTopology] = v;
                self->regs_[kM3dDrawBegin] = AmpereToMaxwellTopology(v);
                return;
            }
            if (m == kAmpereDrawFirstIndex) {
                self->regs_[kAmpereDrawFirstIndex] = v;
                self->regs_[kM3dIndexFirst] = v;
                return;
            }
            if (m == kAmpereDrawFirstVertex) {
                self->regs_[kAmpereDrawFirstVertex] = v;
                self->regs_[kM3dVertexFirst] = v;
                return;
            }
            if (m == kAmpereDrawIndexCount || m == kAmpereDrawVertexCount) {
                self->regs_[m] = v;
                const bool indexed = (m == kAmpereDrawIndexCount);
                self->regs_[indexed ? kM3dIndexCount : kM3dVertexCount] = v;
                self->regs_[indexed ? kM3dVertexCount : kM3dIndexCount] = 0u;
                self->cur_instance_idx_ = 0u;
                self->cur_draw_subsequent_ = false;
                const uint64_t ind_gva = self->pending_fifo_indirect_gva_;
                self->pending_fifo_indirect_gva_ = 0ull;
                const uint32_t icnt =
                    (ind_gva != 0ull)
                        ? 1u
                        : ((self->regs_[kAmpereDrawCtrl] != 0u) ? self->regs_[kAmpereDrawInstCount]
                                                                : (self->regs_[kAmpereDrawInstCount] > 0u
                                                                       ? self->regs_[kAmpereDrawInstCount]
                                                                       : 1u));
                if (ind_gva == 0ull && (v == 0u || icnt == 0u)) {
                    return;
                }
                ++self->stats_.direct_draws;
                self->EmitDrawPacket(ind_gva != 0ull ? 0u : v, icnt, indexed, ind_gva);
                self->regs_[kM3dVertexCount] = 0;
                self->regs_[kM3dIndexCount] = 0;
                return;
            }
            if (m == 0x6Du) {
                auto& up = self->upload_[0];
                if (up.active && !up.may_hit_ssbo && up.cached_dst != nullptr && up.cached_contig >= 4u &&
                    up.line_len - up.line_off >= 4u) {
                    std::memcpy(up.cached_dst, &v, 4);
                    up.cached_dst += 4;
                    up.cached_contig -= 4;
                    up.line_off += 4;
                    if (up.line_off >= up.line_len) {
                        up.line_off = 0;
                        ++up.cur_line;
                        up.cached_dst = nullptr;
                        up.cached_contig = 0;
                        if (up.cur_line >= (up.line_count > 0 ? up.line_count : 1u)) up.active = false;
                    }
                    return;
                }
            }
        }
        self->jit_ctx_.cb_fast_rem = 0u;
        self->WriteMethod(m, v, 0);
    };
    jit_ctx_.emit_cb_data_fn = [](uint32_t v, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        const uint64_t tp0 = self->prof_frame_ ? platform::NowNs() : 0ull;
        ++self->stats_.cb_inline_words;
        const uint64_t cb_va = (static_cast<uint64_t>(self->regs_[kM3dCbAddrHi]) << 32) |
                               self->regs_[kM3dCbAddrLo];
        const uint32_t cb_sz = self->regs_[kM3dCbSize];
        uint32_t& cb_pos = self->regs_[kM3dCbPos];
        if (cb_va != 0 && self->gpu_va_fn_ != nullptr) {
            const bool is_hle_dp_write =
                __builtin_expect(self->pending_indirect_gva_ != 0, 0) &&
                (cb_pos == self->pending_hle_bv_off_ || cb_pos == self->pending_hle_bi_off_) &&
                self->hle_dp_skip_cached_;
            if (!is_hle_dp_write && (cb_sz == 0 || cb_pos + 4u <= cb_sz)) {
                const uint64_t gva = cb_va + cb_pos;
                const uint64_t page = gva & ~0xFFFull;
                uint8_t* page_ptr = self->ResolveCbPage(page);
                bool is_gpu_ssbo = false;
                if (__builtin_expect(self->current_cb_page_may_ssbo_, 0) &&
                    self->MayTouchGpuWrittenSsbo(gva, 4u)) {
                    self->RecordInlineSsboWrite(gva, &v, 4u);
                    is_gpu_ssbo = self->IsInsideGpuWrittenSsbo(gva, 4u);
                }
                if (page_ptr != nullptr) {
                    uint8_t* dst_p = page_ptr + (gva & 0xFFFu);
                    uint32_t old_v = 0;
                    std::memcpy(&old_v, dst_p, 4);
                    if (old_v == v) {
                        cb_pos += 4u;
                        if (self->prof_frame_) {
                            ++self->prof_cb_noop_;
                            self->prof_cb_inline_ns_ += platform::NowNs() - tp0;
                        }
                        return;
                    }
                    self->PrepareInlineCbufFast(cb_va, cb_sz);
                    std::memcpy(dst_p, &v, 4);
                    if (!is_gpu_ssbo &&
                        (self->last_dirty_cb_page_va_ != page ||
                         self->last_dirty_cb_epoch_ != self->cb_inline_epoch_)) {
                        self->MarkDirtyHostPtr(self->current_cb_page_ptr_, 4u);
                        self->last_dirty_cb_page_va_ = page;
                        self->last_dirty_cb_epoch_ = self->cb_inline_epoch_;
                    }
                    cb_pos += 4u;
                    if (!is_gpu_ssbo && !self->current_cb_page_may_ssbo_ && !self->prof_frame_ &&
                        self->pending_indirect_gva_ == 0ull) {
                        const uint64_t next_gva = cb_va + cb_pos;
                        const uint32_t next_off = static_cast<uint32_t>(next_gva & 0xFFFu);
                        if (next_off != 0u) {
                            const uint32_t pg_rem = 0x1000u - next_off;
                            const uint32_t sz_rem = (cb_sz == 0u) ? pg_rem : ((cb_pos < cb_sz) ? (cb_sz - cb_pos) : 0u);
                            self->jit_ctx_.cb_fast_ptr = page_ptr + next_off;
                            self->jit_ctx_.cb_fast_rem = (pg_rem < sz_rem) ? pg_rem : sz_rem;
                        } else {
                            self->jit_ctx_.cb_fast_rem = 0u;
                        }
                    } else {
                        self->jit_ctx_.cb_fast_rem = 0u;
                    }
                    if (self->prof_frame_) self->prof_cb_inline_ns_ += platform::NowNs() - tp0;
                    return;
                }
            }
            cb_pos += 4u;
        }
        self->jit_ctx_.cb_fast_rem = 0u;
        if (self->prof_frame_) self->prof_cb_inline_ns_ += platform::NowNs() - tp0;
    };
    jit_ctx_.emit_cb_data_bulk_fn = [](const uint32_t* words, uint32_t count, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        self->jit_ctx_.cb_fast_rem = 0u;
        if (count == 0u) return;
        const uint64_t tp0 = self->prof_frame_ ? platform::NowNs() : 0ull;
        const uint64_t cb_va = (static_cast<uint64_t>(self->regs_[kM3dCbAddrHi]) << 32) |
                               self->regs_[kM3dCbAddrLo];
        const uint32_t cb_sz = self->regs_[kM3dCbSize];
        uint32_t& cb_pos = self->regs_[kM3dCbPos];
        if (cb_va == 0 || self->gpu_va_fn_ == nullptr ||
            __builtin_expect(self->pending_indirect_gva_ != 0, 0)) {
            for (uint32_t wi = 0u; wi < count; ++wi) {
                self->jit_ctx_.emit_cb_data_fn(words[wi], u);
            }
            return;
        }
        self->stats_.cb_inline_words += count;
        const uint32_t total_bytes = count * 4u;
        const uint32_t write_bytes = (cb_sz == 0u)
                                         ? total_bytes
                                         : (cb_pos < cb_sz ? std::min<uint32_t>(total_bytes, cb_sz - cb_pos) : 0u);
        if (write_bytes > 0u) {
            const uint8_t* src = reinterpret_cast<const uint8_t*>(words);
            uint32_t done = 0u;
            bool changed = false;
            while (done < write_bytes) {
                const uint64_t gva = cb_va + cb_pos + done;
                const uint64_t page = gva & ~0xFFFull;
                const uint32_t pg_off = static_cast<uint32_t>(gva & 0xFFFu);
                const uint32_t take = std::min<uint32_t>(write_bytes - done, 0x1000u - pg_off);
                uint8_t* page_ptr = self->ResolveCbPage(page);
                bool is_gpu_ssbo = false;
                if (__builtin_expect(self->current_cb_page_may_ssbo_, 0) &&
                    self->MayTouchGpuWrittenSsbo(gva, take)) {
                    self->RecordInlineSsboWrite(gva, src + done, take);
                    is_gpu_ssbo = self->IsInsideGpuWrittenSsbo(gva, take);
                }
                if (page_ptr != nullptr) {
                    uint8_t* dst_p = page_ptr + pg_off;
                    if (changed || std::memcmp(dst_p, src + done, take) != 0) {
                        if (!changed) self->PrepareInlineCbufFast(cb_va, cb_sz);
                        std::memcpy(dst_p, src + done, take);
                        if (!is_gpu_ssbo &&
                            (self->last_dirty_cb_page_va_ != page ||
                             self->last_dirty_cb_epoch_ != self->cb_inline_epoch_)) {
                            self->MarkDirtyHostPtr(page_ptr, 4u);
                            self->last_dirty_cb_page_va_ = page;
                            self->last_dirty_cb_epoch_ = self->cb_inline_epoch_;
                        }
                        changed = true;
                    }
                }
                done += take;
            }
        }
        cb_pos += total_bytes;
        if (self->prof_frame_) self->prof_cb_inline_ns_ += platform::NowNs() - tp0;
    };
    jit_ctx_.emit_cb_bind_fn = [](uint32_t st_idx, uint32_t v, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        self->jit_ctx_.cb_fast_rem = 0u;
        const uint32_t slot = (v >> 4) & 0x1Fu;
        if (slot < 18u) {
            const uint32_t bit = 1u << slot;
            const uint64_t cb_va = (static_cast<uint64_t>(self->regs_[kM3dCbAddrHi]) << 32) |
                                   self->regs_[kM3dCbAddrLo];
            const uint32_t cb_sz = self->regs_[kM3dCbSize];
            if ((v & 1u) != 0 && cb_va != 0) {
                const bool was_bound = (self->cbuf_bound_mask_[st_idx] & bit) != 0u;
                self->cbuf_bound_mask_[st_idx] |= bit;
                if (!was_bound || self->bound_cbuf_va_[st_idx][slot] != cb_va ||
                    self->bound_cbuf_size_[st_idx][slot] != cb_sz) {
                    self->IndexCbuf(st_idx, slot, cb_va, cb_sz);
                    self->bound_cbuf_va_[st_idx][slot] = cb_va;
                    self->bound_cbuf_size_[st_idx][slot] = cb_sz;
                    self->cbuf_dirty_mask_[st_idx] |= bit;
                    self->cbuf_tracked_size_[st_idx][slot] = 0;
                    if (self->IsInlineCbuf(cb_va)) self->cbuf_is_inline_mask_[st_idx] |= bit;
                    else self->cbuf_is_inline_mask_[st_idx] &= ~bit;
                    ++self->cbuf_ver_;
                }
            } else if ((self->cbuf_bound_mask_[st_idx] & bit) != 0u) {
                self->cbuf_bound_mask_[st_idx] &= ~bit;
                self->cbuf_dirty_mask_[st_idx] &= ~bit;
                self->OnCbufUnbound(st_idx, bit);
                self->cbuf_tracked_size_[st_idx][slot] = 0;
                self->cbuf_is_inline_mask_[st_idx] &= ~bit;
                self->bound_cbuf_va_[st_idx][slot] = 0;
                self->bound_cbuf_size_[st_idx][slot] = 0;
                self->cbuf_host_va_[st_idx][slot] = 0;
                ++self->cbuf_ver_;
            }
        }
    };
    jit_ctx_.emit_ampere_draw_fn = [](uint32_t indexed_u32, uint32_t v, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        self->jit_ctx_.cb_fast_rem = 0u;
        const bool indexed = (indexed_u32 != 0u);
        self->regs_[indexed ? kM3dIndexCount : kM3dVertexCount] = v;
        self->regs_[indexed ? kM3dVertexCount : kM3dIndexCount] = 0u;
        self->cur_instance_idx_ = 0u;
        self->cur_draw_subsequent_ = false;
        const uint64_t ind_gva = self->pending_fifo_indirect_gva_;
        self->pending_fifo_indirect_gva_ = 0ull;
        const uint32_t icnt =
            (ind_gva != 0ull)
                ? 1u
                : ((self->regs_[kAmpereDrawCtrl] != 0u) ? self->regs_[kAmpereDrawInstCount]
                                                        : (self->regs_[kAmpereDrawInstCount] > 0u
                                                               ? self->regs_[kAmpereDrawInstCount]
                                                               : 1u));
        if (ind_gva == 0ull && (v == 0u || icnt == 0u)) {
            return;
        }
        ++self->stats_.direct_draws;
        self->EmitDrawPacket(ind_gva != 0ull ? 0u : v, icnt, indexed, ind_gva);
        self->regs_[kM3dVertexCount] = 0;
        self->regs_[kM3dIndexCount] = 0;
    };
    jit_ctx_.emit_m3d_draw_fn = [](uint32_t is_end, uint32_t v, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        self->jit_ctx_.cb_fast_rem = 0u;
        if (is_end == 0u) {
            const uint32_t inst_id = (v >> 26) & 3u;
            if (inst_id == 0u) {
                self->cur_instance_idx_ = 0;
                self->cur_draw_subsequent_ = false;
            } else if (inst_id == 1u) {
                ++self->cur_instance_idx_;
                self->cur_draw_subsequent_ = true;
            } else {
                self->cur_draw_subsequent_ = false;
            }
            return;
        }
        const bool indexed = (self->regs_[kM3dIndexCount] > 0 || self->pending_indirect_kind_ == 2u);
        uint32_t vcnt = 3u;
        if (indexed && self->regs_[kM3dIndexCount] > 0) {
            vcnt = self->regs_[kM3dIndexCount];
        } else if (self->pending_indirect_kind_ != 0u) {
            vcnt = 0u;
        } else if (self->regs_[kM3dVertexCount] > 0) {
            vcnt = self->regs_[kM3dVertexCount];
        }
        if (self->pending_indirect_kind_ == 0u && (vcnt == 0 || vcnt > 1048576u)) vcnt = 3u;
        if (self->cur_draw_subsequent_ && !self->draws_.empty() && !self->passes_.empty() &&
            self->draws_.back().pass_index == self->passes_.back().pass_index &&
            self->draws_.back().vertex_count == vcnt &&
            ((self->draws_.back().draw_flags & 1u) != 0u) == indexed) {
            ++self->draws_.back().instance_count;
        } else {
            ++self->stats_.direct_draws;
            self->EmitDrawPacket(vcnt, 1, indexed);
        }
        self->cur_draw_subsequent_ = false;
        self->regs_[kM3dVertexCount] = 0;
        self->regs_[kM3dIndexCount] = 0;
    };
    jit_ctx_.emit_root_fn = [](uint32_t is_load, uint32_t v, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        if (is_load == 0u) {
            self->root_table_sel_ = v & 7u;
            self->root_table_off_ = (v >> 8) & 0xFFu;
            return;
        }
        if (self->root_table_off_ < 256u && (self->root_table_off_ & 3u) == 0u) {
            uint32_t& cell = self->root_tables_[self->root_table_sel_][self->root_table_off_ >> 2];
            if (!self->root_tables_loaded_ || cell != v) {
                cell = v;
                self->root_tables_loaded_ = true;
                self->root_tables_dirty_ = true;
            }
        }
        self->root_table_off_ += 4u;
    };
    jit_ctx_.emit_shadow_ctrl_fn = [](uint32_t v, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        self->jit_ctx_.cb_fast_rem = 0u;
        self->SetShadowRamMode(v);
    };
    jit_ctx_.user = this;
    jit_ctx_.fast_regs = regs_;
    jit_ctx_.fast_action = method_needs_action_;
    jit_ctx_.dma_fifo = nullptr;
    jit_ctx_.dma_fifo_pos = 0;
    jit_ctx_.dma_fifo_len = 0;
    jit_ctx_.fast_dirty = reg_dirty_bits_;
    jit_ctx_.shadow_saved = shadow_saved_;
    jit_ctx_.fast_reg_count = kJitRegCap;
    jit_ctx_.state_dirty_mask = kDirtyAll;

    std::memset(compute_method_needs_action_, 0, sizeof(compute_method_needs_action_));
    for (uint32_t m = kM3dMmeCodePtr; m <= kM3dMmeBindData; ++m) compute_method_needs_action_[m] = 1;
    for (uint32_t m = 0x60u; m <= 0x6Du; ++m) compute_method_needs_action_[m] = 1;
    const uint32_t comp_action_methods[] = {
        0x000u, 0x004u, 0x005u, 0x006u, 0x007u, 0x009u, 0x00Bu, 0x00Du, 0x01Bu, 0x01Eu,
        0x044u, 0x05Au, 0x087u, 0x0A5u, 0x369u, 0x3DDu, 0x4A2u, 0x4CEu, 0x5A6u,
        0x0AFu, 0x0B0u, 0x107u, kM3dSemReport,
    };
    for (uint32_t m : comp_action_methods) compute_method_needs_action_[m] = 1;
    if (compute_mme64_jit_.Init(1 * 1024 * 1024)) {
        compute_mme64_jit_.SetFastActionTable(compute_method_needs_action_, 0x800u);
        compute_mme64_.AttachJit(&compute_mme64_jit_);
    }
    if (compute_on3d_mme64_jit_.Init(1 * 1024 * 1024)) {
        compute_on3d_mme64_jit_.SetFastActionTable(compute_method_needs_action_, 0x800u);
        compute_on3d_mme64_.AttachJit(&compute_on3d_mme64_jit_);
        platform::Log("stage1: Compute MME64 Zen 2 JIT attached (1 MiB)");
    }
    std::memset(&compute_jit_ctx_, 0, sizeof(compute_jit_ctx_));
    compute_jit_ctx_.data_ram = channels_[cur_channel_].dram;
    compute_jit_ctx_.read_fn = [](uint32_t m, void* u) -> uint32_t {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        return m < 0x800u ? self->compute_regs_[m] : 0u;
    };
    compute_jit_ctx_.emit_fn = [](uint32_t m, uint32_t v, void* u) {
        auto* self = static_cast<Stage1FrontEnd*>(u);
        if (m < 0x800u && !self->compute_method_needs_action_[m]) {
            self->compute_regs_[m] = v;
            return;
        }
        if (m == 0x6Du) {
            auto& up = self->upload_[1];
            if (up.active && up.cached_dst != nullptr && up.cached_contig >= 4u &&
                up.line_len - up.line_off >= 4u) {
                std::memcpy(up.cached_dst, &v, 4);
                up.cached_dst += 4;
                up.cached_contig -= 4;
                up.line_off += 4;
                if (up.line_off >= up.line_len) {
                    up.line_off = 0;
                    ++up.cur_line;
                    up.cached_dst = nullptr;
                    up.cached_contig = 0;
                    if (up.cur_line >= (up.line_count > 0 ? up.line_count : 1u)) up.active = false;
                }
                return;
            }
        }
        self->WriteMethod(m, v, 1);
    };
    compute_jit_ctx_.user = this;
    compute_jit_ctx_.fast_regs = compute_regs_;
    compute_jit_ctx_.fast_action = compute_method_needs_action_;
    compute_jit_ctx_.dma_fifo = nullptr;
    compute_jit_ctx_.dma_fifo_pos = 0;
    compute_jit_ctx_.dma_fifo_len = 0;
    compute_jit_ctx_.fast_reg_count = 0x800u;
}

void Stage1FrontEnd::RegisterShaderCbufHints(uint64_t vs_va, uint64_t fs_va,
                                             const uint32_t need_mask[3], const uint32_t need_sizes[3][18],
                                             uint64_t gs_va) {
    if (vs_va == 0) return;
    last_hint_vs_ = 0;
    last_hint_ptr_ = nullptr;
    std::fill_n(hint_l1_, kHintL1Slots, HintL1Slot{});
    ++cbuf_ver_;
    auto round_cb_sz = [](uint32_t s) -> uint32_t {
        if (s == 0u) return 0u;
        const uint32_t r = (s + 255u) & ~255u;
        return (r < 256u) ? 256u : r;
    };
    const uint64_t kh = ((vs_va >> 8) * 0x9e3779b97f4a7c15ull) ^
                        ((gs_va >> 8) * 0x517cc1b727220a95ull) ^
                        ((fs_va >> 8) * 0xbf58476d1ce4e5b9ull);
    const uint32_t base = static_cast<uint32_t>((kh ^ (kh >> 33)) & (kCbufHintSlots - 1u));
    for (uint32_t p = 0; p < 16u; ++p) {
        auto& h = cbuf_hints_[(base + p) & (kCbufHintSlots - 1u)];
        if (h.vs_va == vs_va && h.gs_va == gs_va && h.fs_va == fs_va) {
            for (uint32_t st = 0; st < 3u; ++st) {
                h.mask[st] |= need_mask[st];
                for (uint32_t cb = 0; cb < 18u; ++cb) {
                    const uint32_t rsz = round_cb_sz(need_sizes[st][cb]);
                    if (rsz > h.sizes[st][cb]) h.sizes[st][cb] = rsz;
                }
            }
            return;
        }
        if (h.vs_va == 0) {
            h.vs_va = vs_va;
            h.gs_va = gs_va;
            h.fs_va = fs_va;
            for (uint32_t st = 0; st < 3u; ++st) {
                h.mask[st] = need_mask[st];
                for (uint32_t cb = 0; cb < 18u; ++cb) {
                    h.sizes[st][cb] = round_cb_sz(need_sizes[st][cb]);
                }
            }
            return;
        }
    }
}

bool Stage1FrontEnd::SnapshotGuestCbuf(uint64_t gva, uint32_t sz, uint64_t* out_host_va) {
    if (!ubo_ring_ || !gpu_va_fn_ || gva < 0x100000ull || sz == 0) return false;
    const uint64_t tp_snap0 = prof_frame_ ? platform::NowNs() : 0ull;
    struct SnapProfGuard {
        Stage1FrontEnd* s; uint64_t t0; uint32_t sz;
        ~SnapProfGuard() {
            if (t0 != 0ull) {
                s->prof_snap_ns_ += platform::NowNs() - t0;
                ++s->prof_snap_cnt_;
                s->prof_snap_bytes_ += sz;
            }
        }
    } snap_prof{this, tp_snap0, sz};
    void* dst_cpu = nullptr;
    uint64_t host_va = 0;
    if (gpu_va_span_fn_ != nullptr) {
        const uint8_t* src0 = nullptr;
        uint64_t contig = 0;
        if (gva == last_snap_gva_ && last_snap_ptr_ != nullptr) {
            src0 = last_snap_ptr_;
            contig = last_snap_contig_;
        } else {
            const uint32_t pslot = static_cast<uint32_t>(((gva >> 8) ^ (gva >> 18)) & (kInlineCbPtrCacheSlots - 1u));
            const auto& pe = inline_cb_ptr_cache_[pslot];
            if (pe.gva == gva && pe.ptr != nullptr) {
                src0 = pe.ptr;
                contig = pe.contig;
            } else {
                src0 = gpu_va_span_fn_(gva, &contig, gpu_va_span_user_);
                if (src0 == nullptr) return false;
                inline_cb_ptr_cache_[pslot] = {gva, src0, contig};
            }
            last_snap_gva_ = gva;
            last_snap_ptr_ = src0;
            last_snap_contig_ = contig;
        }
        if (contig >= sz) {
            if (!ubo_ring_->PushCopySlot(cur_ubo_slot_, src0, sz, 256, &host_va)) return false;
            if (out_host_va) *out_host_va = host_va;
            return true;
        }
        if (!ubo_ring_->AllocateSlot(cur_ubo_slot_, sz, 256, &dst_cpu, &host_va)) return false;
        auto* dst = static_cast<uint8_t*>(dst_cpu);
        uint32_t copied = static_cast<uint32_t>(contig < sz ? contig : sz);
        std::memcpy(dst, src0, copied);
        while (copied < sz) {
            uint64_t c2 = 0;
            const uint8_t* s2 = gpu_va_span_fn_(gva + copied, &c2, gpu_va_span_user_);
            if (s2 == nullptr || c2 == 0) break;
            const uint32_t take = (sz - copied < c2) ? (sz - copied) : static_cast<uint32_t>(c2);
            std::memcpy(dst + copied, s2, take);
            copied += take;
        }
        if (copied < sz) std::memset(dst + copied, 0, sz - copied);
        if (out_host_va) *out_host_va = host_va;
        return true;
    }
    const uint32_t first_pg_rem = 0x1000u - static_cast<uint32_t>(gva & 0xFFFu);
    if (sz <= first_pg_rem) {
        const uint8_t* src = gpu_va_fn_(gva, gpu_va_user_);
        if (src == nullptr || !ubo_ring_->PushCopySlot(cur_ubo_slot_, src, sz, 256, &host_va)) return false;
        if (out_host_va) *out_host_va = host_va;
        return true;
    }
    if (!ubo_ring_->AllocateSlot(cur_ubo_slot_, sz, 256, &dst_cpu, &host_va)) return false;
    auto* dst = static_cast<uint8_t*>(dst_cpu);
    uint32_t copied = 0;
    while (copied < sz) {
        const uint64_t pg_gva = gva + copied;
        const uint32_t pg_rem = 0x1000u - static_cast<uint32_t>(pg_gva & 0xFFFu);
        const uint32_t chunk = (sz - copied < pg_rem) ? (sz - copied) : pg_rem;
        const uint8_t* p = gpu_va_fn_(pg_gva, gpu_va_user_);
        if (p == nullptr) break;
        std::memcpy(dst + copied, p, chunk);
        copied += chunk;
    }
    if (copied < sz) std::memset(dst + copied, 0, sz - copied);
    if (copied == 0) return false;
    if (out_host_va) *out_host_va = host_va;
    return true;
}

void Stage1FrontEnd::BumpCbufFrameEpoch() {
    if (prof_frame_) ++prof_cbuf_cache_bumps_;
    ++cbuf_frame_epoch_;
    if (cbuf_frame_epoch_ == 0u) {
        std::memset(cbuf_frame_cache_, 0, sizeof(cbuf_frame_cache_));
        cbuf_frame_epoch_ = 1u;
    }
    cbuf_frame_cache_max_sz_ = 0u;
    cbuf_active_nonempty_mask_ = 0ull;
    cbuf_active_overflow_mask_ = 0ull;
    std::memset(cbuf_active_cnt_, 0, sizeof(cbuf_active_cnt_));
}

bool Stage1FrontEnd::GuestCbufMatchesSnapshot(uint64_t gva, uint32_t sz, uint64_t host_va) const {
    if (!ubo_ring_ || !gpu_va_fn_ || gva < 0x100000ull || sz == 0u) return false;
    const uint64_t rbase = ubo_ring_->GpuBase();
    const size_t rcap = ubo_ring_->Capacity();
    if (host_va < rbase || (host_va - rbase) + sz > rcap) return false;
    const uint8_t* snap = ubo_ring_->MappedBase() + (host_va - rbase);
    if (gpu_va_span_fn_ != nullptr) {
        const uint32_t pslot = static_cast<uint32_t>(((gva >> 8) ^ (gva >> 18)) & (kInlineCbPtrCacheSlots - 1u));
        const auto& pe = inline_cb_ptr_cache_[pslot];
        if (pe.gva == gva && pe.ptr != nullptr && pe.contig >= sz) {
            return std::memcmp(snap, pe.ptr, sz) == 0;
        }
        uint32_t checked = 0u;
        while (checked < sz) {
            uint64_t contig = 0u;
            const uint8_t* src = gpu_va_span_fn_(gva + checked, &contig, gpu_va_span_user_);
            if (src == nullptr || contig == 0u) return false;
            const uint32_t take = (sz - checked < contig) ? (sz - checked) : static_cast<uint32_t>(contig);
            if (std::memcmp(snap + checked, src, take) != 0) return false;
            checked += take;
        }
        return true;
    }
    uint32_t checked = 0u;
    while (checked < sz) {
        const uint64_t pg_gva = gva + checked;
        const uint32_t pg_rem = 0x1000u - static_cast<uint32_t>(pg_gva & 0xFFFu);
        const uint32_t take = (sz - checked < pg_rem) ? (sz - checked) : pg_rem;
        const uint8_t* src = gpu_va_fn_(pg_gva, gpu_va_user_);
        if (src == nullptr) return false;
        if (std::memcmp(snap + checked, src, take) != 0) return false;
        checked += take;
    }
    return true;
}

bool Stage1FrontEnd::LookupCbufFrameCache(uint64_t gva, uint32_t sz, uint64_t* out_host_va, uint32_t* out_sz) {
    const uint32_t fslot = static_cast<uint32_t>(((gva >> 8) ^ (gva >> 20)) & 4095u);
    auto& slot = cbuf_frame_cache_[fslot];
    if (slot.epoch != cbuf_frame_epoch_ || slot.gva != gva || slot.sz < sz) return false;
    if (slot.submit_epoch != cbuf_submit_epoch_) {
        bool clean_skip = false;
        if (fastmem_base_ != nullptr && gpu_va_span_fn_ != nullptr) {
            const uint8_t* dp = ActiveDirtyPages();
            if (dp != nullptr) {
                const uint32_t pslot = static_cast<uint32_t>(((gva >> 8) ^ (gva >> 18)) & (kInlineCbPtrCacheSlots - 1u));
                const auto& pe = inline_cb_ptr_cache_[pslot];
                const uint8_t* src = nullptr;
                uint64_t contig = 0u;
                if (pe.gva == gva && pe.ptr != nullptr) {
                    src = pe.ptr;
                    contig = pe.contig;
                } else {
                    src = gpu_va_span_fn_(gva, &contig, gpu_va_span_user_);
                    if (src != nullptr) inline_cb_ptr_cache_[pslot] = {gva, src, contig};
                }
                if (src != nullptr && contig >= slot.sz && src >= fastmem_base_) {
                    const uint64_t cva = static_cast<uint64_t>(src - fastmem_base_);
                    if (cva < 0x4000000000ull &&
                        !cpu::IsGuestDirtyPageRange(dp, cva, slot.sz) &&
                        (dirty_pages_next_ == nullptr ||
                         !cpu::IsGuestDirtyPageRange(dirty_pages_next_, cva, slot.sz))) {
                        clean_skip = true;
                    }
                }
            }
        }
        if (clean_skip) {
            slot.submit_epoch = cbuf_submit_epoch_;
        } else {
            const uint64_t tm0 = prof_frame_ ? platform::NowNs() : 0ull;
            const bool m1 = GuestCbufMatchesSnapshot(gva, sz, slot.host_va);
            if (!m1) {
                if (tm0 != 0ull) prof_cbuf_match_ns_ += platform::NowNs() - tm0;
                slot.epoch = 0u;
                return false;
            }
            if (slot.sz == sz || GuestCbufMatchesSnapshot(gva + sz, slot.sz - sz, slot.host_va + sz)) {
                slot.submit_epoch = cbuf_submit_epoch_;
            }
            if (tm0 != 0ull) prof_cbuf_match_ns_ += platform::NowNs() - tm0;
        }
    }
    *out_host_va = slot.host_va;
    if (out_sz) *out_sz = slot.sz;
    return true;
}

void Stage1FrontEnd::StoreCbufFrameCache(uint64_t gva, uint64_t host_va, uint32_t sz) {
    const uint32_t fslot = static_cast<uint32_t>(((gva >> 8) ^ (gva >> 20)) & 4095u);
    const bool was_active = (cbuf_frame_cache_[fslot].epoch == cbuf_frame_epoch_);
    const uint64_t prev_gva = cbuf_frame_cache_[fslot].gva;
    const uint32_t prev_sz = cbuf_frame_cache_[fslot].sz;
    cbuf_frame_cache_[fslot] = {gva, host_va, sz, cbuf_frame_epoch_, cbuf_submit_epoch_};
    const uint32_t b0 = static_cast<uint32_t>((gva >> 16) & (kCbufActiveBuckets - 1u));
    const uint32_t b1 = static_cast<uint32_t>(((gva + (sz ? sz : 1u) - 1ull) >> 16) & (kCbufActiveBuckets - 1u));
    const bool same_bkts = was_active &&
        (static_cast<uint32_t>((prev_gva >> 16) & (kCbufActiveBuckets - 1u)) == b0) &&
        (static_cast<uint32_t>(((prev_gva + (prev_sz ? prev_sz : 1u) - 1ull) >> 16) & (kCbufActiveBuckets - 1u)) == b1);
    if (!same_bkts) {
        auto add_bkt = [&](uint32_t b) {
            const uint64_t bit = 1ull << b;
            if ((cbuf_active_overflow_mask_ & bit) != 0ull) return;
            uint8_t& cnt = cbuf_active_cnt_[b];
            if (was_active) {
                for (uint32_t k = 0; k < cnt; ++k) {
                    if (cbuf_active_bkt_[b][k] == static_cast<uint16_t>(fslot)) return;
                }
            }
            if (cnt < kCbufActiveBucketCap) {
                cbuf_active_bkt_[b][cnt++] = static_cast<uint16_t>(fslot);
                cbuf_active_nonempty_mask_ |= bit;
            } else {
                cbuf_active_overflow_mask_ |= bit;
            }
        };
        add_bkt(b0);
        if (b1 != b0) add_bkt(b1);
    }
    if (sz > cbuf_frame_cache_max_sz_) cbuf_frame_cache_max_sz_ = sz;
}

void Stage1FrontEnd::InvalidateCbufFrameCacheRange(uint64_t gva, uint64_t size, bool mark_inline_bits) {
    if (size == 0 || gva < 0x100000ull) return;
    const uint64_t end = gva + size;
    if (mark_inline_bits) {
        const uint64_t base_aligned = gva & ~255ull;
        for (uint64_t p = base_aligned; p < end && p < base_aligned + 16384ull; p += 256ull) {
            const uint32_t h = static_cast<uint32_t>(((p >> 8) ^ (p >> 20)) & 65535u);
            inline_cbuf_bits_[h >> 6] |= (1ull << (h & 63u));
        }
    }
    if (cbuf_active_nonempty_mask_ == 0ull && cbuf_active_overflow_mask_ == 0ull) return;
    const uint64_t b_start = gva >> 16;
    const uint64_t b_end = (end - 1ull) >> 16;
    if (b_end - b_start >= kCbufActiveBuckets) {
        BumpCbufFrameEpoch();
        return;
    }
    for (uint64_t bi = b_start; bi <= b_end; ++bi) {
        const uint32_t b = static_cast<uint32_t>(bi & (kCbufActiveBuckets - 1u));
        const uint64_t bit = 1ull << b;
        if (__builtin_expect((cbuf_active_overflow_mask_ & bit) != 0ull, 0)) {
            BumpCbufFrameEpoch();
            return;
        }
        if ((cbuf_active_nonempty_mask_ & bit) == 0ull) continue;
        uint8_t& cnt = cbuf_active_cnt_[b];
        uint8_t w = 0u;
        for (uint32_t i = 0u; i < cnt; ++i) {
            const uint16_t fslot = cbuf_active_bkt_[b][i];
            auto& slot = cbuf_frame_cache_[fslot];
            if (slot.epoch != cbuf_frame_epoch_) continue;
            if (slot.gva < end && slot.gva + slot.sz > gva) {
                slot.epoch = 0u;
            } else {
                cbuf_active_bkt_[b][w++] = fslot;
            }
        }
        cnt = w;
        if (w == 0u) cbuf_active_nonempty_mask_ &= ~bit;
    }
}

void Stage1FrontEnd::OnSubmitBoundary() {
    if (++cbuf_submit_epoch_ == 0u) {
        BumpCbufFrameEpoch();
        cbuf_submit_epoch_ = 1u;
    }
    for (uint32_t st = 0u; st < 4u; ++st) {
        cbuf_dirty_mask_[st] |= cbuf_bound_mask_[st];
    }
    last_snap_gva_ = 0ull;
    last_snap_ptr_ = nullptr;
    last_snap_contig_ = 0ull;
    const uint64_t cur_tlb = gpu_tlb_epoch_ptr_ ? gpu_tlb_epoch_ptr_->load(std::memory_order_acquire) : 0ull;
    if (gpu_tlb_epoch_ptr_ == nullptr || cur_tlb != last_seen_tlb_epoch_) {
        last_seen_tlb_epoch_ = cur_tlb;
        for (auto& s : inline_cb_ptr_cache_) s = {};
        ClearCbPageCache();
    }
}

void Stage1FrontEnd::FlushDeferredCbufsNow() {
    if (def_cb_pending_ == 0u || draw_resources_.empty()) return;
    uint64_t last_bva = 0, last_hva = 0;
    uint32_t last_bsz = 0;
    const DrawCbufBlock* prev_blk = nullptr;
    for (size_t i = 0; i < draw_resources_.size(); ++i) {
        DrawCbufBlock* blk = draw_resources_[i].cbufs;
        if (blk == nullptr || blk == prev_blk) continue;
        prev_blk = blk;
        for (uint32_t st = 0u; st < 3u; ++st) {
            uint32_t def = blk->guest_mask[st] & ~blk->valid_mask[st];
            while (def != 0u) {
                const uint32_t sl = static_cast<uint32_t>(__builtin_ctz(def));
                def &= def - 1u;
                auto& entry = blk->Entry(st, sl);
                const uint64_t bva = entry.guest_va;
                const uint32_t bsz = entry.size ? entry.size : 256u;
                uint64_t hva = 0;
                if (bva == last_bva && bsz <= last_bsz && last_hva != 0) {
                    hva = last_hva;
                } else if (LookupCbufFrameCache(bva, bsz, &hva)) {
                    last_bva = bva;
                    last_bsz = bsz;
                    last_hva = hva;
                } else if (SnapshotGuestCbuf(bva, bsz, &hva)) {
                    StoreCbufFrameCache(bva, hva, bsz);
                    last_bva = bva;
                    last_bsz = bsz;
                    last_hva = hva;
                }
                if (hva != 0) {
                    entry.host_va = hva;
                    __atomic_store_n(&blk->valid_mask[st], blk->valid_mask[st] | (1u << sl), __ATOMIC_RELEASE);
                    if (blk == last_cbuf_block_) last_cbuf_block_ = nullptr;
                    if (def_cb_pending_ > 0u) --def_cb_pending_;
                    ++cbuf_ver_;
                }
            }
        }
    }
    if (++def_page_epoch_ == 0u) {
        std::memset(deferred_pages_, 0, sizeof(deferred_pages_));
        def_page_epoch_ = 1u;
    }
    std::memset(cbuf_tracked_size_, 0, sizeof(cbuf_tracked_size_));
    std::memset(inline_scanned_, 0, sizeof(inline_scanned_));
}

namespace {
constexpr uint32_t CbufBindingBucket(uint64_t gva) {
    return static_cast<uint32_t>(((gva >> 16) ^ (gva >> 28)) & 127u);
}
constexpr uint32_t CbufSpanSize(uint32_t size) {
    return size ? std::min(size, 65536u) : 256u;
}
} // namespace

namespace {
inline uint64_t CbufKbMask(uint32_t lo, uint32_t hi) {
    const uint32_t k0 = lo >> 10;
    const uint32_t k1 = hi >> 10;
    const uint32_t cnt = (k1 - k0) + 1u;
    return (cnt >= 64u) ? ~0ull : (((1ull << cnt) - 1ull) << k0);
}
} // namespace

inline void Stage1FrontEnd::IndexCbuf(uint32_t stage, uint32_t slot, uint64_t gva, uint32_t size) {
    const uint32_t span = CbufSpanSize(size);
    const uint32_t bit = 1u << slot;
    const uint32_t b0 = CbufBindingBucket(gva);
    cbuf_candidates_[b0][stage] |= bit;
    const uint32_t b1 = CbufBindingBucket(gva + span - 1u);
    if (__builtin_expect(b1 != b0, 0)) cbuf_candidates_[b1][stage] |= bit;
    if (__builtin_expect(prep_cache_va_ != 0ull, 1)) {
        if ((prep_cache_mask_[stage] & bit) != 0u ||
            (gva < prep_cache_end_ && gva + span > prep_cache_va_)) {
            prep_cache_va_ = 0ull;
        }
    }
}

// Preserve the version visible to earlier deferred draws before modifying guest bytes.
void Stage1FrontEnd::PrepareInlineCbuf(uint64_t cb_va, uint32_t cb_sz) {
    const uint32_t size = cb_sz ? cb_sz : 65536u;
    if (last_inline_cb_va_ == cb_va && last_inline_cb_epoch_ == cb_inline_epoch_ &&
        last_inline_cb_size_ >= size) return;
    const uint32_t hc = static_cast<uint32_t>(((cb_va >> 8) ^ (cb_va >> 20)) & 65535u);
    const uint64_t end = cb_va + size;
    if (__builtin_expect(prep_cache_va_ == cb_va && end <= prep_cache_end_ && !prep_cache_other_overlap_, 1)) {
        InvalidateCbufFrameCacheRange(cb_va, size, /*mark_inline_bits=*/false);
        cbuf_dirty_mask_[0] |= prep_cache_mask_[0];
        cbuf_dirty_mask_[1] |= prep_cache_mask_[1];
        cbuf_dirty_mask_[2] |= prep_cache_mask_[2];
        cbuf_dirty_mask_[3] |= prep_cache_mask_[3];
        last_inline_cb_va_ = cb_va;
        last_inline_cb_epoch_ = cb_inline_epoch_;
        last_inline_cb_size_ = size;
        return;
    }
    bool mark_ok = true;
    if (__builtin_expect(def_cb_pending_ != 0u, 0)) {
        const uint64_t b0 = cb_va >> 16;
        const uint64_t b1 = (cb_va + size - 1ull) >> 16;
        if (b0 == b1) {
            const auto& page = deferred_pages_[((b0 ^ (b0 >> 12)) & 4095u)];
            const uint16_t btag = static_cast<uint16_t>((b0 >> 12) & 0x7FFFu);
            const auto& checked = inline_scanned_[((cb_va >> 8) ^ (cb_va >> 20)) & 127u];
            const size_t start = (checked.gva == cb_va && checked.size >= size) ? checked.end : 0;
            const uint64_t wmask = CbufKbMask(static_cast<uint32_t>(cb_va & 0xFFFFu),
                                              static_cast<uint32_t>((cb_va + size - 1ull) & 0xFFFFu));
            if (page.epoch == def_page_epoch_ && page.version > start &&
                (page.tag == btag || page.tag == 0xFFFFu) &&
                (page.kb_mask & wmask) != 0ull) {
                mark_ok = MarkInlineCbufInternal(cb_va, size);
            }
        } else {
            mark_ok = MarkInlineCbufInternal(cb_va, size);
        }
    }

    inline_cbuf_bits_[hc >> 6] |= 1ull << (hc & 63u);
    InvalidateCbufFrameCacheRange(cb_va, size, /*mark_inline_bits=*/true);
    const auto& first = cbuf_candidates_[CbufBindingBucket(cb_va)];
    const auto& last = cbuf_candidates_[CbufBindingBucket(end - 1u)];
    uint32_t hit_mask[4]{};
    bool other_overlap = false;
    const uint32_t st_max = ((cbuf_bound_mask_[2] | cbuf_bound_mask_[3]) != 0u) ? 4u : 2u;
    for (uint32_t st = 0; st < st_max; ++st) {
        uint32_t bm = cbuf_bound_mask_[st];
        if (size <= 65536u) bm &= first[st] | last[st];
        while (bm != 0) {
            const uint32_t sl = static_cast<uint32_t>(__builtin_ctz(bm));
            bm &= bm - 1u;
            const uint64_t bound = bound_cbuf_va_[st][sl];
            if (bound != cb_va) {
                if (bound >= end || bound + CbufSpanSize(bound_cbuf_size_[st][sl]) <= cb_va) continue;
                other_overlap = true;
                const uint32_t hb = static_cast<uint32_t>(((bound >> 8) ^ (bound >> 20)) & 4095u);
                if (cbuf_frame_cache_[hb].gva == bound) cbuf_frame_cache_[hb].epoch = 0;
            }
            const uint32_t bit = 1u << sl;
            hit_mask[st] |= bit;
            cbuf_dirty_mask_[st] |= bit;
            if ((cbuf_is_inline_mask_[st] & bit) == 0u) {
                cbuf_is_inline_mask_[st] |= bit;
                ++cbuf_ver_;
            }
        }
    }
    if (mark_ok) {
        prep_cache_va_ = cb_va;
        prep_cache_end_ = end;
        prep_cache_mask_[0] = hit_mask[0];
        prep_cache_mask_[1] = hit_mask[1];
        prep_cache_mask_[2] = hit_mask[2];
        prep_cache_mask_[3] = hit_mask[3];
        prep_cache_other_overlap_ = other_overlap;
    } else {
        prep_cache_va_ = 0ull;
    }
    last_inline_cb_va_ = cb_va;
    last_inline_cb_epoch_ = cb_inline_epoch_;
    last_inline_cb_size_ = size;
}

namespace {
constexpr uint32_t CbufPageBucket(uint64_t page) {
    return static_cast<uint32_t>((page ^ (page >> 12)) & 4095u);
}
}

inline void Stage1FrontEnd::TrackDeferredCbuf(uint32_t stage, uint32_t slot, uint64_t gva, uint32_t size) {
    uint32_t& tracked = cbuf_tracked_size_[stage][slot];
    if (__builtin_expect(tracked >= size, 1)) return;
    tracked = size;
    const uint16_t version = static_cast<uint16_t>(draw_resources_.size());
    const uint16_t draw_idx = static_cast<uint16_t>(version - 1u);
    // A binding of at most 64 KiB touches at most two guest blocks.
    const uint64_t last = gva + size - 1u;
    const uint64_t b0 = gva >> 16;
    const uint64_t b1 = last >> 16;
    if (__builtin_expect(b0 == b1, 1)) {
        auto& page = deferred_pages_[CbufPageBucket(b0)];
        const uint16_t btag = static_cast<uint16_t>((b0 >> 12) & 0x7FFFu);
        const uint64_t km = CbufKbMask(static_cast<uint32_t>(gva & 0xFFFFu),
                                       static_cast<uint32_t>(last & 0xFFFFu));
        if (page.epoch != def_page_epoch_) {
            page.kb_mask = km;
            page.version = version;
            page.first_draw = draw_idx;
            page.tag = btag;
            page.epoch = def_page_epoch_;
        } else {
            page.kb_mask |= km;
            page.version = version;
            if (page.tag != btag) page.tag = 0xFFFFu;
        }
        return;
    }
    for (uint64_t block = b0; block <= b1; ++block) {
        auto& page = deferred_pages_[CbufPageBucket(block)];
        const uint16_t btag = static_cast<uint16_t>((block >> 12) & 0x7FFFu);
        const uint32_t lo = block == b0 ? static_cast<uint32_t>(gva & 0xFFFFu) : 0u;
        const uint32_t hi = block == b1 ? static_cast<uint32_t>(last & 0xFFFFu) : 65535u;
        const uint64_t km = CbufKbMask(lo, hi);
        if (page.epoch != def_page_epoch_) {
            page.kb_mask = km;
            page.version = version;
            page.first_draw = draw_idx;
            page.tag = btag;
            page.epoch = def_page_epoch_;
        } else {
            page.kb_mask |= km;
            page.version = version;
            if (page.tag != btag) page.tag = 0xFFFFu;
        }
    }
}

void Stage1FrontEnd::MarkInlineCbuf(uint64_t gva, uint64_t size) {
    (void)MarkInlineCbufInternal(gva, size);
}

bool Stage1FrontEnd::MarkInlineCbufInternal(uint64_t gva, uint64_t size) {
    if (gva < 0x100000ull || size == 0 || def_cb_pending_ == 0u) return true;
    const uint64_t end = gva + size;
    const uint64_t b0 = gva >> 16;
    const uint64_t b1 = (end - 1ull) >> 16;
    auto& checked = inline_scanned_[((gva >> 8) ^ (gva >> 20)) & 127u];
    size_t start = (checked.gva == gva && checked.size >= size) ? checked.end : 0;
    // Exact 64 KiB block tag + 1 KiB bitmask rejects non-overlapping writes (e.g. QMDs
    // or other buffers sharing a 64 KiB pool with deferred CBUFs, or hash collisions) in O(1),
    // and narrows any real scan to [min_first_draw, cur_n).
    if (__builtin_expect(b1 - b0 < 64ull, 1)) {
        size_t min_first = draw_resources_.size();
        for (uint64_t block = b0; ; ++block) {
            const auto& page = deferred_pages_[CbufPageBucket(block)];
            if (page.epoch == def_page_epoch_ && page.version > start) {
                const uint16_t btag = static_cast<uint16_t>((block >> 12) & 0x7FFFu);
                if (page.tag == btag || page.tag == 0xFFFFu) {
                    const uint32_t lo = (block == b0) ? static_cast<uint32_t>(gva & 0xFFFFu) : 0u;
                    const uint32_t hi = (block == b1) ? static_cast<uint32_t>((end - 1ull) & 0xFFFFu) : 65535u;
                    if ((page.kb_mask & CbufKbMask(lo, hi)) != 0ull) {
                        if (page.first_draw < min_first) min_first = page.first_draw;
                    }
                }
            }
            if (block == b1) break;
        }
        if (min_first >= draw_resources_.size()) return true;
        if (min_first > start) start = min_first;
    }
    uint64_t last_bva = 0, last_hva = 0;
    uint32_t last_bsz = 0;
    bool complete = true;
    const DrawCbufBlock* prev_blk = nullptr;
    for (size_t i = start; i < draw_resources_.size(); ++i) {
        DrawCbufBlock* blk = draw_resources_[i].cbufs;
        if (blk == nullptr || blk == prev_blk) continue;
        prev_blk = blk;
        for (uint32_t st = 0; st < 3u; ++st) {
            uint32_t def = blk->guest_mask[st] & ~blk->valid_mask[st];
            while (def != 0) {
                const uint32_t sl = static_cast<uint32_t>(__builtin_ctz(def));
                def &= def - 1u;
                auto& entry = blk->Entry(st, sl);
                const uint64_t bva = entry.guest_va;
                const uint32_t bsz = entry.size ? entry.size : 256u;
                if (bva < end && (bva + bsz) > gva) {
                    const uint32_t hb = static_cast<uint32_t>(((bva >> 8) ^ (bva >> 20)) & 4095u);
                    inline_cbuf_bits_[hb >> 6] |= (1ull << (hb & 63u));
                    uint64_t hva = 0;
                    if (bva == last_bva && bsz <= last_bsz && last_hva != 0) {
                        hva = last_hva;
                    } else if (SnapshotGuestCbuf(bva, bsz, &hva)) {
                        last_bva = bva;
                        last_bsz = bsz;
                        last_hva = hva;
                    }
                    if (hva != 0) {
                        entry.host_va = hva;
                        // Sole writer (Stage1FrontEnd); release store publishes entry.host_va to prefix planner.
                        __atomic_store_n(&blk->valid_mask[st], blk->valid_mask[st] | (1u << sl), __ATOMIC_RELEASE);
                        if (blk == last_cbuf_block_) last_cbuf_block_ = nullptr;
                        if (def_cb_pending_ > 0) --def_cb_pending_;
                        ++cbuf_ver_;
                    } else {
                        complete = false;
                    }
                }
            }
        }
    }
    if (complete) checked = {gva, size, draw_resources_.size()};
    return complete;
}

void Stage1FrontEnd::RecordShaderVa(uint32_t stage, uint64_t va) {
    if (va == 0 || stage >= 6 || discovered_shaders_.size() >= 256) return;
    for (const auto& s : discovered_shaders_) {
        if (s.gpu_va == va && s.stage == stage) return;
    }
    discovered_shaders_.push_back({stage, va});
}

void Stage1FrontEnd::BindChannel() {
    ChannelState& c = channels_[cur_channel_];
    compute_regs_ = c.compute_regs;
    compute_jit_ctx_.fast_regs = c.compute_regs;
    compute_jit_ctx_.data_ram = c.dram;
    jit_ctx_.data_ram = c.dram;
    mme64_.ShareDataRam(c.dram);
    compute_mme64_.ShareDataRam(c.dram);
    compute_on3d_mme64_.ShareDataRam(c.dram);
}

void Stage1FrontEnd::SelectChannel(int32_t id) {
    if (channels_[cur_channel_].id == id) return;
    uint32_t slot = 0;
    while (slot < channel_count_ && channels_[slot].id != id) ++slot;
    if (slot == channel_count_) {
        if (channel_count_ == kMaxChannels) return; // table full: keeps sharing the current channel's state
        channels_[channel_count_++].id = id;
    }
    SwitchChannel(slot);
}

void Stage1FrontEnd::SwitchChannel(uint32_t slot) {
    if (slot == cur_channel_) return;
    MarkComputeBarrier(0u);
    ChannelState& o = channels_[cur_channel_];
    o.rem_words = rem_words_;
    o.rem_mode = rem_mode_;
    o.rem_method = rem_method_;
    o.rem_subch = rem_subch_;
    o.pend_method = pending_macro_method_;
    o.pend_subch = pending_macro_subch_;
    o.pend_p1_gva = pending_macro_p1_gva_;
    o.pend_p1_indirect = pending_macro_p1_indirect_;
    o.pend_words.assign(pending_macro_buf_, pending_macro_buf_ + pending_macro_count_);
    o.sem_addr = pull_sem_addr_;
    o.sem_payload = pull_sem_payload_;
    o.rt_dirty = (jit_ctx_.state_dirty_mask & kDirtyRt) != 0u;
    std::memcpy(o.subch_class, subch_class_, sizeof(subch_class_));
    std::memcpy(o.regs, regs_, kNumRegs * sizeof(uint32_t));
    if (shadow_dirty_cnt_ != 0u || o.shadow_dirty_cnt != 0u) {
        std::memcpy(o.shadow_regs, shadow_regs_, kNumRegs * sizeof(uint32_t));
        std::memcpy(o.shadow_saved, shadow_saved_, kNumRegs * sizeof(uint8_t));
    }
    o.shadow_dirty_cnt = shadow_dirty_cnt_;
    o.shadow_ram_mode = shadow_ram_mode_;
    if (shadow_dirty_cnt_ != 0u) {
        for (size_t m = 0x80u; m < kNumRegs; ++m) {
            if (shadow_saved_[m]) method_needs_action_[m] &= ~static_cast<uint8_t>(2u);
        }
    }
    o.zeta_va = current_zeta_va_;
    o.tic_pool_va = tic_pool_va_;
    o.tsc_pool_va = tsc_pool_va_;
    o.program_region_va = program_region_va_;
    std::memcpy(o.bound_cbuf_va, bound_cbuf_va_, sizeof(bound_cbuf_va_));
    std::memcpy(o.bound_cbuf_size, bound_cbuf_size_, sizeof(bound_cbuf_size_));
    std::memcpy(o.cbuf_bound_mask, cbuf_bound_mask_, sizeof(cbuf_bound_mask_));
    std::memcpy(o.root_tables, root_tables_, sizeof(root_tables_));
    o.root_table_sel = root_table_sel_;
    o.root_table_off = root_table_off_;
    o.root_tables_loaded = root_tables_loaded_;
    o.dma_sem_addr = dma_sem_addr_;
    o.dma_sem_payload = dma_sem_payload_;
    o.dma_src_addr = dma_src_addr_;
    o.dma_dst_addr = dma_dst_addr_;
    o.dma_pitch_in = dma_pitch_in_;
    o.dma_pitch_out = dma_pitch_out_;
    o.dma_line_len = dma_line_len_;
    o.dma_line_count = dma_line_count_;
    std::memcpy(o.dma_remap, dma_remap_, sizeof(dma_remap_));
    std::memcpy(o.dma_dst_params, dma_dst_params_, sizeof(dma_dst_params_));
    std::memcpy(o.dma_src_params, dma_src_params_, sizeof(dma_src_params_));
    std::memcpy(o.fermi2d_regs, fermi2d_regs_, sizeof(fermi2d_regs_));
    std::memcpy(o.upload, upload_, sizeof(upload_));
    o.mme_write_offset = mme_write_offset_;
    o.mme_bind_ptr = mme_bind_ptr_;
    o.compute_mme_write_offset = compute_mme_write_offset_;
    o.compute_mme_bind_ptr = compute_mme_bind_ptr_;
    o.compute_tex_cb_index = compute_tex_cb_index_;

    cur_channel_ = slot;
    const ChannelState& n = channels_[slot];
    rem_words_ = n.rem_words;
    rem_mode_ = n.rem_mode;
    rem_method_ = n.rem_method;
    rem_subch_ = n.rem_subch;
    pending_macro_method_ = n.pend_method;
    pending_macro_subch_ = n.pend_subch;
    pending_macro_p1_gva_ = n.pend_p1_gva;
    pending_macro_p1_indirect_ = n.pend_p1_indirect;
    pending_macro_count_ = static_cast<uint32_t>(n.pend_words.size());
    if (pending_macro_count_ != 0) std::memcpy(pending_macro_buf_, n.pend_words.data(), pending_macro_count_ * sizeof(uint32_t));
    pull_sem_addr_ = n.sem_addr;
    pull_sem_payload_ = n.sem_payload;
    std::memcpy(subch_class_, n.subch_class, sizeof(subch_class_));
    const bool prev_had_shadow = (shadow_dirty_cnt_ != 0u);
    std::memcpy(regs_, n.regs, kNumRegs * sizeof(uint32_t));
    if (n.shadow_dirty_cnt != 0u) {
        std::memcpy(shadow_regs_, n.shadow_regs, kNumRegs * sizeof(uint32_t));
        std::memcpy(shadow_saved_, n.shadow_saved, kNumRegs * sizeof(uint8_t));
    } else if (prev_had_shadow) {
        std::memset(shadow_saved_, 0, kNumRegs * sizeof(uint8_t));
    }
    shadow_dirty_cnt_ = n.shadow_dirty_cnt;
    if (shadow_dirty_cnt_ != 0u) {
        for (size_t m = 0x80u; m < kNumRegs; ++m) {
            if (shadow_saved_[m]) method_needs_action_[m] |= 2u;
        }
    }
    RebuildShadowBlkMask();
    SetShadowRamMode(n.shadow_ram_mode);
    regs_[kM3dMmeShadowRamControl] = (regs_[kM3dMmeShadowRamControl] & ~3u) | shadow_ram_mode_;
    current_zeta_va_ = n.zeta_va;
    tic_pool_va_ = n.tic_pool_va;
    tsc_pool_va_ = n.tsc_pool_va;
    program_region_va_ = n.program_region_va;
    std::memcpy(bound_cbuf_va_, n.bound_cbuf_va, sizeof(bound_cbuf_va_));
    std::memcpy(bound_cbuf_size_, n.bound_cbuf_size, sizeof(bound_cbuf_size_));
    std::memcpy(cbuf_bound_mask_, n.cbuf_bound_mask, sizeof(cbuf_bound_mask_));
    std::memcpy(root_tables_, n.root_tables, sizeof(root_tables_));
    root_table_sel_ = n.root_table_sel;
    root_table_off_ = n.root_table_off;
    root_tables_loaded_ = n.root_tables_loaded;
    root_tables_dirty_ = root_tables_loaded_;
    root_tables_host_va_ = 0;
    dma_sem_addr_ = n.dma_sem_addr;
    dma_sem_payload_ = n.dma_sem_payload;
    dma_src_addr_ = n.dma_src_addr;
    dma_dst_addr_ = n.dma_dst_addr;
    dma_pitch_in_ = n.dma_pitch_in;
    dma_pitch_out_ = n.dma_pitch_out;
    dma_line_len_ = n.dma_line_len;
    dma_line_count_ = n.dma_line_count;
    std::memcpy(dma_remap_, n.dma_remap, sizeof(dma_remap_));
    std::memcpy(dma_dst_params_, n.dma_dst_params, sizeof(dma_dst_params_));
    std::memcpy(dma_src_params_, n.dma_src_params, sizeof(dma_src_params_));
    std::memcpy(fermi2d_regs_, n.fermi2d_regs, sizeof(fermi2d_regs_));
    std::memcpy(upload_, n.upload, sizeof(upload_));
    mme_write_offset_ = n.mme_write_offset;
    mme_bind_ptr_ = n.mme_bind_ptr;
    compute_mme_write_offset_ = n.compute_mme_write_offset;
    compute_mme_bind_ptr_ = n.compute_mme_bind_ptr;
    compute_tex_cb_index_ = n.compute_tex_cb_index;
    std::memset(cbuf_host_va_, 0, sizeof(cbuf_host_va_));
    std::memset(cbuf_host_sz_, 0, sizeof(cbuf_host_sz_));
    std::memset(cbuf_tracked_size_, 0, sizeof(cbuf_tracked_size_));
    std::memset(cbuf_candidates_, 0, sizeof(cbuf_candidates_));
    for (uint32_t st = 0; st < 4u; ++st) {
        cbuf_dirty_mask_[st] = cbuf_bound_mask_[st];
        uint32_t im = 0u;
        uint32_t bm = cbuf_bound_mask_[st];
        while (bm != 0u) {
            const uint32_t sl = static_cast<uint32_t>(__builtin_ctz(bm));
            bm &= bm - 1u;
            const uint64_t va = bound_cbuf_va_[st][sl];
            IndexCbuf(st, sl, va, bound_cbuf_size_[st][sl]);
            if (IsInlineCbuf(va)) im |= (1u << sl);
        }
        cbuf_is_inline_mask_[st] = im;
    }
    ++cbuf_ver_;
    last_cbuf_ver_ = 0;
    last_cbuf_stages_ = 0;
    last_inline_cb_va_ = 0;
    last_inline_cb_epoch_ = 0;
    prep_cache_va_ = 0;
    prep_cache_end_ = 0;
    std::memset(prep_cache_mask_, 0, sizeof(prep_cache_mask_));
    prep_cache_other_overlap_ = false;
    current_cb_page_va_ = 0;
    current_cb_page_ptr_ = nullptr;
    jit_ctx_.state_dirty_mask = kDirtyAll | (n.rt_dirty ? kDirtyRt : 0u);
    channel_rt_stale_ = true;
    st_cache_raw_valid_ = false;
    suspend_now_ = n.suspended;
    BindChannel();
}

bool Stage1FrontEnd::SemaphoreWord(uint64_t addr, uint32_t* out) const {
    for (uint32_t h = static_cast<uint32_t>((addr >> 2) * 2654435761ull) & (kSemSlots - 1u), p = 0; p < 64u; ++p) {
        const SemEntry& e = sem_table_[(h + p) & (kSemSlots - 1u)];
        if (e.addr == addr) {
            *out = e.value;
            return true;
        }
        if (e.addr == 0) break;
    }
    if (gpu_va_fn_ != nullptr) {
        if (const uint8_t* p8 = gpu_va_fn_(addr, gpu_va_user_)) {
            std::memcpy(out, p8, 4);
            return true;
        }
    }
    return false;
}

bool Stage1FrontEnd::IsGpuReleasedSemaphore(uint64_t addr) const {
    if (addr == 0) return false;
    for (uint32_t h = static_cast<uint32_t>((addr >> 2) * 2654435761ull) & (kSemSlots - 1u), p = 0; p < 64u; ++p) {
        const SemEntry& e = sem_table_[(h + p) & (kSemSlots - 1u)];
        if (e.addr == 0) return false;
        if (e.addr == addr) return (e.flags & 1u) != 0u;
    }
    return false;
}

void Stage1FrontEnd::MarkExternalUnmetSemaphore(uint64_t addr) {
    ++report_generation_;
    if (addr == 0) return;
    if (sem_table_used_ > (kSemSlots * 3u) / 4u) return;
    for (uint32_t h = static_cast<uint32_t>((addr >> 2) * 2654435761ull) & (kSemSlots - 1u), p = 0; p < 64u; ++p) {
        SemEntry& e = sem_table_[(h + p) & (kSemSlots - 1u)];
        if (e.addr == addr) {
            if ((e.flags & 1u) == 0u) e.flags |= 2u;
            return;
        }
        if (e.addr == 0) {
            ++sem_table_used_;
            sem_words_.Add(addr);
            e.addr = addr;
            e.value = 0;
            e.flags = 2u;
            return;
        }
    }
}

bool Stage1FrontEnd::AcquireMet(uint64_t addr, uint32_t op, uint32_t value, uint8_t* out_prod_mask,
                               uint64_t* cpu_poll_generation) const {
    if (out_prod_mask) *out_prod_mask = kProdNone;
    auto match = [&](uint32_t cur) {
        return op == 1u ? cur == value : (op == 4u ? cur >= value : (cur & value) != 0u);
    };
    // A parked channel may be tested thousands of times per submission.
    // Cache only a negative probe of the parser-owned report table. Guest
    // memory, address translation and mirror eligibility remain live.
    if (cpu_poll_generation && *cpu_poll_generation == report_generation_ && gpu_va_fn_ != nullptr) {
        if (const uint8_t* p8 = gpu_va_fn_(addr, gpu_va_user_)) {
            uint32_t stored;
            std::memcpy(&stored, p8, 4);
            return match(stored);
        }
    }
    bool mirror_candidate = false;
    auto check_mirrored_second_page = [&]() -> bool {
        const uint64_t mirror_src = addr + 0x1000ull;
        for (uint32_t h = static_cast<uint32_t>((mirror_src >> 2) * 2654435761ull) & (kSemSlots - 1u), p = 0;
             p < 64u; ++p) {
            const SemEntry& e = sem_table_[(h + p) & (kSemSlots - 1u)];
            if (e.addr == 0) break;
            if (e.addr == mirror_src && (e.flags & 1u) != 0u && match(e.value)) {
                mirror_candidate = true;
                if (sem_first_page_fn_ == nullptr || !sem_first_page_fn_(addr, sem_first_page_user_)) return false;
                if (out_prod_mask) *out_prod_mask = e.producer_mask;
                return true;
            }
        }
        return false;
    };
    for (uint32_t h = static_cast<uint32_t>((addr >> 2) * 2654435761ull) & (kSemSlots - 1u), p = 0; p < 64u; ++p) {
        const SemEntry& e = sem_table_[(h + p) & (kSemSlots - 1u)];
        if (e.addr == 0) break;
        if (e.addr != addr) continue;
        // An acquire address that was never GPU-released and already had to be forced at EndFrame
        // is a CPU/display-signaled external fence (e.g. swapchain acquire); don't stall graphics on it.
        if ((e.flags & 1u) == 0u && (e.flags & 2u) != 0u) return true;
        if (match(e.value)) {
            if (out_prod_mask && (e.flags & 1u) != 0u) *out_prod_mask = e.producer_mask;
            return true;
        }
        if (check_mirrored_second_page()) return true;
        uint32_t stored = 0; // the CPU may advance a released word too
        if (cpu_poll_generation && !mirror_candidate) *cpu_poll_generation = report_generation_;
        const uint8_t* p8 = gpu_va_fn_ != nullptr ? gpu_va_fn_(addr, gpu_va_user_) : nullptr;
        if (p8 != nullptr) std::memcpy(&stored, p8, 4);
        return p8 != nullptr && match(stored);
    }
    if (check_mirrored_second_page()) return true;
    // Cross-channel GPU-to-GPU sync uses op==1 (EQUAL) / op==8 (MASK); if the producing channel has
    // not released this address yet (e.g. first frame or async compute submitted ahead of graphics),
    // verify against guest memory so the consumer parks until the matching release arrives.
    // op==4 (GEQ) paces a channel against the guest CPU, which is already ahead of Stage 1.
    if ((op == 1u || op == 8u) && gpu_va_fn_ != nullptr && addr >= 0x100000ull) {
        if (const uint8_t* p8 = gpu_va_fn_(addr, gpu_va_user_)) {
            if (cpu_poll_generation && !mirror_candidate) *cpu_poll_generation = report_generation_;
            uint32_t stored = 0;
            std::memcpy(&stored, p8, 4);
            return match(stored);
        }
    }
    return true;
}

void Stage1FrontEnd::ReleaseSemaphore(uint64_t addr, uint32_t payload, bool long_report, ReleasePoint point) {
    ++report_generation_;
    const uint8_t prod_mask = channels_[cur_channel_].producer_mask;
    const int32_t ch_id = channels_[cur_channel_].id;
    if (sem_table_used_ > (kSemSlots * 3u) / 4u) { // rarely: fall back to guest memory
        for (SemEntry& e : sem_table_) e = {};
        sem_table_used_ = 0;
        sem_words_.Clear();
    }
    if (addr != 0) {
        for (uint32_t h = static_cast<uint32_t>((addr >> 2) * 2654435761ull) & (kSemSlots - 1u), p = 0; p < 64u; ++p) {
            SemEntry& e = sem_table_[(h + p) & (kSemSlots - 1u)];
            if (e.addr == addr || e.addr == 0) {
                sem_table_used_ += e.addr == 0 ? 1u : 0u;
                sem_words_.Add(addr);
                e.addr = addr;
                e.value = payload;
                e.flags = 1u; // GPU-released (clears any external_unmet mark)
                e.producer_mask = prod_mask;
                break;
            }
        }
    }
    if (addr >= 0x100000ull) {
        if (sem_ex_cb_ != nullptr) {
            sem_ex_cb_(addr, payload, long_report, point, prod_mask, ch_id, sem_ex_cb_user_);
        } else if (sem_cb_ != nullptr) {
            sem_cb_(addr, payload, long_report, point, sem_cb_user_);
        } else if (gpu_va_fn_ != nullptr) {
            if (long_report) {
                const uint64_t rep[2] = {static_cast<uint64_t>(payload), 0ull};
                WriteGuestBytes(addr, rep, sizeof(rep));
            } else {
                WriteGuestBytes(addr, &payload, sizeof(payload));
            }
        }
    }
    if (parked_channels_ != 0 && !resume_pending_) {
        for (uint32_t s = 0; s < channel_count_; ++s) {
            if (channels_[s].suspended &&
                (channels_[s].acq_addr == addr || channels_[s].acq_addr + 0x1000ull == addr)) {
                resume_pending_ = true;
                break;
            }
        }
    }
}

void Stage1FrontEnd::ParkWords(ChannelState& ch, const uint32_t* words, size_t count, uint64_t base_gpu_va) {
    if (count == 0) return;
    if (ch.parked_next >= ch.parked_runs.size()) {
        ch.parked.clear();
        ch.parked_runs.clear();
        ch.parked_next = 0;
        parked_channels_ |= 1u << static_cast<uint32_t>(&ch - channels_.data());
    }
    ch.parked_runs.push_back({ch.parked.size(), count, base_gpu_va, submission_});
    ch.parked.insert(ch.parked.end(), words, words + count);
}

void Stage1FrontEnd::ResumeParkedChannels(ResumeMode mode) {
    resume_pending_ = false;
    if (parked_channels_ == 0) return;
    const uint32_t home = cur_channel_;
    const bool home_running = channels_[home].running;
    // Called from inside a channel's parse loop, that channel must not be re-entered; called from outside
    // (after a submit, at frame end) the current channel is an ordinary candidate.
    if (parse_depth_ != 0) channels_[home].running = true;
    // level 0: runs channels whose acquire is met.
    // level 1: external >= waits only. A known producer can arrive in a later submit.
    // level 2 (force): breaks external/display-fence waits (acq_addr never released by any GPU channel),
    //   lowest channel id first, and caches the address as external_unmet so future frames never stall.
    // level 3: bounded drain at the frame boundary or when the producer cannot progress.
    auto run_slot = [&](uint32_t s) {
        ChannelState& ch = channels_[s];
        const SubmissionStamp saved = submission_;
        ch.suspended = false;
        ch.running = true;
        SwitchChannel(s);
        suspend_now_ = false;
        while (ch.parked_next < ch.parked_runs.size() && !ch.suspended) {
            ChannelState::Run& r = ch.parked_runs[ch.parked_next];
            submission_ = r.submission;
            const size_t done = ParseWords(ch.parked.data() + r.first, r.count, r.base_gpu_va);
            if (submission_.syncpt < kTrackedSyncpoints)
                resumed_producers_[submission_.syncpt] |= ch.producer_mask;
            if (done < r.count) { // suspended again, mid-run
                r.first += done;
                r.count -= done;
                if (r.base_gpu_va != 0) r.base_gpu_va += done * 4ull;
            } else {
                ++ch.parked_next;
            }
        }
        submission_ = saved;
        ch.running = false;
        if (ch.parked_next >= ch.parked_runs.size()) parked_channels_ &= ~(1u << s);
    };
    auto sweep = [&](uint32_t level) {
        if (level >= 2u) {
            uint32_t best_s = UINT32_MAX;
            for (uint32_t s = 0; s < channel_count_; ++s) {
                const ChannelState& ch = channels_[s];
                if (ch.running || ch.parked_next >= ch.parked_runs.size() || !ch.suspended) continue;
                if (level == 2u && IsGpuReleasedSemaphore(ch.acq_addr)) continue;
                if (best_s == UINT32_MAX || ch.id < channels_[best_s].id) best_s = s;
            }
            if (best_s == UINT32_MAX) return false;
            ChannelState& ch = channels_[best_s];
            if (level == 2u) {
                ++stats_.external_resumes;
                MarkExternalUnmetSemaphore(ch.acq_addr);
            } else {
                if (mode == ResumeMode::Seal) ++stats_.seal_resumes;
                else ++stats_.watchdog_resumes;
                if (forced_acquires_++ < 8u)
                    platform::Log("stage1: channel %d ran past an unmet semaphore acquire (0x%llx op=%u value=0x%x)",
                                  ch.id, static_cast<unsigned long long>(ch.acq_addr), ch.acq_op, ch.acq_value);
            }
            run_slot(best_s);
            return true;
        }
        bool progress = false;
        for (uint32_t todo = parked_channels_; todo; todo &= todo - 1u) {
            const uint32_t s = static_cast<uint32_t>(__builtin_ctz(todo));
            ChannelState& ch = channels_[s];
            if (ch.running || ch.parked_next >= ch.parked_runs.size()) continue;
            uint8_t acq_prod = kProdNone;
            if (prof_frame_ && ch.suspended) {
                ++prof_polls_;
                prof_fast_polls_ += ch.cpu_poll_generation == report_generation_;
            }
            if (ch.suspended && !AcquireMet(ch.acq_addr, ch.acq_op, ch.acq_value, &acq_prod,
                                           &ch.cpu_poll_generation)) {
                if (level == 0u || ch.acq_op != 4u || IsGpuReleasedSemaphore(ch.acq_addr)) continue;
                ++stats_.external_resumes;
            } else if (ch.suspended && acq_prod != kProdNone) {
                ch.producer_mask |= static_cast<uint8_t>(acq_prod | kProdCrossChannelAcq);
            }
            run_slot(s);
            progress = true;
        }
        return progress;
    };
    while (parked_channels_ != 0) {
        if (sweep(0u)) continue;
        if (mode == ResumeMode::Ready) break;
        if (sweep(1u) || sweep(2u)) continue;
        if (mode == ResumeMode::External || !sweep(3u)) break;
    }
    channels_[home].running = home_running;
    SwitchChannel(home);
    suspend_now_ = channels_[home].suspended;
}


void Stage1FrontEnd::RestoreConstBuffer(uint32_t stage, uint32_t slot, uint64_t va, uint32_t size, bool enabled) {
    if (slot >= 18u || stage == 1u || stage > 4u || !enabled || va == 0) return;
    const uint32_t st_idx = (stage == 0u) ? 0u : ((stage == 4u) ? 1u : ((stage == 3u) ? 2u : 3u));
    cbuf_bound_mask_[st_idx] |= 1u << slot;
    cbuf_dirty_mask_[st_idx] |= 1u << slot;
    IndexCbuf(st_idx, slot, va, size);
    cbuf_tracked_size_[st_idx][slot] = 0;
    bound_cbuf_va_[st_idx][slot] = va;
    bound_cbuf_size_[st_idx][slot] = size;
    ++cbuf_ver_;
}

void Stage1FrontEnd::RestoreMacroDataRam(const uint32_t* words, size_t count) {
    const size_t n = count < Mme64Interpreter::kDataRamWords ? count : Mme64Interpreter::kDataRamWords;
    if (words) std::memcpy(channels_[cur_channel_].dram, words, n * sizeof(uint32_t));
}

void Stage1FrontEnd::RestoreComputeState(const uint32_t* regs, size_t count, bool uploaded) {
    const size_t n = count < 0x800u ? count : 0x800u;
    if (regs) std::memcpy(compute_regs_, regs, n * sizeof(uint32_t));
    channels_[cur_channel_].compute_uploaded = uploaded;
}

void Stage1FrontEnd::RestoreGraphicsMacros(const uint32_t* code, size_t code_words, const uint32_t* positions, size_t slots) {
    if (!code || !positions) return;
    const size_t n = code_words < mme_code_ram_.size() ? code_words : mme_code_ram_.size();
    std::memcpy(mme_code_ram_.data(), code, n * sizeof(uint32_t));
    std::memcpy(mme_positions_, positions, (slots < 256u ? slots : 256u) * sizeof(uint32_t));
    mme_dirty_ = true;
    compute_on3d_dirty_ = true;
}

void Stage1FrontEnd::RestoreComputeMacros(const uint32_t* code, size_t code_words, const uint32_t* positions, size_t slots) {
    if (!code || !positions) return;
    const size_t n = code_words < compute_mme_code_ram_.size() ? code_words : compute_mme_code_ram_.size();
    std::memcpy(compute_mme_code_ram_.data(), code, n * sizeof(uint32_t));
    std::memcpy(compute_mme_positions_, positions, (slots < 256u ? slots : 256u) * sizeof(uint32_t));
    compute_mme_dirty_ = true;
}

void Stage1FrontEnd::RestoreMaxwell3DRegs(const uint32_t* regs, size_t count) {
    if (!regs) return;
    const size_t n = count < kNumRegs ? count : kNumRegs;
    std::memcpy(regs_, regs, n * sizeof(uint32_t));
    ClearShadowSavedFlags();
    shadow_ram_mode_ = 0xFFu;
    SetShadowRamMode(regs_[kM3dMmeShadowRamControl]);
    zpass_enabled_ = (regs_[kM3dSetZpassPixelCount] & 1u) != 0u;
    jit_ctx_.state_dirty_mask = kDirtyAll;
    ds_state_dirty_ = true;
    program_region_va_ = (static_cast<uint64_t>(regs_[kM3dProgramRegionHi]) << 32) | regs_[kM3dProgramRegionLo];
    for (uint32_t st = 0; st < 6; ++st) {
        const uint32_t base = kM3dPipelineBase + st * 0x10;
        const uint64_t native_va =
            (static_cast<uint64_t>(regs_[base + 5] & 0xFFu) << 32) | regs_[base + 6];
        if (native_va != 0) {
            RecordShaderVa(st, native_va);
        }
    }
}

void Stage1FrontEnd::RestoreMaxwell3DShadowRegs(const uint32_t* shadow_regs, size_t count) {
    if (!shadow_regs) return;
    const size_t n = count < kNumRegs ? count : kNumRegs;
    ClearShadowSavedFlags();
    for (size_t m = 0x80u; m < n; ++m) {
        if (!shadow_excluded_[m] && shadow_regs[m] != regs_[m]) {
            shadow_regs_[m] = shadow_regs[m];
            shadow_saved_[m] = 1u;
            method_needs_action_[m] |= 2u;
            ++shadow_dirty_cnt_;
        }
    }
    RebuildShadowBlkMask();
    SetShadowRamMode(regs_[kM3dMmeShadowRamControl]);
}

void Stage1FrontEnd::ReserveFrame() {
    passes_.reserve(ParallelRecorder::kMaxPassesPerFrame);
    draws_.reserve(kDrawCapacity);
    draw_resources_.reserve(kDrawCapacity);
    draw_arenas_.Reserve();
    computes_.reserve(2048);
    gpu_copies_.reserve(1024);
    occ_spans_.reserve(1024);
    occ_queries_.reserve(1024);
    inline_copy_data_.reserve(512u * 1024u);
}

void Stage1FrontEnd::ExchangeFrame(FrameArena& frame) {
    passes_.swap(frame.passes);
    draws_.swap(frame.draws);
    draw_resources_.swap(frame.resources);
    draw_arenas_.Swap(frame.arenas);
    cur_draw_state_ = nullptr;
    ds_state_dirty_ = true;
    last_cbuf_block_ = nullptr;
    if (++def_page_epoch_ == 0u) {
        std::memset(deferred_pages_, 0, sizeof(deferred_pages_));
        def_page_epoch_ = 1u;
    }
    prep_cache_va_ = 0;
    std::fill_n(inline_scanned_, 128, InlineScan{});
    computes_.swap(frame.computes);
    gpu_copies_.swap(frame.copies);
    inline_copy_data_.swap(frame.inline_data);
    occ_spans_.swap(frame.spans);
    occ_queries_.swap(frame.queries);
    frame.invalidations.clear();
    frame.cpu_tex_uploads.clear();
    frame.native_order_writes.clear();
    // A DMA-only empty present has no resolve. Carry those invalidations
    // forward until a frame actually consumes the texture cache.
    if (!frame.passes.empty() || !frame.computes.empty() || !frame.copies.empty()) {
        dma_tex_invalidations_.swap(frame.invalidations);
        dma_cpu_tex_uploads_.swap(frame.cpu_tex_uploads);
        sw_native_order_writes_.swap(frame.native_order_writes);
    }
    if (draws_.capacity() < kDrawCapacity || draw_resources_.capacity() < kDrawCapacity ||
        passes_.capacity() < ParallelRecorder::kMaxPassesPerFrame ||
        draw_arenas_.cbuf_chunks.empty()) ReserveFrame();
}

void Stage1FrontEnd::BeginFrame(uint32_t frame_slot) {
    ++stage1_frame_seq_;
    submission_ = {};
    std::memset(resumed_producers_, 0, sizeof(resumed_producers_));
#ifndef MARIACHII_PUBLIC_BUILD
    {
        bool hot_ok = false;
        bool hot_handled = false;
        MARIACHII_HOT_CALL_GUARDED(hot::HotSlot::Stage1Prep, hot::HotStage1Ops,
                                   hot::HotReaderId::Stage1GpuThread, on_frame_begin,
                                   hot_ok, hot_handled, frame_slot, stage1_frame_seq_);
        (void)hot_ok;
        (void)hot_handled;
    }
#endif
    for (uint32_t s = 0; s < channel_count_; ++s) {
        channels_[s].producer_mask = kProdNone;
    }
    // Clear prior-frame producer bits in sem_table_ so a boot/load frame's kProdDmaReadback
    // can never leak into later gameplay frames through cross-frame AcquireMet matches.
    if (sem_table_used_ > 0u) {
        for (SemEntry& e : sem_table_) {
            if (e.addr != 0ull) e.producer_mask = kProdNone;
        }
    }
    passes_.clear();
    draws_.clear();
    draw_resources_.clear();
    draw_arenas_.Reset();
    cur_draw_state_ = nullptr;
    ds_state_dirty_ = true;
    last_state_was_mesh_ = false;
    last_cbuf_block_ = nullptr;
    last_cbuf_pass_idx_ = UINT32_MAX;
    last_cbuf_tex_slot_ = 0xFFu;
    last_cbuf_f2i_ = 0xFFu;
    last_cbuf_has_root_ = false;
    last_cbuf_root_va_ = 0ull;
    hle_dp_skip_cached_ = (!dbg_state_ || dbg_state_->flag_hle_dp_skip.load(std::memory_order_relaxed) != 0u);
    last_hle_cb_va_ = 0ull;
    last_hle_cb_bank_ = 0u;
    std::fill_n(inline_scanned_, 128, InlineScan{});
    computes_.clear();
    compute_barrier_pending_ = true;
    compute_barrier_reason_ = 0u;
    std::memset(prof_csbar_cnt_, 0, sizeof(prof_csbar_cnt_));
    gpu_copies_.clear();
    inline_copy_data_.clear();
    occ_spans_.clear();
    occ_queries_.clear();
    occ_words_.Clear();
    if (++occ_frame_epoch_ == 0u) { for (auto& e : occ_frame_table_) e.epoch = 0u; occ_frame_epoch_ = 1u; }
    zpass_cleared_this_frame_ = false;
    zpass_seg_start_ = UINT32_MAX;
    zpass_acc_first_span_ = 0u;
    stats_ = {};
    frame_parse_ns_ = 0;
    prof_frame_ = prof_next_frame_;
    prof_next_frame_ = false;
    if (prof_frame_) {
        prof_pb_calls_ = 0;
        prof_polls_ = prof_fast_polls_ = 0;
        prof_macro_ns_ = 0;
        prof_linear_calls_ = 0;
        std::memset(prof_macro_slot_ns_, 0, sizeof(prof_macro_slot_ns_));
        std::memset(prof_macro_slot_cnt_, 0, sizeof(prof_macro_slot_cnt_));
        prof_emit_draw_ns_ = 0;
        prof_emit_cbuf_ns_ = 0;
        prof_snap_ns_ = 0;
        prof_snap_cnt_ = 0;
        prof_snap_bytes_ = 0;
        prof_mesh_draws_ = 0;
        prof_hint_hits_ = 0;
        prof_hint_misses_ = 0;
        prof_cb_inline_ns_ = 0;
        prof_cb_noop_ = 0;
        prof_qmd_ns_ = 0;
        prof_qmd_cnt_ = 0;
        prof_wm_ns_ = 0;
        prof_wm_calls_ = 0;
        prof_cbuf_cache_bumps_ = 0;
        prof_cbuf_match_ns_ = 0;
        prof_shadow_macro_calls_ = 0;
    }
    inline_ubo_count_ = 0;
    rcu_dirty_ = false;
    std::memset(cbuf_host_va_, 0, sizeof(cbuf_host_va_));
    std::memset(cbuf_host_sz_, 0, sizeof(cbuf_host_sz_));
    cbuf_dirty_mask_[0] = cbuf_bound_mask_[0];
    cbuf_dirty_mask_[1] = cbuf_bound_mask_[1];
    cbuf_dirty_mask_[2] = cbuf_bound_mask_[2];
    cbuf_dirty_mask_[3] = cbuf_bound_mask_[3];
    std::memset(cbuf_tracked_size_, 0, sizeof(cbuf_tracked_size_));
    std::fill_n(inline_cb_ptr_cache_, kInlineCbPtrCacheSlots, InlineCbPtrSlot{});
    inline_cb_ptr_next_ = 0;
    last_snap_gva_ = 0;
    last_snap_ptr_ = nullptr;
    last_snap_contig_ = 0;
    std::memset(cbuf_candidates_, 0, sizeof(cbuf_candidates_));
    std::memcpy(inline_cbuf_bits_prev_, inline_cbuf_bits_, sizeof(inline_cbuf_bits_));
    std::memset(inline_cbuf_bits_, 0, sizeof(inline_cbuf_bits_));
    for (uint32_t st = 0; st < 4u; ++st) {
        uint32_t im = 0u;
        uint32_t bm = cbuf_bound_mask_[st];
        while (bm != 0) {
            const uint32_t sl = static_cast<uint32_t>(__builtin_ctz(bm));
            bm &= bm - 1u;
            const uint64_t va = bound_cbuf_va_[st][sl];
            IndexCbuf(st, sl, va, bound_cbuf_size_[st][sl]);
            if (IsInlineCbuf(va)) im |= (1u << sl);
        }
        cbuf_is_inline_mask_[st] = im;
    }
    if (++def_page_epoch_ == 0u) {
        std::memset(deferred_pages_, 0, sizeof(deferred_pages_));
        def_page_epoch_ = 1u;
    }
    def_cb_pending_ = 0;
    if (++cb_inline_epoch_ == 0u) cb_inline_epoch_ = 1u;
    last_inline_cb_va_ = 0;
    last_inline_cb_epoch_ = 0;
    prep_cache_va_ = 0;
    prep_cache_end_ = 0;
    std::memset(prep_cache_mask_, 0, sizeof(prep_cache_mask_));
    prep_cache_other_overlap_ = false;
    jit_ctx_.state_dirty_mask = kDirtyAll;
    ++cbuf_ver_;
    last_cbuf_ver_ = 0;
    last_cbuf_stages_ = 0;
    BumpCbufFrameEpoch();
    if (++cbuf_submit_epoch_ == 0u) cbuf_submit_epoch_ = 1u;
    ClearCbPageCache();
    last_dirty_cb_page_va_ = UINT64_MAX;
    last_dirty_cb_epoch_ = 0;
    root_tables_host_va_ = 0;
    if (root_tables_loaded_) {
        root_tables_dirty_ = true;
    }
    cur_ubo_slot_ = frame_slot & 1u;
    if (ubo_ring_) {
        const size_t half_sz = ubo_ring_->Capacity() / 2u;
        const size_t half_start = static_cast<size_t>(cur_ubo_slot_) * half_sz;
        ubo_ring_->ResetSlotRange(cur_ubo_slot_, half_start, half_start + half_sz);
        // Seed a valid default UBO at the start of the frame's half for draws before the first inline upload
        DefaultDrawUbo def{{0.0f, 0.0f, 0.05f, 0.05f}, {0.2f, 0.7f, 0.9f, 1.0f}, {}};
        ubo_ring_->PushCopySlot(cur_ubo_slot_, &def, sizeof(def), 256, &last_ubo_gpu_va_);
        last_ubo_size_ = sizeof(def);
    }
    buffer_cache_.BeginUpdate();
    texture_cache_.BeginUpdate();
}

uint64_t Stage1FrontEnd::ActiveRt0Va(uint32_t* out_w, uint32_t* out_h) const {
    const uint32_t rtc = regs_[kM3dRtControl];
    const uint32_t cnt = rtc & 0xFu;
    uint32_t idx = 0u;
    if (rtc != 0u) {
        if (cnt == 0u) return 0ull; // depth-only pass!
        idx = (rtc >> 4) & 7u;
    }
    const uint32_t base = kM3dRt0AddrHi + idx * 0x10u;
    if (regs_[base + 4] == 0u && rtc != 0u) return 0ull; // disabled RT format
    const bool is_lin = ((regs_[base + 5] >> 12) & 1u) != 0u;
    const uint32_t bpp = tegra::RtFormatBpp(static_cast<uint8_t>(regs_[base + 4] & 0xFFu));
    const uint32_t raw_w = regs_[base + 2];
    if (out_w) *out_w = (is_lin && bpp > 0u) ? (raw_w / bpp) : raw_w;
    if (out_h) *out_h = regs_[base + 3];
    return (static_cast<uint64_t>(regs_[base] & 0xFFu) << 32) | regs_[base + 1];
}

uint32_t Stage1FrontEnd::ActiveRts(uint64_t out_vas[8], uint32_t* out_w, uint32_t* out_h) const {
    for (uint32_t i = 0; i < 8u; ++i) out_vas[i] = 0ull;
    const uint32_t rtc = regs_[kM3dRtControl];
    uint32_t cnt = (rtc != 0u) ? (rtc & 0xFu) : 1u;
    if (cnt > 8u) cnt = 8u;
    if (rtc != 0u && cnt == 0u) {
        return 1u; // depth-only pass (rt_vas[0] = 0)
    }
    bool got_dim = false;
    for (uint32_t i = 0; i < cnt; ++i) {
        const uint32_t idx = (rtc != 0u) ? ((rtc >> (4u + i * 3u)) & 7u) : 0u;
        const uint32_t base = kM3dRt0AddrHi + idx * 0x10u;
        if (regs_[base + 4u] == 0u && rtc != 0u) {
            out_vas[i] = 0ull;
            continue;
        }
        out_vas[i] = (static_cast<uint64_t>(regs_[base] & 0xFFu) << 32) | regs_[base + 1u];
        const bool is_lin = ((regs_[base + 5u] >> 12) & 1u) != 0u;
        const uint32_t bpp = tegra::RtFormatBpp(static_cast<uint8_t>(regs_[base + 4u] & 0xFFu));
        const uint32_t eff_w = (is_lin && bpp > 0u) ? (regs_[base + 2u] / bpp) : regs_[base + 2u];
        if (!got_dim && eff_w >= 1u && regs_[base + 3u] >= 1u) {
            if (out_w) *out_w = eff_w;
            if (out_h) *out_h = regs_[base + 3u];
            got_dim = true;
        }
    }
    return cnt > 0u ? cnt : 1u;
}

void Stage1FrontEnd::UpdateActiveRt() {
    channel_rt_stale_ = false;
    uint64_t vas[8]{};
    uint32_t rtw = 0, rth = 0;
    const uint32_t rtc0 = regs_[kM3dRtControl];
    const uint32_t idx0 = (rtc0 != 0u) ? ((rtc0 >> 4) & 7u) : 0u;
    const uint32_t rbase0 = kM3dRt0AddrHi + idx0 * 0x10u;
    const uint32_t rarr0 = regs_[rbase0 + 6u];
    const uint16_t rdepth0 = static_cast<uint16_t>((rarr0 & 0xFFFFu) > 0u ? (rarr0 & 0xFFFFu) : 1u);
    const bool rvol0 = (((rarr0 >> 16) & 1u) != 0u) || (((regs_[rbase0 + 5u] >> 16) & 1u) != 0u);
    const uint16_t rbl0 = static_cast<uint16_t>(regs_[rbase0 + 8u] & 0xFFFFu);
    uint8_t srgb_mask = 0u;
    uint8_t linear_mask = 0u;
    uint16_t linear_pitch = 0u;
    uint8_t fmts[8]{};
    const uint8_t rf0 = static_cast<uint8_t>(regs_[rbase0 + 4u] & 0xFFu);
    uint32_t cnt = 1u;
    if ((rtc0 & 15u) <= 1u) {
        fmts[0] = rf0;
        srgb_mask = tegra::IsSrgbRtFormat(rf0) ? 1u : 0u;
        vas[0] = ActiveRt0Va(&rtw, &rth);
        if (vas[0] != 0ull && ((regs_[rbase0 + 5u] >> 12) & 1u) != 0u) {
            linear_mask = 1u;
            linear_pitch = static_cast<uint16_t>(regs_[rbase0 + 2u] <= 65535u ? regs_[rbase0 + 2u] : 0u);
        }
    } else {
        cnt = ActiveRts(vas, &rtw, &rth);
        for (uint32_t i = 0; i < cnt && i < 8u; ++i) {
            const uint32_t ridx = (rtc0 != 0u) ? ((rtc0 >> (4u + i * 3u)) & 7u) : 0u;
            const uint32_t rbase = kM3dRt0AddrHi + ridx * 0x10u;
            const uint8_t rf = static_cast<uint8_t>(regs_[rbase + 4u] & 0xFFu);
            fmts[i] = rf;
            if (tegra::IsSrgbRtFormat(rf)) srgb_mask |= static_cast<uint8_t>(1u << i);
            if (vas[i] != 0ull && ((regs_[rbase + 5u] >> 12) & 1u) != 0u) {
                linear_mask |= static_cast<uint8_t>(1u << i);
                if (linear_pitch == 0u) {
                    linear_pitch = static_cast<uint16_t>(regs_[rbase + 2u] <= 65535u ? regs_[rbase + 2u] : 0u);
                }
            }
        }
    }
    const uint64_t rt_va = vas[0];
    uint64_t h = cnt ^ (static_cast<uint64_t>(rdepth0) << 16) ^ (static_cast<uint64_t>(rbl0) << 32) ^
                 (rvol0 ? (1ull << 48) : 0ull) ^ (static_cast<uint64_t>(srgb_mask) << 52) ^
                 (static_cast<uint64_t>(linear_mask) << 40);
    for (uint32_t i = 0; i < cnt; ++i) {
        h = (h * 1315423911ull) ^ vas[i] ^ (static_cast<uint64_t>(fmts[i]) << 56);
    }
    const uint64_t eff_zeta = ((regs_[tegra::kM3dZetaEnable] & 1u) != 0) ? current_zeta_va_ : 0ull;
    const uint8_t eff_zeta_fmt = (eff_zeta != 0ull) ? static_cast<uint8_t>(regs_[kM3dZetaFormat] & 0xFFu) : 0u;
    const bool zeta_changed = (!passes_.empty() &&
                               (passes_.back().zeta_va != eff_zeta ||
                                (eff_zeta != 0ull && passes_.back().zeta_fmt != eff_zeta_fmt)));
    if (rt_va != current_rt_va_ || h != current_rt_set_hash_ || zeta_changed ||
        (!passes_.empty() && passes_.back().rt_layer_stride != regs_[rbase0 + 7u] * 4u)) {
        current_rt_va_ = rt_va;
        current_rt_set_hash_ = h;
        ++stats_.rt_switches;
        if (passes_.empty() || passes_.back().draw_count > 0 ||
            passes_.back().clear_on_load || passes_.back().clear_depth_on_load ||
            passes_.back().clear_stencil_on_load || passes_.back().rt_clear_mask != 0 ||
            passes_.back().clear_rect_count > 0u) {
            StartNewPass(false, false);
        } else {
            passes_.back().rt_va = rt_va;
            passes_.back().rt_count = cnt;
            std::memcpy(passes_.back().rt_vas, vas, sizeof(vas));
            std::memcpy(passes_.back().rt_fmts, fmts, sizeof(fmts));
            passes_.back().rt_depth = rdepth0;
            passes_.back().rt_is_volume = rvol0;
            passes_.back().rt_linear_mask = linear_mask;
            passes_.back().rt_linear_pitch = linear_pitch;
            passes_.back().rt_base_layer = rbl0;
            passes_.back().rt_layer_stride = regs_[rbase0 + 7u] * 4u;
            passes_.back().rt_srgb_mask = srgb_mask;
            passes_.back().rt0_fmt = rf0;
            passes_.back().zeta_va = eff_zeta;
            passes_.back().zeta_fmt = eff_zeta_fmt;
            const uint32_t zw = regs_[kM3dZetaWidth];
            const uint32_t zh = regs_[kM3dZetaHeight];
            const uint32_t zd_raw = regs_[kM3dZetaDepth];
            const uint32_t zlayers = ((zd_raw >> 16) & 1u) ? 1u : ((zd_raw & 0xFFFFu) > 0u ? (zd_raw & 0xFFFFu) : 1u);
            passes_.back().zeta_width = static_cast<uint16_t>(zw <= ParallelRecorder::kMaxRtDimW ? zw : ParallelRecorder::kMaxRtDimW);
            passes_.back().zeta_height = static_cast<uint16_t>(zh <= ParallelRecorder::kMaxRtDimH ? zh : ParallelRecorder::kMaxRtDimH);
            passes_.back().zeta_layers = static_cast<uint16_t>(zlayers <= 8u ? zlayers : 8u);
            passes_.back().zeta_layer = static_cast<uint16_t>(regs_[kM3dZetaLayerOffset] & 0xFFFFu);
            if (rtw >= 1u && rth >= 1u) {
                passes_.back().width = (rtw <= ParallelRecorder::kMaxRtDimW) ? rtw : ParallelRecorder::kMaxRtDimW;
                passes_.back().height = (rth <= ParallelRecorder::kMaxRtDimH) ? rth : ParallelRecorder::kMaxRtDimH;
            } else if (rt_va == 0 && eff_zeta != 0 && zw >= 16u && zh >= 16u) {
                passes_.back().width = passes_.back().zeta_width;
                passes_.back().height = passes_.back().zeta_height;
            }
        }
    } else if (!passes_.empty() && passes_.back().draw_count == 0) {
        std::memcpy(passes_.back().rt_fmts, fmts, sizeof(fmts));
        passes_.back().rt_depth = rdepth0;
        passes_.back().rt_is_volume = rvol0;
        passes_.back().rt_linear_mask = linear_mask;
        passes_.back().rt_linear_pitch = linear_pitch;
        passes_.back().rt_base_layer = rbl0;
        passes_.back().rt_layer_stride = regs_[rbase0 + 7u] * 4u;
        passes_.back().rt_srgb_mask = srgb_mask;
        passes_.back().rt0_fmt = rf0;
        if (rtw >= 1u && rth >= 1u) {
            const uint32_t nw = (rtw <= ParallelRecorder::kMaxRtDimW) ? rtw : ParallelRecorder::kMaxRtDimW;
            const uint32_t nh = (rth <= ParallelRecorder::kMaxRtDimH) ? rth : ParallelRecorder::kMaxRtDimH;
            passes_.back().width = nw;
            passes_.back().height = nh;
        }
    }
}

void Stage1FrontEnd::StartNewPass(bool clear_color, bool clear_depth) {
    if (passes_.size() >= ParallelRecorder::kMaxPassesPerFrame) {
        return;
    }
    PassBatch pb{};
    pb.pass_index = static_cast<uint32_t>(passes_.size());
    pb.first_draw = static_cast<uint32_t>(draws_.size());
    pb.draw_count = 0;
    uint32_t rtw = 0, rth = 0;
    uint64_t vas[8]{};
    pb.rt_count = ActiveRts(vas, &rtw, &rth);
    std::memcpy(pb.rt_vas, vas, sizeof(vas));
    const uint64_t active_rt = vas[0];
    if (rtw >= 1u && rth >= 1u) {
        pb.width = (rtw <= ParallelRecorder::kMaxRtDimW) ? rtw : ParallelRecorder::kMaxRtDimW;
        pb.height = (rth <= ParallelRecorder::kMaxRtDimH) ? rth : ParallelRecorder::kMaxRtDimH;
    } else {
        float sx = 0.0f, sy = 0.0f;
        std::memcpy(&sx, &regs_[kM3dViewportScaleX], 4);
        std::memcpy(&sy, &regs_[kM3dViewportScaleY], 4);
        if (sx < 0.0f) sx = -sx;
        if (sy < 0.0f) sy = -sy;
        const uint32_t vw = static_cast<uint32_t>(sx * 2.0f + 0.5f);
        const uint32_t vh = static_cast<uint32_t>(sy * 2.0f + 0.5f);
        pb.width = (vw >= 16u && vw <= ParallelRecorder::kMaxRtDimW) ? vw : ParallelRecorder::kRtWidth;
        pb.height = (vh >= 16u && vh <= ParallelRecorder::kMaxRtDimH) ? vh : ParallelRecorder::kRtHeight;
    }
    pb.rt_va = (active_rt != 0) ? active_rt : current_rt_va_;
    if (pb.rt_vas[0] == 0 && pb.rt_va != 0) pb.rt_vas[0] = pb.rt_va;
    {
        const uint32_t rtc0 = regs_[kM3dRtControl];
        const uint32_t idx0 = (rtc0 != 0u) ? ((rtc0 >> 4) & 7u) : 0u;
        const uint32_t rbase0 = kM3dRt0AddrHi + idx0 * 0x10u;
        const uint32_t rarr0 = regs_[rbase0 + 6u];
        pb.rt_depth = static_cast<uint16_t>((rarr0 & 0xFFFFu) > 0u ? (rarr0 & 0xFFFFu) : 1u);
        pb.rt_is_volume = (((rarr0 >> 16) & 1u) != 0u) || (((regs_[rbase0 + 5u] >> 16) & 1u) != 0u);
        pb.rt_base_layer = static_cast<uint16_t>(regs_[rbase0 + 8u] & 0xFFFFu);
        pb.rt_layer_stride = regs_[rbase0 + 7u] * 4u;
        pb.rt0_fmt = static_cast<uint8_t>(regs_[rbase0 + 4u] & 0xFFu);
        uint8_t srgb_mask = 0u;
        uint8_t linear_mask = 0u;
        uint16_t linear_pitch = 0u;
        for (uint32_t i = 0; i < pb.rt_count && i < 8u; ++i) {
            const uint32_t ridx = (rtc0 != 0u) ? ((rtc0 >> (4u + i * 3u)) & 7u) : 0u;
            const uint32_t rbase = kM3dRt0AddrHi + ridx * 0x10u;
            const uint8_t rf = static_cast<uint8_t>(regs_[rbase + 4u] & 0xFFu);
            pb.rt_fmts[i] = rf;
            if (tegra::IsSrgbRtFormat(rf)) srgb_mask |= static_cast<uint8_t>(1u << i);
            if (pb.rt_vas[i] != 0ull && ((regs_[rbase + 5u] >> 12) & 1u) != 0u) {
                linear_mask |= static_cast<uint8_t>(1u << i);
                if (linear_pitch == 0u) {
                    linear_pitch = static_cast<uint16_t>(regs_[rbase + 2u] <= 65535u ? regs_[rbase + 2u] : 0u);
                }
            }
        }
        pb.rt_srgb_mask = srgb_mask;
        pb.rt_linear_mask = linear_mask;
        pb.rt_linear_pitch = linear_pitch;
    }
    const bool zeta_en_start = (regs_[tegra::kM3dZetaEnable] & 1u) != 0;
    pb.zeta_va = zeta_en_start ? current_zeta_va_ : 0ull;
    pb.zeta_fmt = (pb.zeta_va != 0ull) ? static_cast<uint8_t>(regs_[kM3dZetaFormat] & 0xFFu) : 0u;
    const uint32_t zw = regs_[kM3dZetaWidth];
    const uint32_t zh = regs_[kM3dZetaHeight];
    const uint32_t zd_raw = regs_[kM3dZetaDepth];
    const uint32_t zlayers = ((zd_raw >> 16) & 1u) ? 1u : ((zd_raw & 0xFFFFu) > 0u ? (zd_raw & 0xFFFFu) : 1u);
    pb.zeta_width = static_cast<uint16_t>(zw <= ParallelRecorder::kMaxRtDimW ? zw : ParallelRecorder::kMaxRtDimW);
    pb.zeta_height = static_cast<uint16_t>(zh <= ParallelRecorder::kMaxRtDimH ? zh : ParallelRecorder::kMaxRtDimH);
    pb.zeta_layers = static_cast<uint16_t>(zlayers <= 8u ? zlayers : 8u);
    pb.zeta_layer = static_cast<uint16_t>(regs_[kM3dZetaLayerOffset] & 0xFFFFu);
    if (pb.rt_va == 0 && pb.zeta_va != 0 && zw >= 16u && zh >= 16u) {
        pb.width = pb.zeta_width;
        pb.height = pb.zeta_height;
    }
    pb.clear_on_load = clear_color;
    pb.rt_clear_mask = clear_color ? 1u : 0u;
    pb.clear_depth_on_load = clear_depth;
    if (clear_color) {
        std::memcpy(pb.clear_color, &regs_[kM3dClearColor0], sizeof(pb.clear_color));
        std::memcpy(pb.rt_clear_colors[0], &regs_[kM3dClearColor0], sizeof(pb.clear_color));
    }
    if (clear_depth) {
        std::memcpy(&pb.clear_depth, &regs_[kM3dClearDepth], sizeof(pb.clear_depth));
    }
    passes_.push_back(pb);
}

void Stage1FrontEnd::FlushInlineUbo() {
    if (inline_ubo_count_ == 0 || !ubo_ring_) {
        return;
    }
    DefaultDrawUbo ubo{};
    if (inline_ubo_count_ >= 8) {
        // Guest supplied real DrawUbo words (offset_scale[4] + color[4] + optional pad)
        const size_t copy_bytes = inline_ubo_count_ * 4 <= sizeof(ubo) ? inline_ubo_count_ * 4 : sizeof(ubo);
        std::memcpy(&ubo, inline_ubo_words_, copy_bytes);
    } else {
        const uint32_t idx = static_cast<uint32_t>(draws_.size());
        const float f = static_cast<float>(idx & 63u) / 64.0f;
        ubo.offset_scale[0] = (f * 1.8f) - 0.9f;
        ubo.offset_scale[1] = (static_cast<float>(passes_.size() & 15u) / 16.0f) * 1.6f - 0.8f;
        ubo.offset_scale[2] = 0.03f;
        ubo.offset_scale[3] = 0.03f;
        ubo.color[0] = f;
        ubo.color[1] = 1.0f - f;
        ubo.color[2] = 0.6f;
        ubo.color[3] = 1.0f;
    }

    uint64_t va = 0;
    if (ubo_ring_->PushCopySlot(cur_ubo_slot_, &ubo, sizeof(ubo), 256, &va)) {
        last_ubo_gpu_va_ = va;
        last_ubo_size_ = sizeof(ubo);
        const uint64_t cb_va = (static_cast<uint64_t>(regs_[kM3dCbAddrHi]) << 32) | regs_[kM3dCbAddrLo];
        if (cb_va != 0) {
            buffer_cache_.InsertStaging({cb_va, va, sizeof(ubo), stats_.submits});
            rcu_dirty_ = true;
        }
    }
    inline_ubo_count_ = 0;
}

void Stage1FrontEnd::EmitDrawPacket(uint32_t vertex_count, uint32_t instance_count, bool indexed, uint64_t indirect_gva) {
    const uint64_t tp_ed0 = prof_frame_ ? platform::NowNs() : 0ull;
    struct EdProfGuard {
        Stage1FrontEnd* s; uint64_t t0;
        ~EdProfGuard() { if (t0 != 0ull) s->prof_emit_draw_ns_ += platform::NowNs() - t0; }
    } ed_prof{this, tp_ed0};
    if (indirect_gva == 0 && pending_indirect_gva_ != 0) {
        indirect_gva = pending_indirect_gva_;
    }
    const uint32_t re_ovr = regs_[0x651u];
    const uint32_t re_mode = regs_[0x556u];
    if (re_ovr == 2u || (re_ovr == 0u && re_mode == 0u)) {
        return;
    }
    if (draws_.size() >= kDrawCapacity) {
        return;
    }
    channels_[cur_channel_].producer_mask |= kProdGpuSsboWrite;
    if (++cb_inline_epoch_ == 0u) cb_inline_epoch_ = 1u;
    if (__builtin_expect(channel_rt_stale_, 0)) {
        jit_ctx_.state_dirty_mask &= ~kDirtyRt;
        UpdateActiveRt();
    } else {
        FlushActiveRt();
    }
    if (passes_.empty()) {
        StartNewPass(true, true);
    }

    PassBatch& cur = passes_.back();
    if (cur.draw_count == 0) {
        uint32_t rtw = 0, rth = 0;
        uint64_t vas[8]{};
        cur.rt_count = ActiveRts(vas, &rtw, &rth);
        std::memcpy(cur.rt_vas, vas, sizeof(vas));
        cur.rt_va = vas[0];
        {
            const uint32_t rtc0 = regs_[kM3dRtControl];
            const uint32_t idx0 = (rtc0 != 0u) ? ((rtc0 >> 4) & 7u) : 0u;
            const uint32_t rbase0 = kM3dRt0AddrHi + idx0 * 0x10u;
            const uint32_t rarr0 = regs_[rbase0 + 6u];
            cur.rt_depth = static_cast<uint16_t>((rarr0 & 0xFFFFu) > 0u ? (rarr0 & 0xFFFFu) : 1u);
            cur.rt_is_volume = (((rarr0 >> 16) & 1u) != 0u) || (((regs_[rbase0 + 5u] >> 16) & 1u) != 0u);
            cur.rt_base_layer = static_cast<uint16_t>(regs_[rbase0 + 8u] & 0xFFFFu);
            cur.rt_layer_stride = regs_[rbase0 + 7u] * 4u;
            cur.rt0_fmt = static_cast<uint8_t>(regs_[rbase0 + 4u] & 0xFFu);
            uint8_t srgb_mask = 0u;
            for (uint32_t i = 0; i < cur.rt_count && i < 8u; ++i) {
                const uint32_t ridx = (rtc0 != 0u) ? ((rtc0 >> (4u + i * 3u)) & 7u) : 0u;
                const uint8_t rf = static_cast<uint8_t>(regs_[kM3dRt0AddrHi + ridx * 0x10u + 4u] & 0xFFu);
                cur.rt_fmts[i] = rf;
                if (tegra::IsSrgbRtFormat(rf)) srgb_mask |= static_cast<uint8_t>(1u << i);
            }
            cur.rt_srgb_mask = srgb_mask;
        }
        if (rtw >= 1u && rth >= 1u) {
            cur.width = (rtw <= ParallelRecorder::kMaxRtDimW) ? rtw : ParallelRecorder::kMaxRtDimW;
            cur.height = (rth <= ParallelRecorder::kMaxRtDimH) ? rth : ParallelRecorder::kMaxRtDimH;
        } else {
            float sx = 0.0f, sy = 0.0f;
            std::memcpy(&sx, &regs_[kM3dViewportScaleX], 4);
            std::memcpy(&sy, &regs_[kM3dViewportScaleY], 4);
            if (sx < 0.0f) sx = -sx;
            if (sy < 0.0f) sy = -sy;
            const uint32_t vw = static_cast<uint32_t>(sx * 2.0f + 0.5f);
            const uint32_t vh = static_cast<uint32_t>(sy * 2.0f + 0.5f);
            if (vw >= 16u && vw <= ParallelRecorder::kMaxRtDimW) cur.width = vw;
            if (vh >= 16u && vh <= ParallelRecorder::kMaxRtDimH) cur.height = vh;
        }
        if (current_zeta_va_ != 0 && ((regs_[tegra::kM3dZetaEnable] & 1u) != 0)) {
            cur.zeta_va = current_zeta_va_;
            cur.zeta_fmt = static_cast<uint8_t>(regs_[kM3dZetaFormat] & 0xFFu);
            const uint32_t zw = regs_[kM3dZetaWidth];
            const uint32_t zh = regs_[kM3dZetaHeight];
            const uint32_t zd_raw = regs_[kM3dZetaDepth];
            const uint32_t zlayers = ((zd_raw >> 16) & 1u) ? 1u : ((zd_raw & 0xFFFFu) > 0u ? (zd_raw & 0xFFFFu) : 1u);
            cur.zeta_width = static_cast<uint16_t>(zw <= ParallelRecorder::kMaxRtDimW ? zw : ParallelRecorder::kMaxRtDimW);
            cur.zeta_height = static_cast<uint16_t>(zh <= ParallelRecorder::kMaxRtDimH ? zh : ParallelRecorder::kMaxRtDimH);
            cur.zeta_layers = static_cast<uint16_t>(zlayers <= 8u ? zlayers : 8u);
            cur.zeta_layer = static_cast<uint16_t>(regs_[kM3dZetaLayerOffset] & 0xFFFFu);
            if (cur.rt_va == 0 && zw >= 16u && zh >= 16u) {
                cur.width = cur.zeta_width;
                cur.height = cur.zeta_height;
            }
        } else {
            cur.zeta_va = 0ull;
            cur.zeta_fmt = 0u;
        }
        jit_ctx_.state_dirty_mask |= (kDirtyVp | kDirtySc | kDirtyBlend);
    }
    const bool maxwell_3d = IsMaxwell3D();
    auto stage_va = [&](uint32_t st) -> uint64_t {
        const uint32_t base = kM3dPipelineBase + st * 0x10u;
        if (maxwell_3d) {
            return (program_region_va_ >= 0x100000ull)
                       ? (program_region_va_ + static_cast<uint64_t>(regs_[base + 1u]))
                       : 0ull;
        }
        return (static_cast<uint64_t>(regs_[base + 5u] & 0xFFu) << 32) | regs_[base + 6u];
    };
    const uint64_t vs_va = stage_va(1u);
    const bool fs_enabled = (regs_[kM3dPipelineBase + 5 * 0x10] & 1u) != 0u;
    const uint64_t fs_va = fs_enabled ? stage_va(5u) : 0ull;
    if (vs_va >= 0x100000ull && (maxwell_3d || (vs_va & 0xFFFFFFFFull) != 0)) {
        if (discovered_shaders_.size() < 256u) RecordShaderVa(1u, vs_va);
        inline_ubo_count_ = 0; // Real shaders use bound cbufs, not synthetic DefaultDrawUbo
    } else {
        FlushInlineUbo();
    }
    if (discovered_shaders_.size() < 256u && fs_va >= 0x100000ull && (maxwell_3d || (fs_va & 0xFFFFFFFFull) != 0)) {
        RecordShaderVa(5u, fs_va);
    }

    const uint32_t cur_draw_idx = static_cast<uint32_t>(draw_resources_.size());
    draw_resources_.emplace_back();
    DrawResources& res = draw_resources_.back();
    res.cbufs = nullptr;
    res.state = nullptr;
    res.mesh = nullptr;
    res.xfb = nullptr;
    res.tic_pool_va = tic_pool_va_;
    res.tsc_pool_va = tsc_pool_va_;
    res.ib_gpu_va = 0;
    res.host_ib_off = UINT64_MAX;
    res.gs_gpu_va = 0;
    res.indirect_gpu_va = indirect_gva;
    res.host_indirect_off = UINT64_MAX;
    res.ib_format = 1u;
    res.ib_first = 0u;
    res.base_vertex = 0;
    res.vb_vertex_bias = 0;
    res.ib_limit_bytes = 0;
    res.hle_cb_bank = pending_hle_cb_bank_;
    res.hle_bv_off = pending_hle_bv_off_;
    res.hle_bi_off = pending_hle_bi_off_;
    res.vb_valid_mask = 0u;
    res.vb_in_ssbo_mask = 0u;
    res.tex_cb_slot = static_cast<uint8_t>(regs_[tegra::kM3dBindlessTexCbSlot] & 0x1Fu);
    res.f2i_nan_indefinite = (regs_[tegra::kM3dShaderControl] >> 2u) & 1u;
    res.indexed = indexed;
    res.is_mesh_draw = false;
    res.mesh_has_task = false;
    res.indirect_in_ssbo = false;
    res.ib_in_ssbo = false;
    res.has_vb_limits = false;
    std::memset(res.vb_limit_bytes, 0, sizeof(res.vb_limit_bytes));
    res.is_maxwell_sass = maxwell_3d;
    res.pad_quad_ = 0u;
    res.quad_tri_count = 0u;
    uint64_t draw_mesh_va = 0ull;
    uint64_t draw_task_va = 0ull;
    if (__builtin_expect(!maxwell_3d && (regs_[kM3dMeshControl] & 1u) != 0u, 0)) {
        const uint32_t te_base = kM3dPipelineBase + 3u * 0x10u;
        const uint32_t gm_base = kM3dPipelineBase + 4u * 0x10u;
        const bool has_task = (regs_[te_base] & 1u) != 0u;
        const uint64_t te_va = (static_cast<uint64_t>(regs_[te_base + 5] & 0xFFu) << 32) | regs_[te_base + 6];
        const uint64_t gm_va = ((regs_[gm_base] & 1u) != 0u)
                                   ? ((static_cast<uint64_t>(regs_[gm_base + 5] & 0xFFu) << 32) | regs_[gm_base + 6])
                                   : 0ull;
        res.is_mesh_draw = true;
        res.mesh_has_task = has_task && (te_va >= 0x100000ull);
        draw_task_va = res.mesh_has_task ? vs_va : 0ull;
        draw_mesh_va = res.mesh_has_task ? te_va : vs_va;
        DrawMeshInfo* mi = draw_arenas_.AllocMesh();
        mi->task_gpu_va = draw_task_va;
        mi->mesh_gpu_va = draw_mesh_va;
        mi->mesh_prim_hdr_va = gm_va;
        mi->mesh_args_gpu_va = 0ull;
        mi->mesh_regs[0] = regs_[kM3dMeshShaderA];
        mi->mesh_regs[1] = regs_[kM3dMeshShaderB];
        mi->mesh_regs[2] = regs_[kM3dMeshInitShader];
        mi->pad_ = 0u;
        res.mesh = mi;
        cur.has_mesh_draws = true;
    } else {
        const uint32_t gm_base = kM3dPipelineBase + 4u * 0x10u;
        if (__builtin_expect((regs_[gm_base] & 1u) != 0u, 0)) {
            const uint64_t gm_va = stage_va(4u);
            if (gm_va >= 0x100000ull) {
                res.gs_gpu_va = gm_va;
            }
        }
        if (__builtin_expect(regs_[kM3dXfbEnable] != 0u, 0)) {
            DrawXfbInfo* xi = draw_arenas_.AllocXfb();
            *xi = DrawXfbInfo{};
            xi->raster_discard = (regs_[kM3dRasterizeEnable] == 0u) ? 1u : 0u;
            uint64_t lh = 0xcbf29ce484222325ull ^ (static_cast<uint64_t>(xi->raster_discard) << 63);
            uint32_t any_layout = 0u;
            for (uint32_t i = 0u; i < 4u; ++i) {
                const uint32_t b = kM3dXfbBufBase + i * 8u;
                const uint32_t c = kM3dXfbCtrlBase + i * 4u;
                const uint32_t en = regs_[b + 0u];
                const uint64_t va = (static_cast<uint64_t>(regs_[b + 1u]) << 32) | regs_[b + 2u];
                const uint32_t sz = regs_[b + 3u];
                const uint32_t off = regs_[b + 4u];
                const uint32_t st = regs_[c + 0u];
                const uint32_t vc = regs_[c + 1u];
                const uint32_t str = regs_[c + 2u];
                xi->buf_va[i] = va;
                xi->buf_size[i] = sz;
                xi->buf_start_off[i] = off;
                xi->stream[i] = st;
                xi->varying_count[i] = vc;
                xi->stride[i] = str;
                if (en != 0u && va >= 0x100000ull && sz > 0u && (vc > 0u || str > 0u)) {
                    xi->buf_enable_mask |= (1u << i);
                }
                if (vc > 0u && str > 0u) {
                    any_layout |= (1u << i);
                    lh = (lh ^ st) * 0x100000001b3ull;
                    lh = (lh ^ vc) * 0x100000001b3ull;
                    lh = (lh ^ str) * 0x100000001b3ull;
                    const uint32_t words = ((vc + 3u) / 4u <= 32u) ? ((vc + 3u) / 4u) : 32u;
                    const uint32_t loff = kM3dStreamOutLayout + i * 32u;
                    for (uint32_t w = 0u; w < words; ++w) {
                        const uint32_t lv = regs_[loff + w];
                        xi->layout[i][w] = lv;
                        lh = (lh ^ lv) * 0x100000001b3ull;
                    }
                }
            }
            if (any_layout != 0u) {
                xi->layout_hash = (lh != 0ull) ? lh : 1ull;
                res.xfb = xi;
            }
        }
    }
    const uint32_t num_cbuf_stages = (res.mesh_has_task || res.gs_gpu_va != 0) ? 3u : 2u;
    if (prof_frame_ && res.is_mesh_draw) ++prof_mesh_draws_;
    const uint64_t tp_cb0 = prof_frame_ ? platform::NowNs() : 0ull;
    if (__builtin_expect(root_tables_loaded_ && ubo_ring_ != nullptr, 0)) {
        if (root_tables_dirty_ || root_tables_host_va_ == 0ull) {
            if (ubo_ring_->PushCopySlot(cur_ubo_slot_, root_tables_, sizeof(root_tables_), 256, &root_tables_host_va_)) {
                root_tables_dirty_ = false;
            }
        }
    }
    auto emit_cbuf_block = [&](const DrawCbufEntry* entries, uint32_t cnt,
                               const uint32_t gmask[3], const uint32_t vmask[3], bool allow_cache) {
        uint32_t root_add_mask = 0u;
        if (__builtin_expect(root_tables_loaded_ && root_tables_host_va_ != 0ull, 0)) {
            constexpr uint32_t kRootBit = 1u << 17;
            for (uint32_t st = 0; st < num_cbuf_stages; ++st) {
                const bool compile_input = (st == 0u && res.tex_cb_slot != 2u);
                if ((gmask[st] & kRootBit) == 0u && (vmask[st] & kRootBit) == 0u &&
                    (compile_input || last_hint_ptr_ == nullptr || (last_hint_ptr_->mask[st] & kRootBit) != 0u)) {
                    root_add_mask |= (1u << st);
                }
            }
        }
        const uint32_t total = cnt + static_cast<uint32_t>(__builtin_popcount(root_add_mask));
        if (total == 0u) {
            res.cbufs = nullptr;
            last_cbuf_block_ = nullptr;
            return;
        }
        DrawCbufBlock* blk = draw_arenas_.AllocCbufBlock(total, cur_draw_idx);
        for (uint32_t st = 0; st < 3u; ++st) {
            const uint32_t rb = (root_add_mask & (1u << st)) ? (1u << 17) : 0u;
            blk->guest_mask[st] = gmask[st];
            blk->valid_mask[st] = vmask[st] | rb;
            blk->present_mask[st] = blk->guest_mask[st] | blk->valid_mask[st];
        }
        DrawCbufEntry* dst = blk->Entries();
        if (__builtin_expect(root_add_mask == 0u, 1)) {
            blk->stage_off[0] = 0u;
            blk->stage_off[1] = static_cast<uint8_t>(__builtin_popcount(gmask[0]));
            blk->stage_off[2] = static_cast<uint8_t>(blk->stage_off[1] + __builtin_popcount(gmask[1]));
            std::memcpy(dst, entries, cnt * sizeof(DrawCbufEntry));
        } else {
            uint32_t out = 0u;
            uint32_t in = 0u;
            for (uint32_t st = 0; st < 3u; ++st) {
                blk->stage_off[st] = static_cast<uint8_t>(out);
                while (in < cnt && entries[in].stage == st) dst[out++] = entries[in++];
                if (root_add_mask & (1u << st)) {
                    dst[out++] = {0ull, root_tables_host_va_, static_cast<uint32_t>(sizeof(root_tables_)),
                                  static_cast<uint8_t>(st), 17u, 0u, 0u};
                }
            }
        }
        res.cbufs = blk;
        if (allow_cache) {
            last_cbuf_block_ = blk;
            last_cbuf_pass_idx_ = cur.pass_index;
            last_cbuf_tex_slot_ = res.tex_cb_slot;
            last_cbuf_f2i_ = res.f2i_nan_indefinite;
            last_cbuf_has_root_ = root_tables_loaded_;
            last_cbuf_root_va_ = root_tables_host_va_;
        } else {
            last_cbuf_block_ = nullptr;
        }
    };
    if (ubo_ring_ != nullptr && gpu_va_fn_ != nullptr) {
        const uint64_t hk_vs = res.is_mesh_draw ? (draw_mesh_va | 1ull) : vs_va;
        const uint64_t hk_gs = res.is_mesh_draw ? draw_task_va : res.gs_gpu_va;
        const bool same_prog = (last_cbuf_stages_ == num_cbuf_stages &&
                                hk_vs == last_cbuf_vs_ && hk_gs == last_cbuf_gs_ && fs_va == last_cbuf_fs_);
        bool can_fast_rebind = false;
        if (same_prog && cbuf_ver_ != last_cbuf_ver_ && last_cbuf_ver_ != 0u) {
            if (__builtin_expect(num_cbuf_stages == 2u, 1)) {
                const uint32_t gm0 = cbuf_bound_mask_[0] & last_cbuf_hint_mask_[0];
                const uint32_t gm1 = cbuf_bound_mask_[1] & last_cbuf_hint_mask_[1];
                can_fast_rebind = (gm0 == last_cbuf_guest_mask_[0] && gm1 == last_cbuf_guest_mask_[1] &&
                                   (cbuf_is_inline_mask_[0] & gm0) == last_cbuf_inline_mask_[0] &&
                                   (cbuf_is_inline_mask_[1] & gm1) == last_cbuf_inline_mask_[1]);
            } else {
                can_fast_rebind = true;
                for (uint32_t st = 0; st < num_cbuf_stages; ++st) {
                    const uint32_t hw_st = (st == 2u && res.mesh_has_task) ? 3u : st;
                    const uint32_t gm = cbuf_bound_mask_[hw_st] & last_cbuf_hint_mask_[st];
                    if (gm != last_cbuf_guest_mask_[st] ||
                        (cbuf_is_inline_mask_[hw_st] & gm) != last_cbuf_inline_mask_[st]) {
                        can_fast_rebind = false;
                        break;
                    }
                }
            }
        }
        if (cbuf_ver_ != 0u && same_prog && (cbuf_ver_ == last_cbuf_ver_ || can_fast_rebind)) {
            uint32_t any_dirty = (cbuf_dirty_mask_[0] & last_cbuf_guest_mask_[0]) |
                                 (cbuf_dirty_mask_[1] & last_cbuf_guest_mask_[1]);
            if (__builtin_expect(num_cbuf_stages > 2u, 0)) {
                const uint32_t hw2 = res.mesh_has_task ? 3u : 2u;
                any_dirty |= (cbuf_dirty_mask_[hw2] & last_cbuf_guest_mask_[2]);
            }
            if (__builtin_expect(any_dirty == 0u && last_cbuf_block_ != nullptr &&
                                 cur.pass_index == last_cbuf_pass_idx_ &&
                                 res.tex_cb_slot == last_cbuf_tex_slot_ &&
                                 res.f2i_nan_indefinite == last_cbuf_f2i_ &&
                                 root_tables_loaded_ == last_cbuf_has_root_ &&
                                 root_tables_host_va_ == last_cbuf_root_va_, 1)) {
                // Zero-copy 1-pointer DrawCbufBlock reuse (also covers binds to unused stages/slots)!
                if (can_fast_rebind) last_cbuf_ver_ = cbuf_ver_;
                res.cbufs = last_cbuf_block_;
            } else {
                uint32_t out_vmask[3] = {last_cbuf_valid_mask_[0], last_cbuf_valid_mask_[1], last_cbuf_valid_mask_[2]};
                bool rebind_ok = true;
                if (any_dirty != 0u) {
                    for (uint32_t st = 0; st < num_cbuf_stages; ++st) {
                        const uint32_t hw_st = (st == 2u && res.mesh_has_task) ? 3u : st;
                        uint32_t dm = cbuf_dirty_mask_[hw_st] & last_cbuf_guest_mask_[st];
                        while (dm != 0u) {
                            const uint32_t sl = static_cast<uint32_t>(__builtin_ctz(dm));
                            dm &= dm - 1u;
                            const uint32_t bit = 1u << sl;
                            const auto entry = last_cbuf_slot_idx_[st][sl];
                            auto& ce = last_cbuf_entries_[entry];
                            auto& sizes = last_cbuf_sizes_[entry];
                            if (can_fast_rebind) {
                                const uint64_t new_gva = bound_cbuf_va_[hw_st][sl];
                                const bool gva_changed = (ce.guest_va != new_gva);
                                ce.guest_va = new_gva;
                                uint32_t sz = bound_cbuf_size_[hw_st][sl];
                                if (sz == 0u) sz = 256u;
                                if (sz > 65536u) sz = 65536u;
                                if (sizes.need > 0u && sizes.need < sz) sz = sizes.need;
                                ce.size = sz;
                                if (!ce.host_va) {
                                    sizes.snapshot = sz;
                                } else if (gva_changed) {
                                    uint32_t ssz = sz;
                                    for (uint32_t oi = 0u; oi < last_inline_count_; ++oi) {
                                        const auto& oe = last_cbuf_entries_[last_inline_indices_[oi]];
                                        if (oe.host_va && oe.guest_va == new_gva && oe.size > ssz) ssz = oe.size;
                                    }
                                    sizes.snapshot = ssz;
                                } else if (sz > sizes.snapshot) {
                                    sizes.snapshot = sz;
                                }
                            }
                            if (!ce.host_va) {
                                TrackDeferredCbuf(hw_st, sl, ce.guest_va, ce.size);
                                cbuf_dirty_mask_[hw_st] &= ~bit;
                            } else {
                                uint64_t host_va = 0;
                                if (!LookupCbufFrameCache(ce.guest_va, ce.size, &host_va)) {
                                    const uint32_t snap_sz = (sizes.snapshot >= ce.size) ? sizes.snapshot : ce.size;
                                    if (SnapshotGuestCbuf(ce.guest_va, snap_sz, &host_va)) {
                                        StoreCbufFrameCache(ce.guest_va, host_va, snap_sz);
                                    }
                                }
                                if (host_va != 0) {
                                    ce.host_va = host_va;
                                    cbuf_host_va_[hw_st][sl] = host_va;
                                    cbuf_host_sz_[hw_st][sl] = ce.size;
                                    cbuf_dirty_mask_[hw_st] &= ~bit;
                                } else {
                                    ce.host_va = 0;
                                    out_vmask[st] &= ~bit;
                                    last_cbuf_ver_ = 0u;
                                    rebind_ok = false;
                                }
                            }
                        }
                    }
                    if (can_fast_rebind && rebind_ok) {
                        last_cbuf_ver_ = cbuf_ver_;
                    }
                } else if (can_fast_rebind) {
                    last_cbuf_ver_ = cbuf_ver_;
                }
                emit_cbuf_block(last_cbuf_entries_, last_cbuf_count_, last_cbuf_guest_mask_, out_vmask, rebind_ok);
                def_cb_pending_ += last_cbuf_def_cnt_;
            }
            if (prof_frame_ && hk_vs != 0) {
                if (last_hint_ptr_ != nullptr) ++prof_hint_hits_;
                else ++prof_hint_misses_;
            }
        } else {
            const ShaderCbufHint* hint = nullptr;
            if (hk_vs != 0) {
                if (hk_vs == last_hint_vs_ && hk_gs == last_hint_gs_ && fs_va == last_hint_fs_) {
                    hint = last_hint_ptr_;
                } else {
                    const uint32_t l1_idx = static_cast<uint32_t>(
                        ((hk_vs >> 8) ^ ((fs_va >> 8) * 31ull) ^ (hk_gs >> 8)) & (kHintL1Slots - 1u));
                    auto& hl1 = hint_l1_[l1_idx];
                    if (hl1.vs_va == hk_vs && hl1.gs_va == hk_gs && hl1.fs_va == fs_va) {
                        hint = hl1.ptr;
                    } else {
                        const uint64_t kh = ((hk_vs >> 8) * 0x9e3779b97f4a7c15ull) ^
                                            ((hk_gs >> 8) * 0x517cc1b727220a95ull) ^
                                            ((fs_va >> 8) * 0xbf58476d1ce4e5b9ull);
                        const uint32_t base = static_cast<uint32_t>((kh ^ (kh >> 33)) & (kCbufHintSlots - 1u));
                        for (uint32_t p = 0; p < 16u; ++p) {
                            const auto& h = cbuf_hints_[(base + p) & (kCbufHintSlots - 1u)];
                            if (h.vs_va == 0) break;
                            if (h.vs_va == hk_vs && h.gs_va == hk_gs && h.fs_va == fs_va) {
                                hint = &h;
                                break;
                            }
                        }
                        hl1 = {hk_vs, hk_gs, fs_va, hint};
                    }
                    last_hint_vs_ = hk_vs;
                    last_hint_gs_ = hk_gs;
                    last_hint_fs_ = fs_va;
                    last_hint_ptr_ = hint;
                }
                if (prof_frame_) {
                    if (hint != nullptr) ++prof_hint_hits_;
                    else ++prof_hint_misses_;
                }
            }
            uint32_t rec_cnt = 0;
            uint32_t rec_def = 0;
            uint32_t rec_inline_cnt = 0;
            auto& rec_inline_idx = last_inline_indices_;
            bool all_ok = true;
            uint32_t rec_gmask[3]{};
            uint32_t rec_vmask[3]{};
            uint32_t rec_inline_mask[3]{};
            uint32_t rec_hint_mask[3]{0x3FFFFu, 0x3FFFFu, 0x3FFFFu};
            for (uint32_t st = 0; st < num_cbuf_stages; ++st) {
                const uint32_t hw_st = (st == 2u && res.mesh_has_task) ? 3u : st;
                const uint32_t hmask = hint ? hint->mask[st] : 0x3FFFFu;
                rec_hint_mask[st] = hmask;
                uint32_t bmask = cbuf_bound_mask_[hw_st] & hmask;
                rec_inline_mask[st] = cbuf_is_inline_mask_[hw_st] & bmask;
                while (bmask != 0) {
                    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(bmask));
                    bmask &= bmask - 1u;
                    const uint64_t gva = bound_cbuf_va_[hw_st][slot];
                    const uint32_t bit = 1u << slot;
                    uint32_t sz = bound_cbuf_size_[hw_st][slot];
                    if (sz == 0) sz = 256u;
                    if (sz > 65536u) sz = 65536u;
                    uint32_t clamped_need = 0u;
                    if (hint != nullptr) {
                        const uint32_t need = hint->sizes[st][slot];
                        if (need > 0u) {
                            clamped_need = need;
                            if (need < sz) sz = need;
                        }
                    }
                    rec_gmask[st] |= bit;
                    if ((cbuf_is_inline_mask_[hw_st] & bit) == 0u) {
                        // Defer non-inline cbufs: deduplicated & copied in parallel across 4 CCX-1 workers!
                        TrackDeferredCbuf(hw_st, slot, gva, sz);
                        cbuf_dirty_mask_[hw_st] &= ~bit;
                        ++def_cb_pending_;
                        ++rec_def;
                        if (rec_cnt < 54u) {
                            last_cbuf_slot_idx_[st][slot] = static_cast<uint8_t>(rec_cnt);
                            last_cbuf_sizes_[rec_cnt] = {clamped_need, sz};
                            last_cbuf_entries_[rec_cnt++] = {gva, 0ull, sz, static_cast<uint8_t>(st),
                                                             static_cast<uint8_t>(slot), 0u, 0u};
                        }
                        continue;
                    }
                    uint32_t cross_max_sz = sz;
                    uint64_t host_va = 0;
                    if ((cbuf_dirty_mask_[hw_st] & bit) == 0 && cbuf_host_va_[hw_st][slot] != 0 && cbuf_host_sz_[hw_st][slot] >= sz) {
                        host_va = cbuf_host_va_[hw_st][slot];
                        rec_vmask[st] |= bit;
                    } else {
                        if (LookupCbufFrameCache(gva, sz, &host_va, &cross_max_sz)) {
                            rec_vmask[st] |= bit;
                            cbuf_host_va_[hw_st][slot] = host_va;
                            cbuf_host_sz_[hw_st][slot] = sz;
                            cbuf_dirty_mask_[hw_st] &= ~bit;
                        } else {
                            if (hint != nullptr) {
                                for (uint32_t ost = st + 1u; ost < num_cbuf_stages; ++ost) {
                                    const uint32_t ohw = (ost == 2u && res.mesh_has_task) ? 3u : ost;
                                    uint32_t obm = cbuf_bound_mask_[ohw] & hint->mask[ost] & cbuf_is_inline_mask_[ohw];
                                    while (obm != 0u) {
                                        const uint32_t osl = static_cast<uint32_t>(__builtin_ctz(obm));
                                        obm &= obm - 1u;
                                        if (bound_cbuf_va_[ohw][osl] == gva) {
                                            uint32_t osz = bound_cbuf_size_[ohw][osl];
                                            if (osz == 0u) osz = 256u;
                                            if (osz > 65536u) osz = 65536u;
                                            const uint32_t oneed = hint->sizes[ost][osl];
                                            if (oneed > 0u && oneed < osz) osz = oneed;
                                            if (osz > cross_max_sz) cross_max_sz = osz;
                                        }
                                    }
                                }
                            }
                            if (SnapshotGuestCbuf(gva, cross_max_sz, &host_va)) {
                                rec_vmask[st] |= bit;
                                cbuf_host_va_[hw_st][slot] = host_va;
                                cbuf_host_sz_[hw_st][slot] = sz;
                                cbuf_dirty_mask_[hw_st] &= ~bit;
                                StoreCbufFrameCache(gva, host_va, cross_max_sz);
                            } else {
                                all_ok = false;
                            }
                        }
                    }
                    if (rec_cnt < 54u) {
                        if (host_va != 0) rec_inline_idx[rec_inline_cnt++] = static_cast<uint8_t>(rec_cnt);
                        last_cbuf_slot_idx_[st][slot] = static_cast<uint8_t>(rec_cnt);
                        last_cbuf_sizes_[rec_cnt] = {clamped_need, cross_max_sz};
                        last_cbuf_entries_[rec_cnt++] = {gva, host_va, sz, static_cast<uint8_t>(st),
                                                         static_cast<uint8_t>(slot), 0u, 0u};
                    }
                }
            }
            if (rec_inline_cnt >= 2u) {
                for (uint32_t ii = 0; ii < rec_inline_cnt; ++ii) {
                    const uint32_t ci = rec_inline_idx[ii];
                    uint32_t msz = last_cbuf_entries_[ci].size;
                    const uint64_t cgva = last_cbuf_entries_[ci].guest_va;
                    for (uint32_t ij = 0; ij < rec_inline_cnt; ++ij) {
                        const auto& ej = last_cbuf_entries_[rec_inline_idx[ij]];
                        if (ej.guest_va == cgva && ej.size > msz) msz = ej.size;
                    }
                    last_cbuf_sizes_[ci].snapshot = msz;
                }
            }
            emit_cbuf_block(last_cbuf_entries_, rec_cnt, rec_gmask, rec_vmask, all_ok && cbuf_ver_ != 0u);
            if (all_ok && cbuf_ver_ != 0u) {
                last_cbuf_ver_ = cbuf_ver_;
                last_cbuf_vs_ = hk_vs;
                last_cbuf_gs_ = hk_gs;
                last_cbuf_fs_ = fs_va;
                last_cbuf_stages_ = num_cbuf_stages;
                last_cbuf_guest_mask_[0] = rec_gmask[0];
                last_cbuf_guest_mask_[1] = rec_gmask[1];
                last_cbuf_guest_mask_[2] = rec_gmask[2];
                last_cbuf_valid_mask_[0] = rec_vmask[0];
                last_cbuf_valid_mask_[1] = rec_vmask[1];
                last_cbuf_valid_mask_[2] = rec_vmask[2];
                last_cbuf_inline_mask_[0] = rec_inline_mask[0];
                last_cbuf_inline_mask_[1] = rec_inline_mask[1];
                last_cbuf_inline_mask_[2] = rec_inline_mask[2];
                last_cbuf_hint_mask_[0] = rec_hint_mask[0];
                last_cbuf_hint_mask_[1] = rec_hint_mask[1];
                last_cbuf_hint_mask_[2] = rec_hint_mask[2];
                last_cbuf_def_cnt_ = rec_def;
                last_cbuf_count_ = rec_cnt;
                last_inline_count_ = rec_inline_cnt;
            } else {
                last_cbuf_ver_ = 0u;
            }
        }
    } else if (__builtin_expect(root_tables_loaded_ && root_tables_host_va_ != 0ull, 0)) {
        const uint32_t zero_mask[3]{};
        emit_cbuf_block(nullptr, 0u, zero_mask, zero_mask, false);
    }
    if (tp_cb0 != 0ull) prof_emit_cbuf_ns_ += platform::NowNs() - tp_cb0;
    const uint32_t dirty = jit_ctx_.state_dirty_mask;
    if (!res.is_mesh_draw) {
        if ((dirty & (kDirtyVbAddr | kDirtyVtxLayout)) != 0u) {
            if ((dirty & kDirtyVtxLayout) == 0u && ds_cache_.vi_gen != 0u) {
                uint16_t vb_mask = 0u;
                bool stride_changed = false;
                uint32_t em = cached_vb_enabled_mask_;
                while (em != 0u) {
                    const uint32_t s = static_cast<uint32_t>(__builtin_ctz(em));
                    em &= em - 1u;
                    const uint32_t sb = kM3dVertexStreamBase + s * 4u;
                    const uint64_t va = (static_cast<uint64_t>(regs_[sb + 1] & 0xFFu) << 32) | regs_[sb + 2];
                    uint32_t eff_stride = 0u;
                    if (va >= 0x100000ull) {
                        cached_vb_gpu_va_[s] = va;
                        eff_stride = cached_vb_raw_stride_[s];
                        vb_mask |= static_cast<uint16_t>(1u << s);
                    } else {
                        cached_vb_gpu_va_[s] = 0ull;
                    }
                    if (eff_stride != ds_cache_.vb_stride[s]) {
                        ds_cache_.vb_stride[s] = eff_stride;
                        stride_changed = true;
                    }
                }
                if (vb_mask != ds_cache_.vb_enabled_mask) {
                    ds_cache_.vb_enabled_mask = vb_mask;
                    stride_changed = true;
                }
                cached_vb_valid_mask_ = vb_mask;
                cached_vb_max_s_ = (vb_mask != 0u)
                                       ? static_cast<uint8_t>(32u - static_cast<uint32_t>(__builtin_clz(static_cast<uint32_t>(vb_mask))))
                                       : 0u;
                if (stride_changed) {
                    if (++ds_cache_.vi_gen == 0u) ds_cache_.vi_gen = 1u;
                    ds_state_dirty_ = true;
                }
                jit_ctx_.state_dirty_mask &= ~kDirtyVbAddr;
            } else {
                uint16_t vb_mask = 0u;
                uint16_t en_mask = 0u;
                uint32_t new_stride[kMaxVbStreams]{};
                uint32_t new_divisor[kMaxVbStreams]{};
                for (uint32_t s = 0; s < kMaxVbStreams; ++s) {
                    cached_vb_gpu_va_[s] = 0;
                    const uint32_t sb = kM3dVertexStreamBase + s * 4u;
                    const uint32_t fmt = regs_[sb];
                    const uint32_t raw_st = fmt & 0xFFFu;
                    cached_vb_raw_stride_[s] = raw_st;
                    if ((fmt & (1u << 12)) != 0 || raw_st != 0) {
                        en_mask |= static_cast<uint16_t>(1u << s);
                        const uint64_t va = (static_cast<uint64_t>(regs_[sb + 1] & 0xFFu) << 32) | regs_[sb + 2];
                        if (va >= 0x100000ull) {
                            cached_vb_gpu_va_[s] = va;
                            new_stride[s] = raw_st;
                            vb_mask |= static_cast<uint16_t>(1u << s);
                        }
                    }
                }
                cached_vb_enabled_mask_ = en_mask;
                cached_vb_valid_mask_ = vb_mask;
                cached_vb_max_s_ = (vb_mask != 0u)
                                       ? static_cast<uint8_t>(32u - static_cast<uint32_t>(__builtin_clz(static_cast<uint32_t>(vb_mask))))
                                       : 0u;
                uint16_t inst_mask = 0u;
                for (uint32_t s = 0; s < kMaxVbStreams; ++s) {
                    if (regs_[kM3dVertexStreamInstBase + s] != 0u) {
                        inst_mask |= static_cast<uint16_t>(1u << s);
                        new_divisor[s] = regs_[kM3dVertexStreamBase + s * 4u + 3u];
                    } else {
                        new_divisor[s] = 1u;
                    }
                }
                const bool attrib_changed =
                    (ds_cache_.vi_gen == 0u) ||
                    (((dirty & kDirtyVtxAttrib) != 0u) &&
                     std::memcmp(&regs_[kM3dVertexAttribBase], ds_cache_.vtx_attrib_regs, sizeof(ds_cache_.vtx_attrib_regs)) != 0);
                const bool vi_changed =
                    attrib_changed || (inst_mask != ds_cache_.vb_instanced_mask) ||
                    (vb_mask != ds_cache_.vb_enabled_mask) ||
                    (std::memcmp(new_stride, ds_cache_.vb_stride, sizeof(new_stride)) != 0) ||
                    (std::memcmp(new_divisor, ds_cache_.vb_divisor, sizeof(new_divisor)) != 0);
                if (vi_changed) {
                    std::memcpy(ds_cache_.vb_stride, new_stride, sizeof(ds_cache_.vb_stride));
                    std::memcpy(ds_cache_.vb_divisor, new_divisor, sizeof(ds_cache_.vb_divisor));
                    ds_cache_.vb_instanced_mask = inst_mask;
                    ds_cache_.vb_enabled_mask = vb_mask;
                    if (attrib_changed) {
                        std::memcpy(ds_cache_.vtx_attrib_regs, &regs_[kM3dVertexAttribBase], sizeof(ds_cache_.vtx_attrib_regs));
                        ds_cache_.vi_type_key = tegra::PackVtxAttribTypeKey(ds_cache_.vtx_attrib_regs);
                    }
                    if (++ds_cache_.vi_gen == 0u) ds_cache_.vi_gen = 1u;
                    ds_state_dirty_ = true;
                }
                jit_ctx_.state_dirty_mask &= ~(kDirtyVbAddr | kDirtyVtxLayout);
            }
        }
        res.vb_valid_mask = cached_vb_valid_mask_;
        const uint32_t vb_ms = cached_vb_max_s_;
        for (uint32_t s = 0; s < vb_ms; ++s) {
            res.host_vb_off[s] = UINT64_MAX;
            res.vb_gpu_va[s] = cached_vb_gpu_va_[s];
        }
        if (__builtin_expect(indirect_gva != 0, 0)) {
            res.has_vb_limits = true;
            for (uint32_t s = 0; s < kMaxVbStreams; ++s) res.vb_limit_bytes[s] = 0;
            for (uint32_t s = 0; s < vb_ms; ++s) {
                const uint64_t va = cached_vb_gpu_va_[s];
                if (va >= 0x100000ull) {
                    const uint64_t vlim = (static_cast<uint64_t>(regs_[0x7C0u + s * 2u] & 0xFFu) << 32) |
                                          regs_[0x7C0u + s * 2u + 1u];
                    if (vlim >= va && (vlim - va + 1ull) <= 64ull * 1024 * 1024) {
                        res.vb_limit_bytes[s] = static_cast<uint32_t>(vlim - va + 1ull);
                    } else if (vlim == 0ull) {
                        const uint64_t vsz =
                            (static_cast<uint64_t>(regs_[kAmpereVbSizeBase + s * 2u] & 0xFFu) << 32) |
                            regs_[kAmpereVbSizeBase + s * 2u + 1u];
                        if (vsz > 0ull && vsz <= 64ull * 1024 * 1024) {
                            res.vb_limit_bytes[s] = static_cast<uint32_t>(vsz);
                        }
                    }
                }
            }
        }
    }
    bool dyn_changed = (ds_cache_.dyn_state_gen == 0u);
    if (__builtin_expect((dirty & (kDirtyCmask | kDirtyVp | kDirtySc | kDirtyBlend | kDirtyStencil | kDirtyRaster)) != 0u, 0)) {
        if ((dirty & kDirtyCmask) != 0u) {
            uint32_t cmask_packed = 0u;
            const bool cmask_common = (regs_[kM3dColorMaskCommon] & 1u) != 0u;
            if (cmask_common) {
                const uint32_t raw = regs_[kM3dColorMask0];
                const uint32_t bits = (raw & 1u) | (((raw >> 4) & 1u) << 1) |
                                      (((raw >> 8) & 1u) << 2) | (((raw >> 12) & 1u) << 3);
                cmask_packed = bits * 0x11111111u;
            } else {
                for (uint32_t r = 0; r < 8u; ++r) {
                    const uint32_t raw = regs_[kM3dColorMask0 + r];
                    const uint32_t bits = (raw & 1u) | (((raw >> 4) & 1u) << 1) |
                                          (((raw >> 8) & 1u) << 2) | (((raw >> 12) & 1u) << 3);
                    cmask_packed |= (bits << (r * 4u));
                }
            }
            if (cmask_packed != ds_cache_.color_mask_packed) {
                ds_cache_.color_mask_packed = cmask_packed;
                ds_state_dirty_ = true;
            }
            jit_ctx_.state_dirty_mask &= ~kDirtyCmask;
        }

        // Decode real Maxwell3D viewport (0x280..0x286) and scissor (0x380..0x382) ONLY when dirty!
        if ((dirty & kDirtyVp) != 0u) {
            float vx = 0.0f, vy = 0.0f, vw = 0.0f, vh = 0.0f, min_z = 0.0f, max_z = 1.0f;
            bool has_vp = false;
            const bool lower_left = (regs_[kM3dWindowOrigin] & 1u) != 0u;
            const uint32_t clip_x = regs_[kM3dSurfaceClipX] & 0xFFFFu;
            const uint32_t clip_w = (regs_[kM3dSurfaceClipX] >> 16) & 0xFFFFu;
            const uint32_t clip_y = regs_[kM3dSurfaceClipY] & 0xFFFFu;
            const uint32_t clip_h = ((regs_[kM3dSurfaceClipY] >> 16) & 0xFFFFu) != 0u
                                        ? ((regs_[kM3dSurfaceClipY] >> 16) & 0xFFFFu)
                                        : cur.height;
            if ((regs_[kM3dViewportScaleOffsetEnable] & 1u) == 0u) {
                vx = static_cast<float>(clip_x);
                vy = static_cast<float>(clip_y);
                vw = clip_w > 0u ? static_cast<float>(clip_w) : static_cast<float>(cur.width);
                vh = clip_h > 0u ? static_cast<float>(clip_h) : static_cast<float>(cur.height);
                if (lower_left) {
                    vy += vh;
                    vh = -vh;
                }
                has_vp = (vw != 0.0f && vh != 0.0f);
            } else {
                float sx = 0.0f, sy = 0.0f, sz = 0.5f, tx = 0.0f, ty = 0.0f, tz = 0.5f;
                std::memcpy(&sx, &regs_[kM3dViewportScaleX], 4);
                std::memcpy(&sy, &regs_[kM3dViewportScaleY], 4);
                std::memcpy(&sz, &regs_[kM3dViewportScaleZ], 4);
                std::memcpy(&tx, &regs_[kM3dViewportTransX], 4);
                std::memcpy(&ty, &regs_[kM3dViewportTransY], 4);
                std::memcpy(&tz, &regs_[kM3dViewportTransZ], 4);
                if (sx != 0.0f && sy != 0.0f) {
                    vx = tx - sx;
                    vw = sx * 2.0f;
                    vy = ty - sy;
                    vh = sy * 2.0f;
                    const bool y_negate = (((regs_[kM3dViewportSwizzle] >> 4) & 7u) == 3u);
                    if (lower_left) {
                        vy += static_cast<float>(clip_h);
                        vh = -vh;
                    }
                    if (y_negate) {
                        vy += vh;
                        vh = -vh;
                    }
                    const float reduce_z = ((regs_[kM3dDepthMode] & 1u) == 0u) ? 1.0f : 0.0f;
                    min_z = tz - sz * reduce_z;
                    max_z = tz + sz;
                    if (min_z < 0.0f) min_z = 0.0f;
                    if (min_z > 1.0f) min_z = 1.0f;
                    if (max_z < 0.0f) max_z = 0.0f;
                    if (max_z > 1.0f) max_z = 1.0f;
                    has_vp = true;
                }
            }
            if (ds_cache_.vp_x != vx || ds_cache_.vp_y != vy || ds_cache_.vp_w != vw ||
                ds_cache_.vp_h != vh || ds_cache_.vp_min_z != min_z || ds_cache_.vp_max_z != max_z ||
                ds_cache_.has_viewport != has_vp) {
                ds_cache_.vp_x = vx;
                ds_cache_.vp_y = vy;
                ds_cache_.vp_w = vw;
                ds_cache_.vp_h = vh;
                ds_cache_.vp_min_z = min_z;
                ds_cache_.vp_max_z = max_z;
                ds_cache_.has_viewport = has_vp;
                ds_state_dirty_ = true;
                dyn_changed = true;
            }
            jit_ctx_.state_dirty_mask &= ~kDirtyVp;
        }

        if ((dirty & kDirtySc) != 0u) {
            bool new_has_sc = false;
            int32_t new_sc_x = 0, new_sc_y = 0;
            uint32_t new_sc_w = 0, new_sc_h = 0;
            if ((regs_[kM3dScissor0Enable] & 1u) != 0u) {
                const bool lower_left = (regs_[kM3dWindowOrigin] & 1u) != 0u;
                const uint32_t clip_h = ((regs_[kM3dSurfaceClipY] >> 16) & 0xFFFFu) != 0u
                                            ? ((regs_[kM3dSurfaceClipY] >> 16) & 0xFFFFu)
                                            : cur.height;
                const int32_t min_x = static_cast<int32_t>(regs_[kM3dScissor0Horiz] & 0xFFFFu);
                const int32_t max_x = static_cast<int32_t>((regs_[kM3dScissor0Horiz] >> 16) & 0xFFFFu);
                const int32_t raw_min_y = static_cast<int32_t>(regs_[kM3dScissor0Vert] & 0xFFFFu);
                const int32_t raw_max_y = static_cast<int32_t>((regs_[kM3dScissor0Vert] >> 16) & 0xFFFFu);
                int32_t min_y = lower_left ? (static_cast<int32_t>(clip_h) - raw_max_y) : raw_min_y;
                int32_t max_y = lower_left ? (static_cast<int32_t>(clip_h) - raw_min_y) : raw_max_y;
                if (min_y < 0) min_y = 0;
                if (max_y < min_y) max_y = min_y;
                new_sc_x = min_x >= 0 ? min_x : 0;
                new_sc_y = min_y;
                new_sc_w = (max_x > new_sc_x) ? static_cast<uint32_t>(max_x - new_sc_x) : 0u;
                new_sc_h = (max_y > min_y) ? static_cast<uint32_t>(max_y - min_y) : 0u;
                new_has_sc = true;
            }
            if (ds_cache_.has_scissor != new_has_sc || ds_cache_.sc_x != new_sc_x ||
                ds_cache_.sc_y != new_sc_y || ds_cache_.sc_w != new_sc_w || ds_cache_.sc_h != new_sc_h) {
                ds_cache_.has_scissor = new_has_sc;
                ds_cache_.sc_x = new_sc_x;
                ds_cache_.sc_y = new_sc_y;
                ds_cache_.sc_w = new_sc_w;
                ds_cache_.sc_h = new_sc_h;
                ds_state_dirty_ = true;
                dyn_changed = true;
            }
            jit_ctx_.state_dirty_mask &= ~kDirtySc;
        }

        if ((dirty & kDirtyBlend) != 0u) {
            uint32_t new_rt_blend[8]{};
            const bool per_target = (regs_[tegra::kM3dBlendPerTargetEnable] & 1u) != 0u;
            const uint32_t rt_lim = (cur.rt_count >= 1u && cur.rt_count <= 8u) ? cur.rt_count : 1u;
            if (!per_target && (regs_[kM3dBlendEnable0] & 1u) == 0u && rt_lim == 1u) {
                bl_cache_blend_bits_ = 0u;
            } else {
                const uint32_t common_blend =
                    (!per_target && (regs_[kM3dBlendEnable0] & 1u) != 0)
                        ? tegra::PackRtBlend(true, regs_[kM3dBlendBase + 0], regs_[kM3dBlendBase + 1],
                                             regs_[kM3dBlendBase + 2], regs_[kM3dBlendBase + 3],
                                             regs_[kM3dBlendBase + 4], regs_[kM3dBlendBase + 5], regs_[kM3dBlendBase + 7])
                        : 0u;
                for (uint32_t r = 0; r < rt_lim; ++r) {
                    const bool en = (regs_[kM3dBlendEnable0 + r] & 1u) != 0;
                    if (!en) {
                        new_rt_blend[r] = 0u;
                    } else if (per_target) {
                        const uint32_t b = kM3dBlendPerTarget0 + r * 8u;
                        new_rt_blend[r] = tegra::PackRtBlend(true, regs_[b + 0], regs_[b + 1], regs_[b + 2], regs_[b + 3],
                                                             regs_[b + 4], regs_[b + 5], regs_[b + 6]);
                    } else {
                        new_rt_blend[r] = common_blend
                                              ? common_blend
                                              : tegra::PackRtBlend(true, regs_[kM3dBlendBase + 0], regs_[kM3dBlendBase + 1],
                                                                   regs_[kM3dBlendBase + 2], regs_[kM3dBlendBase + 3],
                                                                   regs_[kM3dBlendBase + 4], regs_[kM3dBlendBase + 5],
                                                                   regs_[kM3dBlendBase + 7]);
                    }
                }
                const uint32_t b0 = new_rt_blend[0];
                bl_cache_blend_bits_ = (b0 & 1u)
                                           ? ((((b0 >> 1) & 0xFu) << 12) | (((b0 >> 6) & 0xFu) << 16) |
                                              (((b0 >> 11) & 7u) << 20) | (((b0 >> 14) & 0xFu) << 23) |
                                              (((b0 >> 19) & 0xFu) << 27))
                                           : 0u;
            }
            if (std::memcmp(ds_cache_.rt_blend, new_rt_blend, sizeof(new_rt_blend)) != 0) {
                std::memcpy(ds_cache_.rt_blend, new_rt_blend, sizeof(new_rt_blend));
                ds_state_dirty_ = true;
            }
            if (std::memcmp(ds_cache_.blend_const, &regs_[kM3dBlendColorR], sizeof(ds_cache_.blend_const)) != 0) {
                std::memcpy(ds_cache_.blend_const, &regs_[kM3dBlendColorR], sizeof(ds_cache_.blend_const));
                ds_state_dirty_ = true;
                dyn_changed = true;
            }
            jit_ctx_.state_dirty_mask &= ~kDirtyBlend;
        }

        if ((dirty & kDirtyStencil) != 0u) {
            const bool zeta_en = (regs_[tegra::kM3dZetaEnable] & 1u) != 0;
            const bool stencil_en = zeta_en && ((regs_[tegra::kM3dStencilEnable] & 1u) != 0);
            const bool stencil_two = (regs_[tegra::kM3dStencilTwoSideEnable] & 1u) != 0;
            const uint32_t geom_clip = (regs_[tegra::kM3dViewportClipControl] >> 11) & 7u;
            const bool depth_clamp_en = (geom_clip != 1u && geom_clip != 3u && geom_clip != 5u);
            const bool alpha_to_cov = (regs_[tegra::kM3dAlphaToCoverage] & 1u) != 0;
            const uint32_t flags_key = (stencil_en ? 1u : 0u) | (stencil_two ? 2u : 0u) |
                                       (depth_clamp_en ? 4u : 0u) | (alpha_to_cov ? 8u : 0u);
            const uint32_t* const fops = &regs_[tegra::kM3dStencilFrontOp];
            const uint32_t* const bops = &regs_[tegra::kM3dStencilBackOp];
            if (!st_cache_raw_valid_ || st_cache_raw_[0] != flags_key ||
                (stencil_en &&
                 (std::memcmp(st_cache_raw_ + 1, fops, 16u) != 0 ||
                  (stencil_two && std::memcmp(st_cache_raw_ + 5, bops, 16u) != 0)))) {
                st_cache_raw_[0] = flags_key;
                if (stencil_en) {
                    std::memcpy(st_cache_raw_ + 1, fops, 16u);
                    if (stencil_two) std::memcpy(st_cache_raw_ + 5, bops, 16u);
                }
                st_cache_raw_valid_ = true;
                const uint32_t ns = tegra::PackStencilAndExtraState(
                    stencil_en, stencil_two, fops, bops, depth_clamp_en, alpha_to_cov);
                if (ns != ds_cache_.stencil_state) {
                    ds_cache_.stencil_state = ns;
                    ds_state_dirty_ = true;
                }
            }
            const uint8_t sf_ref = static_cast<uint8_t>(regs_[tegra::kM3dStencilFrontRef] & 0xFFu);
            const uint8_t sf_cmp = static_cast<uint8_t>(regs_[tegra::kM3dStencilFrontFuncMask] & 0xFFu);
            const uint8_t sf_wr = static_cast<uint8_t>(regs_[tegra::kM3dStencilFrontMask] & 0xFFu);
            const uint8_t sb_ref = stencil_two ? static_cast<uint8_t>(regs_[tegra::kM3dStencilBackRef] & 0xFFu) : sf_ref;
            const uint8_t sb_cmp = stencil_two ? static_cast<uint8_t>(regs_[tegra::kM3dStencilBackFuncMask] & 0xFFu) : sf_cmp;
            const uint8_t sb_wr = stencil_two ? static_cast<uint8_t>(regs_[tegra::kM3dStencilBackMask] & 0xFFu) : sf_wr;
            if (ds_cache_.stencil_front_ref != sf_ref || ds_cache_.stencil_front_cmp_mask != sf_cmp ||
                ds_cache_.stencil_front_write_mask != sf_wr || ds_cache_.stencil_back_ref != sb_ref ||
                ds_cache_.stencil_back_cmp_mask != sb_cmp || ds_cache_.stencil_back_write_mask != sb_wr) {
                ds_cache_.stencil_front_ref = sf_ref;
                ds_cache_.stencil_front_cmp_mask = sf_cmp;
                ds_cache_.stencil_front_write_mask = sf_wr;
                ds_cache_.stencil_back_ref = sb_ref;
                ds_cache_.stencil_back_cmp_mask = sb_cmp;
                ds_cache_.stencil_back_write_mask = sb_wr;
                ds_state_dirty_ = true;
                dyn_changed = true;
            }
            jit_ctx_.state_dirty_mask &= ~kDirtyStencil;
        }

        if ((dirty & kDirtyRaster) != 0u) {
            const bool zeta_en = (regs_[tegra::kM3dZetaEnable] & 1u) != 0;
            const uint32_t vk_cmp = tegra::PackCompareOp(regs_[kM3dDepthTestFunc], 3u);
            uint32_t cull_bits = 0u;
            if ((regs_[kM3dCullFaceEnable] & 1u) != 0) {
                const uint32_t cf = regs_[kM3dCullFace];
                if (cf == 0x0404u) cull_bits = 1u;      // FRONT
                else if (cf == 0x0408u) cull_bits = 3u; // FRONT_AND_BACK
                else cull_bits = 2u;                    // BACK (0x0405 or default)
            }
            const bool flip_y = ((regs_[kM3dWindowOrigin] >> 4) & 1u) != 0u;
            const uint32_t y_negate_bit = (regs_[kM3dWindowOrigin] & 1u);
            uint32_t ff_bit = (regs_[kM3dFrontFace] == 0x0900u) ? 1u : 0u;
            if (flip_y) ff_bit ^= 1u;
            const uint32_t z01_bit = (regs_[kM3dDepthMode] & 1u);
            static bool s_logged_z01 = false;
            if (z01_bit != 0 && !s_logged_z01) {
                s_logged_z01 = true;
                platform::Log("stage1: guest set Maxwell3D depth_mode = ZeroToOne (0x35F=1)");
            }
            raster_cache_flags_ = ((zeta_en && (regs_[kM3dDepthTestEnable] & 1u)) ? (1u << 1) : 0u) |
                                  ((zeta_en && (regs_[kM3dDepthWriteEnable] & 1u)) ? (1u << 2) : 0u) |
                                  ((regs_[kM3dBlendEnable0] & 1u) << 3) |
                                  ((vk_cmp & 7u) << 4) |
                                  (cull_bits << 7) |
                                  (ff_bit << 9) |
                                  (z01_bit << 10) |
                                  (y_negate_bit << 31);
            raster_cache_po_mask_ = static_cast<uint8_t>(
                ((regs_[tegra::kM3dPolygonOffsetPointEnable] & 1u) << 0) |
                ((regs_[tegra::kM3dPolygonOffsetLineEnable] & 1u) << 1) |
                ((regs_[tegra::kM3dPolygonOffsetFillEnable] & 1u) << 2));
            float new_ps = 0.0f, db_units = 0.0f, db_slope = 0.0f, db_clamp = 0.0f;
            std::memcpy(&new_ps, &regs_[kM3dPointSize], sizeof(float));
            std::memcpy(&db_units, &regs_[kM3dDepthBias], 4);
            std::memcpy(&db_slope, &regs_[kM3dSlopeScaleDepthBias], 4);
            std::memcpy(&db_clamp, &regs_[tegra::kM3dDepthBiasClamp], 4);
            const float new_dbc = db_units * 0.5f;
            if (ds_cache_.point_size != new_ps || ds_cache_.depth_bias_const != new_dbc ||
                ds_cache_.depth_bias_clamp != db_clamp || ds_cache_.depth_bias_slope != db_slope) {
                ds_cache_.point_size = new_ps;
                ds_cache_.depth_bias_const = new_dbc;
                ds_cache_.depth_bias_clamp = db_clamp;
                ds_cache_.depth_bias_slope = db_slope;
                ds_state_dirty_ = true;
                dyn_changed = true;
            }
            jit_ctx_.state_dirty_mask &= ~kDirtyRaster;
        }
    }

    if (dyn_changed) {
        if (++ds_cache_.dyn_state_gen == 0u) ds_cache_.dyn_state_gen = 1u;
        ds_state_dirty_ = true;
    }
    if (__builtin_expect(res.is_mesh_draw != last_state_was_mesh_, 0)) {
        last_state_was_mesh_ = res.is_mesh_draw;
        ds_state_dirty_ = true;
    }
    if (__builtin_expect(ds_state_dirty_ || cur_draw_state_ == nullptr, 0)) {
        DrawRenderState* st = draw_arenas_.AllocState();
        *st = ds_cache_;
        if (__builtin_expect(res.is_mesh_draw, 0)) {
            st->vb_instanced_mask = 0u;
            st->vi_type_key = 0ull;
            st->vi_gen = 0u;
        }
        cur_draw_state_ = st;
        ds_state_dirty_ = false;
    }
    res.state = cur_draw_state_;

    if (indexed) {
        res.ib_gpu_va = (static_cast<uint64_t>(regs_[kM3dIndexAddrHi] & 0xFFu) << 32) | regs_[kM3dIndexAddrLo];
        res.ib_format = regs_[kM3dIndexFormat] & 3u;
        res.ib_first = (indirect_gva != 0 && vertex_count == 0u) ? 0u : regs_[kM3dIndexFirst];
        res.base_vertex = (indirect_gva != 0 && vertex_count == 0u) ? 0 : static_cast<int32_t>(regs_[kM3dGlobalBaseVertex]);
        if (indirect_gva != 0 && res.base_vertex == 0 && pending_indirect_bv_hint_ > 0) {
            res.base_vertex = pending_indirect_bv_hint_;
        }
        if (indirect_gva != 0 && res.ib_gpu_va != 0) {
            const uint64_t ilim = (static_cast<uint64_t>(regs_[0x5F4u] & 0xFFu) << 32) | regs_[0x5F5u];
            if (ilim >= res.ib_gpu_va && (ilim - res.ib_gpu_va + 1ull) <= 64ull * 1024 * 1024) {
                res.ib_limit_bytes = static_cast<uint32_t>(ilim - res.ib_gpu_va + 1ull);
            } else if (ilim == 0ull) {
                const uint64_t isz =
                    (static_cast<uint64_t>(regs_[kAmpereIbSizeHi] & 0xFFu) << 32) | regs_[kAmpereIbSizeLo];
                if (isz > 0ull && isz <= 64ull * 1024 * 1024) {
                    res.ib_limit_bytes = static_cast<uint32_t>(isz);
                }
            }
        }
    }

    DrawPacket pkt{};
    pkt.pass_index = cur.pass_index;
    pkt.pipeline_id = 0;
    pkt.vertex_count = (vertex_count > 0 || indirect_gva != 0) ? vertex_count : 3;
    pkt.instance_count = instance_count > 0 ? instance_count : 1;
    pkt.first_vertex = indexed ? regs_[kM3dIndexFirst] : regs_[kM3dVertexFirst];
    pkt.first_instance = regs_[kM3dGlobalBaseInstance] + cur_instance_idx_;
    pkt.descriptor_offset = static_cast<uint32_t>(draws_.size() * desc_stride_);
    pkt.ubo_size = last_ubo_size_;
    pkt.ubo_gpu_va = last_ubo_gpu_va_;
    pkt.vs_gpu_va = vs_va;
    pkt.fs_gpu_va = fs_va;
    pkt.topology = regs_[kM3dDrawBegin] & 0xFu;

    const uint32_t po_cls = tegra::PolygonOffsetClassForTopology(pkt.topology);
    const uint32_t dbias_bit = (raster_cache_po_mask_ >> po_cls) & 1u;
    pkt.draw_flags = (indexed ? 1u : 0u) | raster_cache_flags_ | (dbias_bit << 11) | bl_cache_blend_bits_;
    if (__builtin_expect(zpass_enabled_ || (!zpass_ever_set_ && zpass_cleared_this_frame_), 0)) {
        if (zpass_seg_start_ == UINT32_MAX) {
            zpass_seg_start_ = static_cast<uint32_t>(draws_.size());
        }
    }
    draws_.push_back(pkt);
    ++cur.draw_count;
    MarkComputeBarrier(6u);
    // Subsequent instances can extend the newest packet. Publish only the
    // preceding full batches, backed by fixed-capacity storage until retirement.
    const uint32_t stable = static_cast<uint32_t>(draws_.size() - 1u);
    if ((stable % kBatchDraws) == 0 && stable >= kBatchDraws && draw_prefix_fn_) {
        draw_prefix_fn_({draws_.data(), draw_resources_.data(), stable, passes_.data(),
                         static_cast<uint32_t>(passes_.size())}, draw_prefix_user_);
    }
}

[[gnu::noinline]] void Stage1FrontEnd::FlushPendingMacro() {
    if (pending_macro_method_ == 0) return;
    const uint32_t m = pending_macro_method_;
    const uint32_t sc = pending_macro_subch_;
    const uint32_t n = pending_macro_count_;
    const uint64_t p1_gva = pending_macro_p1_gva_;
    const bool p1_ind = pending_macro_p1_indirect_;
    pending_macro_method_ = 0;
    pending_macro_count_ = 0;
    pending_macro_p1_gva_ = 0;
    pending_macro_p1_indirect_ = false;
    ExecuteMacroCall(m, pending_macro_buf_, n, sc, p1_gva, p1_ind);
}

void Stage1FrontEnd::QueueMacroWord(uint32_t method, uint32_t value, uint32_t subch, uint64_t param_gva, bool from_indirect) {
    if ((method & 1u) == 0 || (pending_macro_method_ != 0 && subch != pending_macro_subch_)) {
        FlushPendingMacro();
        pending_macro_method_ = method;
        pending_macro_subch_ = subch;
        pending_macro_p1_gva_ = 0;
        pending_macro_p1_indirect_ = false;
    }
    if (pending_macro_method_ != 0 && pending_macro_count_ < 4096u) {
        if ((pending_macro_count_ == 1u || (pending_macro_count_ == 0u && from_indirect)) && param_gva != 0) {
            pending_macro_p1_gva_ = param_gva;
            pending_macro_p1_indirect_ = from_indirect;
        }
        pending_macro_buf_[pending_macro_count_++] = value;
    }
}

void Stage1FrontEnd::QueueMacroWords(uint32_t method, const uint32_t* values, size_t count, uint32_t subch, uint64_t param_gva, bool from_indirect) {
    if ((method & 1u) == 0 || (pending_macro_method_ != 0 && subch != pending_macro_subch_)) {
        FlushPendingMacro();
        pending_macro_method_ = method;
        pending_macro_subch_ = subch;
        pending_macro_p1_gva_ = 0;
        pending_macro_p1_indirect_ = false;
    }
    if (pending_macro_method_ != 0 && count > 0) {
        if (pending_macro_count_ == 1u && param_gva != 0) {
            pending_macro_p1_gva_ = param_gva;
            pending_macro_p1_indirect_ = from_indirect;
        }
        const size_t avail = pending_macro_count_ < 4096u ? (4096u - pending_macro_count_) : 0u;
        const size_t take = count < avail ? count : avail;
        if (take > 0) {
            std::memcpy(pending_macro_buf_ + pending_macro_count_, values, take * sizeof(uint32_t));
            pending_macro_count_ += static_cast<uint32_t>(take);
        }
    }
}

void Stage1FrontEnd::EnqueueComputeQmd(const uint32_t qmd[64], bool force_barrier) {
    if (ubo_ring_ == nullptr || gpu_va_fn_ == nullptr) return;
    channels_[cur_channel_].producer_mask |= kProdGpuSsboWrite;
    const uint64_t tp_q0 = prof_frame_ ? platform::NowNs() : 0ull;
    struct QmdProfGuard {
        Stage1FrontEnd* s; uint64_t t0;
        ~QmdProfGuard() { if (t0 != 0ull) { s->prof_qmd_ns_ += platform::NowNs() - t0; ++s->prof_qmd_cnt_; } }
    } qmd_prof{this, tp_q0};
    const bool maxwell_comp = IsMaxwellCompute();
    // Build directly in the frame arena. The resolver owns the large binding
    // arrays, so copying them from the parser stack just copies zeros.
    std::optional<ComputeDispatchPacket> overflow;
    const bool have_slot = computes_.size() < 2048u;
    auto& cpkt = have_slot ? computes_.emplace_back() : overflow.emplace();
    // Ampere QMD V03_00 (clc6c0qmd.h): only data-cache invalidates (qmd[5] bits 29:28 =
    // INVALIDATE_SHADER_DATA_CACHE | INVALIDATE_TEXTURE_DATA_CACHE) or a non-zero QMD
    // DEPENDENCE_COUNTER (qmd[4] bits 29:14) indicate an embedded pre-launch barrier.
    // qmd[11] bits 17:16 is CWD_MEMBAR_TYPE (post-completion L1->L2 flush set on every QMD)
    // and qmd[5] bits 31:30 are I-cache / C-cache invalidates — neither is a compute RAW barrier.
    const bool qmd_emb_bar =
        !maxwell_comp &&
        (((qmd[5] & 0x30000000u) != 0u) || (((qmd[4] >> 14) & 0xFFFFu) != 0u));
    const bool has_bar = compute_barrier_pending_ || force_barrier || qmd_emb_bar;
    cpkt.barrier_flags = kCsBarrierTracked | (has_bar ? kCsBarrierBefore : 0u);
    if (__builtin_expect(prof_frame_, 0)) {
        if (has_bar) {
            const uint8_t r = compute_barrier_pending_ ? compute_barrier_reason_ : 8u;
            ++prof_csbar_cnt_[r < 9u ? r : 9u];
        } else {
            ++prof_csbar_cnt_[9u]; // elided
        }
    }
    cpkt.is_maxwell_sass = maxwell_comp;
    cpkt.tex_cb_slot = static_cast<uint8_t>(compute_tex_cb_index_ & 0x1Fu);
    if ((qmd[12] & 0xFFFF0000u) == 0x7E740000u) {
        cpkt.indirect_gpu_va = comp_ind_gvas_[qmd[12] & 63u];
        cpkt.grid[0] = 1u;
        cpkt.grid[1] = 1u;
        cpkt.grid[2] = 1u;
    } else if (maxwell_comp) {
        cpkt.grid[0] = qmd[12] & 0x7FFFFFFFu;
        cpkt.grid[1] = qmd[13] & 0xFFFFu;
        cpkt.grid[2] = qmd[13] >> 16;
    } else {
        cpkt.grid[0] = qmd[12];
        cpkt.grid[1] = qmd[13] & 0xFFFFu;
        cpkt.grid[2] = qmd[14] & 0xFFFFu;
    }
    cpkt.shared_mem = qmd[17] & 0x3FFFFu;
    cpkt.block[0] = qmd[18] >> 16;
    cpkt.block[1] = qmd[19] & 0xFFFFu;
    cpkt.block[2] = qmd[19] >> 16;
    cpkt.cbuf_mask = qmd[20] & 0xFFu;
    if (maxwell_comp) {
        cpkt.qmd_major = 1u;
        cpkt.local_mem = (qmd[45] & 0xFFFFFu) + (qmd[46] & 0xFFFFFu) + (qmd[47] & 0xFFFFFu);
        const uint64_t code_loc =
            (static_cast<uint64_t>(compute_regs_[kM3dProgramRegionHi] & 0xFFu) << 32) |
            compute_regs_[kM3dProgramRegionLo];
        cpkt.code_va = (code_loc >= 0x100000ull) ? (code_loc + static_cast<uint64_t>(qmd[8])) : 0ull;
    } else {
        cpkt.qmd_major = static_cast<uint8_t>((qmd[18] >> 4) & 0xFu);
        cpkt.local_mem = (qmd[23] & 0xFFFFFFu) + (qmd[50] & 0xFFFFFFu);
        cpkt.code_va = (static_cast<uint64_t>(qmd[49] & 0x1FFFFu) << 32) | qmd[48];
    }
    if (cpkt.code_va >= 0x100000ull && cpkt.grid[0] > 0 && cpkt.grid[1] > 0 && cpkt.grid[2] > 0 &&
        cpkt.grid[0] <= 65535u && cpkt.grid[1] <= 65535u && cpkt.grid[2] <= 65535u &&
        cpkt.block[0] > 0 && cpkt.block[1] > 0 && cpkt.block[2] > 0) {
        for (uint32_t sl = 0; sl < 8u; ++sl) {
            if ((cpkt.cbuf_mask & (1u << sl)) == 0) continue;
            uint64_t gva = 0;
            uint32_t sz = 0;
            if (maxwell_comp) {
                const uint32_t hi = qmd[30 + sl * 2];
                gva = (static_cast<uint64_t>(hi & 0xFFu) << 32) | qmd[29 + sl * 2];
                sz = (hi >> 15) & 0x1FFFFu;
            } else {
                const uint32_t hi = qmd[33 + sl * 2];
                gva = (static_cast<uint64_t>(hi & 0xFFu) << 32) | qmd[32 + sl * 2];
                sz = ((hi >> 19) & 0x1FFFu) << 4;
            }
            if (sz == 0) sz = 256u;
            if (sz > 65536u) sz = 65536u;
            cpkt.guest_cbuf_va[sl] = gva;
            uint64_t hva = 0;
            if (LookupCbufFrameCache(gva, sz, &hva)) {
                cpkt.cbuf_gpu_va[sl] = hva;
                cpkt.cbuf_size[sl] = sz;
            } else if (SnapshotGuestCbuf(gva, sz, &hva)) {
                cpkt.cbuf_gpu_va[sl] = hva;
                cpkt.cbuf_size[sl] = sz;
                StoreCbufFrameCache(gva, hva, sz);
            }
        }
        const uint64_t ctic = (static_cast<uint64_t>(compute_regs_[kM3dTicPoolHi] & 0xFFu) << 32) |
                              compute_regs_[kM3dTicPoolLo];
        const uint64_t ctsc = (static_cast<uint64_t>(compute_regs_[kM3dTscPoolHi] & 0xFFu) << 32) |
                              compute_regs_[kM3dTscPoolLo];
        cpkt.tic_pool_va = (ctic >= 0x100000ull) ? ctic : tic_pool_va_;
        cpkt.tsc_pool_va = (ctsc >= 0x100000ull) ? ctsc : tsc_pool_va_;
        cpkt.before_pass_index = CurrentBeforePassIndex();
        compute_barrier_pending_ = false;
        if (!passes_.empty() && cpkt.before_pass_index == passes_.size()) {
            current_rt_set_hash_ = 0; // force pass boundary so mid-pass compute runs before subsequent draws
        }
        ++stats_.dispatches;
    } else if (have_slot) {
        // Empty launches can still carry completion reports below.
        computes_.pop_back();
    }
    if (!maxwell_comp) {
        static constexpr uint32_t kRelSlots[3] = {24u, 28u, 52u};
        bool released_any = false;
        for (uint32_t base : kRelSlots) {
            const uint32_t fl = qmd[base + 1u];
            if ((fl & (1u << 23)) == 0) continue;
            if ((fl & (1u << 29)) != 0) continue; // 64-bit payload unsupported
            const uint32_t sz_code = fl >> 30;
            if (sz_code > 1u) continue;
            const uint64_t dst = (static_cast<uint64_t>(fl & 0xFFu) << 32) | qmd[base];
            uint32_t pay = qmd[base + 2u];
            const bool four_w = (sz_code == 0u);
            if ((fl & (1u << 26)) != 0u) {
                uint32_t cur = 0;
                if (SemaphoreWord(dst, &cur)) {
                    const uint32_t op = (fl >> 20) & 7u;
                    const bool is_s = ((fl >> 24) & 1u) != 0;
                    switch (op) {
                    case 0: pay = cur + pay; break;
                    case 1: pay = is_s ? static_cast<uint32_t>(static_cast<int32_t>(cur) < static_cast<int32_t>(pay) ? cur : pay)
                                       : (cur < pay ? cur : pay); break;
                    case 2: pay = is_s ? static_cast<uint32_t>(static_cast<int32_t>(cur) > static_cast<int32_t>(pay) ? cur : pay)
                                       : (cur > pay ? cur : pay); break;
                    case 3: pay = (cur >= pay) ? 0u : (cur + 1u); break;
                    case 4: pay = (cur == 0u || cur > pay) ? pay : (cur - 1u); break;
                    case 5: pay = cur & pay; break;
                    case 6: pay = cur | pay; break;
                    default: pay = cur ^ pay; break;
                    }
                }
            } else if (!four_w && (fl & (1u << 19)) != 0u) {
                uint32_t cur = 0;
                if (SemaphoreWord(dst, &cur) && cur > pay) pay = cur;
            }
            ReleaseSemaphore(dst, pay, four_w);
            released_any = true;
        }
        if (released_any) {
            // QMD completion semaphore releases notify the CPU/ring without stalling subsequent SKED dispatches.
        }
    }
}

void Stage1FrontEnd::SignalComputeQmd(uint64_t qmd_addr, uint32_t arg) {
    if (qmd_addr < 0x100000ull || gpu_va_fn_ == nullptr) return;
    struct Pending { uint64_t addr; uint32_t action; uint32_t count; };
    Pending pending[256]{};
    uint32_t pcount = 1u;
    pending[0] = {qmd_addr, arg & 15u, ((arg >> 14) & 0x3FFu) + 1u};

    auto find_or_alloc = [&](uint64_t a) -> QmdSchedEntry* {
        if (qmd_sched_used_ >= 3072u) {
            // Reclaim completed entries with no deferred decrements
            uint32_t live = 0;
            for (uint32_t k = 0; k < 4096u; ++k) {
                if (qmd_sched_[k].addr != 0) {
                    if (qmd_sched_[k].completed && qmd_sched_[k].deferred == 0) {
                        qmd_sched_[k] = {};
                    } else {
                        ++live;
                    }
                }
            }
            qmd_sched_used_ = live;
        }
        const uint32_t h = static_cast<uint32_t>(((a >> 8) * 2654435761ull) & 4095u);
        uint32_t free_s = UINT32_MAX;
        for (uint32_t p = 0; p < 64u; ++p) {
            const uint32_t s = (h + p) & 4095u;
            if (qmd_sched_[s].addr == a) return &qmd_sched_[s];
            if (qmd_sched_[s].addr == 0 && free_s == UINT32_MAX) free_s = s;
        }
        if (free_s != UINT32_MAX) {
            qmd_sched_[free_s] = {};
            qmd_sched_[free_s].addr = a;
            ++qmd_sched_used_;
            return &qmd_sched_[free_s];
        }
        return nullptr;
    };

    for (uint32_t i = 0; i < pcount; ++i) {
        const Pending req = pending[i];
        if (req.addr < 0x100000ull) continue;
        if (req.action == 0u || req.action == 1u) continue;
        QmdSchedEntry* st = find_or_alloc(req.addr);
        if (st == nullptr) continue;

        uint32_t qmd[64]{};
        if (req.action == 3u || req.action == 2u) {
            if (req.action == 3u || !st->loaded || st->completed) {
                const uint8_t* src = gpu_va_fn_(req.addr, gpu_va_user_);
                if (!src) continue;
                std::memcpy(qmd, src, sizeof(qmd));
                const int32_t init_deps = static_cast<int32_t>((qmd[4] >> 14) & 0xFFFFu);
                st->waited_on_dep = (init_deps > 0);
                st->deps = init_deps + st->deferred;
                st->deferred = 0;
                st->loaded = true;
                st->completed = false;
            }
            st->scheduled = true;
        } else if (req.action == 7u || req.action == 12u) {
            const int32_t delta = (req.action == 7u) ? -static_cast<int32_t>(req.count)
                                                     : static_cast<int32_t>(req.count);
            if (req.action == 7u) st->waited_on_dep = true;
            if (!st->loaded || st->completed) {
                st->deferred += delta;
                continue;
            }
            st->deps += delta;
        } else {
            continue;
        }

        if (!st->loaded || !st->scheduled || st->completed || st->deps > 0) continue;
        if (st->deps < 0) { st->deps = 0; }
        const uint8_t* src = gpu_va_fn_(req.addr, gpu_va_user_);
        if (!src) continue;
        std::memcpy(qmd, src, sizeof(qmd));
        st->completed = true;
        const bool dep_bar = (i > 0u) || st->waited_on_dep;
        EnqueueComputeQmd(qmd, dep_bar);
        if ((qmd[16] & 1u) != 0u && pcount < 256u) {
            const uint32_t da = (qmd[16] >> 1) & 7u;
            if (da == 4u || da == 3u || da == 1u) {
                const uint64_t dep_addr = static_cast<uint64_t>(qmd[15]) << 8;
                pending[pcount++] = {dep_addr, da == 4u ? 7u : (da == 3u ? 3u : 2u), 1u};
            }
        }
    }
}

void Stage1FrontEnd::ExecuteMaxwellMme32(uint32_t slot, const uint32_t* params, size_t param_count) {
    if (slot >= 256u || mme_code_ram_.empty()) return;
    const uint32_t start_word = mme_positions_[slot];
    if (start_word >= mme_code_ram_.size()) return;
    ++stats_.macro_calls;

    uint32_t regs[8]{};
    if (param_count > 0u && params != nullptr) regs[1] = params[0];
    size_t next_param = 1u;
    bool carry = false;
    uint32_t meth_addr = 0u;
    uint32_t meth_inc = 0u;
    uint32_t pc = start_word;
    uint32_t delayed_pc = UINT32_MAX;
    uint32_t steps = 0u;
    constexpr uint32_t kMaxSteps = 65536u;

    auto set_reg = [&](uint32_t r, uint32_t v) {
        if ((r & 7u) != 0u) regs[r & 7u] = v;
    };
    auto fetch_param = [&]() -> uint32_t {
        if (next_param < param_count && params != nullptr) return params[next_param++];
        return 0u;
    };
    auto set_meth = [&](uint32_t v) {
        meth_addr = v & 0xFFFu;
        meth_inc = (v >> 12) & 0x3Fu;
    };
    auto send_val = [&](uint32_t v) {
        const uint32_t m = meth_addr;
        meth_addr = (meth_addr + meth_inc) & 0xFFFu;
        if (m < kNumRegs && !shadow_active_ && !method_needs_action_[m]) {
            regs_[m] = v;
            jit_ctx_.state_dirty_mask |= reg_dirty_bits_[m];
        } else {
            WriteMethod(m, v, 0u);
        }
    };
    auto process_res = [&](uint32_t rop, uint32_t dst, uint32_t result) {
        switch (rop) {
        case 0u: set_reg(dst, fetch_param()); break;                                  // IgnoreAndFetch
        case 1u: set_reg(dst, result); break;                                         // Move
        case 2u: set_reg(dst, result); set_meth(result); break;                       // MoveAndSetMethod
        case 3u: set_reg(dst, fetch_param()); send_val(result); break;                // FetchAndSend
        case 4u: set_reg(dst, result); send_val(result); break;                       // MoveAndSend
        case 5u: set_reg(dst, fetch_param()); set_meth(result); break;                // FetchAndSetMethod
        case 6u: set_reg(dst, result); set_meth(result); send_val(fetch_param()); break; // MoveAndSetMethodFetchAndSend
        case 7u: set_reg(dst, result); set_meth(result); send_val((result >> 12) & 0x3Fu); break; // MoveAndSetMethodSend
        default: break;
        }
    };
    auto step = [&](auto& self, bool is_delay) -> bool {
        if (++steps > kMaxSteps || pc >= mme_code_ram_.size()) return false;
        const uint32_t base_pc = pc;
        const uint32_t raw = mme_code_ram_[pc++];
        if (delayed_pc != UINT32_MAX) {
            pc = delayed_pc;
            delayed_pc = UINT32_MAX;
        }
        const uint32_t op = raw & 7u;
        const uint32_t rop = (raw >> 4) & 7u;
        const bool is_exit = ((raw >> 7) & 1u) != 0u;
        const uint32_t dst = (raw >> 8) & 7u;
        const uint32_t sa = regs[(raw >> 11) & 7u];
        const uint32_t sb = regs[(raw >> 14) & 7u];
        const int32_t imm = static_cast<int32_t>(raw) >> 14;
        const uint32_t bf_src = (raw >> 17) & 0x1Fu;
        const uint32_t bf_sz = (raw >> 22) & 0x1Fu;
        const uint32_t bf_dst = (raw >> 27) & 0x1Fu;
        const uint32_t bf_mask = (bf_sz == 0u) ? 0u : ((1u << bf_sz) - 1u);

        switch (op) {
        case 0u: { // ALU
            uint32_t res = 0u;
            switch ((raw >> 17) & 0x1Fu) {
            case 0u: { const uint64_t r = static_cast<uint64_t>(sa) + sb; carry = r > 0xFFFFFFFFull; res = static_cast<uint32_t>(r); break; }
            case 1u: { const uint64_t r = static_cast<uint64_t>(sa) + sb + (carry ? 1ull : 0ull); carry = r > 0xFFFFFFFFull; res = static_cast<uint32_t>(r); break; }
            case 2u: { const uint64_t r = static_cast<uint64_t>(sa) - sb; carry = r < 0x100000000ull; res = static_cast<uint32_t>(r); break; }
            case 3u: { const uint64_t r = static_cast<uint64_t>(sa) - sb - (carry ? 0ull : 1ull); carry = r < 0x100000000ull; res = static_cast<uint32_t>(r); break; }
            case 8u: res = sa ^ sb; break;
            case 9u: res = sa | sb; break;
            case 10u: res = sa & sb; break;
            case 11u: res = sa & ~sb; break;
            case 12u: res = ~(sa & sb); break;
            default: break;
            }
            process_res(rop, dst, res);
            break;
        }
        case 1u: // AddImmediate
            process_res(rop, dst, static_cast<uint32_t>(static_cast<int32_t>(sa) + imm));
            break;
        case 2u: { // ExtractInsert
            const uint32_t ext = (sb >> bf_src) & bf_mask;
            const uint32_t ins = (sa & ~(bf_mask << bf_dst)) | (ext << bf_dst);
            process_res(rop, dst, ins);
            break;
        }
        case 3u: { // ExtractShiftLeftImmediate
            const uint32_t res = ((sb >> (sa & 31u)) & bf_mask) << bf_dst;
            process_res(rop, dst, res);
            break;
        }
        case 4u: { // ExtractShiftLeftRegister
            const uint32_t res = ((sb >> bf_src) & bf_mask) << (sa & 31u);
            process_res(rop, dst, res);
            break;
        }
        case 5u: { // Read
            const uint32_t rm = static_cast<uint32_t>(static_cast<int32_t>(sa) + imm);
            const uint32_t rv = (rm < kNumRegs) ? regs_[rm] : 0u;
            process_res(rop, dst, rv);
            break;
        }
        case 7u: { // Branch
            const bool cond_nz = ((raw >> 4) & 1u) != 0u;
            const bool annul = ((raw >> 5) & 1u) != 0u;
            const bool taken = cond_nz ? (sa != 0u) : (sa == 0u);
            if (taken) {
                const uint32_t target = static_cast<uint32_t>(static_cast<int32_t>(base_pc) + imm);
                if (annul) {
                    pc = target;
                    return true;
                }
                delayed_pc = target;
                return self(self, true);
            }
            break;
        }
        default:
            break;
        }
        if (is_exit && !is_delay) {
            (void)self(self, true);
            return false;
        }
        return true;
    };
    while (step(step, false)) {}
}

#ifndef MARIACHII_PUBLIC_BUILD
[[gnu::noinline]] static void ObserveMacro(uint32_t method, size_t param_count, uint32_t subch) {
    bool hot_ok = false;
    bool hot_handled = false;
    MARIACHII_HOT_CALL_GUARDED(hot::HotSlot::Stage1Prep, hot::HotStage1Ops,
                               hot::HotReaderId::Stage1GpuThread, on_mme64_macro,
                               hot_ok, hot_handled, method,
                               static_cast<uint32_t>(param_count), subch);
    (void)hot_ok;
    (void)hot_handled;
}
#endif

bool Stage1FrontEnd::ExecuteIndirectMacro(uint32_t slot, const uint32_t* params,
                                                             size_t param_count, uint64_t param1_gva) {
    if (param1_gva == 0 || slot >= 256u || (param_count != 6u && param_count != 5u) ||
        (regs_[kM3dMeshControl] & 1u) != 0u) return false;
    const uint8_t kind = mme_indirect_kind_[slot];
    if (kind == 2u || kind == 1u) {
        const auto fs = mme64_jit_.GetFastSlot(slot);
        if (__builtin_expect(fs.fn != nullptr, 1)) {
            ++stats_.macro_calls;
            const size_t draws_before = draws_.size();
            const uint32_t cb_pos0 = regs_[kM3dCbPos];
            const int16_t bvd = mme_indirect_bv_delta_[slot];
            const int16_t bid = mme_indirect_bi_delta_[slot];
            uint32_t hle_bank = 0u;
            if (bvd >= 0 || bid >= 0) {
                const uint64_t cb_va = (static_cast<uint64_t>(regs_[kM3dCbAddrHi]) << 32) | regs_[kM3dCbAddrLo];
                if ((cbuf_bound_mask_[0] & (1u << last_hle_cb_bank_)) != 0u &&
                    bound_cbuf_va_[0][last_hle_cb_bank_] == cb_va) {
                    hle_bank = last_hle_cb_bank_;
                } else if ((cbuf_bound_mask_[0] & 1u) != 0u && bound_cbuf_va_[0][0] == cb_va) {
                    hle_bank = 0u;
                    last_hle_cb_va_ = cb_va;
                    last_hle_cb_bank_ = 0u;
                } else {
                    uint32_t bm = cbuf_bound_mask_[0] & ~1u;
                    while (bm != 0) {
                        const uint32_t b = static_cast<uint32_t>(__builtin_ctz(bm));
                        bm &= bm - 1u;
                        if (bound_cbuf_va_[0][b] == cb_va) {
                            hle_bank = b;
                            last_hle_cb_va_ = cb_va;
                            last_hle_cb_bank_ = b;
                            break;
                        }
                    }
                }
            }
            pending_hle_cb_bank_ = hle_bank;
            pending_hle_bv_off_ = (bvd >= 0) ? (cb_pos0 + static_cast<uint32_t>(bvd)) : UINT32_MAX;
            pending_hle_bi_off_ = (bid >= 0) ? (cb_pos0 + static_cast<uint32_t>(bid)) : UINT32_MAX;
            pending_indirect_bv_hint_ =
                (kind == 2u && param_count >= 5u && params[4] > 0u && params[4] < 0x1000000u)
                    ? static_cast<int32_t>(params[4])
                    : 0;
            pending_indirect_gva_ = param1_gva;
            pending_indirect_kind_ = kind;
            uint32_t p_synth[6]{};
            const uint32_t* eff_p = params;
            const bool bad_indirect_params =
                params[1] == 0u || params[1] > 0x1000000u ||
                params[2] == 0u || params[2] > 0x100000u ||
                (param_count >= 4u && params[3] > 0x1000000u) ||
                (param_count >= 5u && params[4] > 0x1000000u) ||
                (param_count >= 6u && params[5] > 0x100000u);
            if (bad_indirect_params) {
                p_synth[0] = params[0];
                p_synth[1] = (params[1] > 0u && params[1] <= 0x1000000u) ? params[1] : 3u;
                p_synth[2] = (params[2] > 0u && params[2] <= 0x100000u) ? params[2] : 1u;
                p_synth[3] = (param_count >= 4u && params[3] <= 0x1000000u) ? params[3] : 0u;
                p_synth[4] = (param_count >= 5u && params[4] <= 0x1000000u) ? params[4] : 0u;
                p_synth[5] = (param_count >= 6u && params[5] <= 0x100000u) ? params[5] : 0u;
                eff_p = p_synth;
            }
            jit_ctx_.params = eff_p;
            jit_ctx_.param_count = param_count;
            if (fs.cf_mask != 0u) {
                if (fs.cf_mask & Mme64Jit::kCfBudget) jit_ctx_.step_budget = 4096;
                if (fs.cf_mask & Mme64Jit::kCfEnd) jit_ctx_.end_next = 0;
                if (fs.cf_mask & Mme64Jit::kCfStopped) jit_ctx_.stopped = 0;
                if (fs.cf_mask & Mme64Jit::kCfLoop) jit_ctx_.loop_count = 0;
            }
            fs.fn(&jit_ctx_);
            if (__builtin_expect(draws_.size() == draws_before, 0)) {
                regs_[kM3dDrawBegin] = params[0];
                cur_instance_idx_ = 0;
                cur_draw_subsequent_ = false;
                EmitDrawPacket(0u, 1u, kind == 2u, param1_gva);
            }
            pending_indirect_gva_ = 0;
            pending_indirect_kind_ = 0;
            pending_indirect_bv_hint_ = 0;
            pending_hle_cb_bank_ = 0;
            pending_hle_bv_off_ = UINT32_MAX;
            pending_hle_bi_off_ = UINT32_MAX;
            return true;
        }
    }
    return false;
}

[[gnu::always_inline]] inline void Stage1FrontEnd::ExecuteMacroCall(uint32_t method, const uint32_t* params, size_t param_count,
                                            uint32_t subch, uint64_t param1_gva, bool param1_indirect) {
    if (method < kM3dMacroBase || (method & 1u) != 0) return;
#ifndef MARIACHII_PUBLIC_BUILD
    if (__builtin_expect(stage1_hot_active_, 0))
        ObserveMacro(method, param_count, subch);
#endif
    // Keep both compiled variants local. Compilation, indirect probes and the
    // interpreter stay outside the ordinary packet loop.
    if (subch == 0u && !IsMaxwell3D() && !mme_dirty_ && !prof_frame_) {
        const uint32_t slot = (method - kM3dMacroBase) >> 1;
        const bool shadow = shadow_ram_special_ ||
            (shadow_dirty_cnt_ && (shadow_saved_blk_mask_ & mme64_jit_.SlotWrittenBlkMask(slot)));
        if (!param1_indirect) {
            const auto fs = shadow ? mme64_jit_.CachedShadowSlot(slot) : mme64_jit_.GetFastSlot(slot);
            if (__builtin_expect(fs.fn != nullptr, 1)) {
                ++stats_.macro_calls;
                jit_ctx_.params = params;
                jit_ctx_.param_count = param_count;
                if (fs.cf_mask != 0u) {
                    if (fs.cf_mask & Mme64Jit::kCfBudget) jit_ctx_.step_budget = 4096;
                    if (fs.cf_mask & Mme64Jit::kCfEnd) jit_ctx_.end_next = 0;
                    if (fs.cf_mask & Mme64Jit::kCfStopped) jit_ctx_.stopped = 0;
                    if (fs.cf_mask & Mme64Jit::kCfLoop) jit_ctx_.loop_count = 0;
                }
                fs.fn(&jit_ctx_);
                if (__builtin_expect(pending_fifo_indirect_gva_ != 0ull, 0)) pending_fifo_indirect_gva_ = 0;
                return;
            }
        } else if (!shadow && ExecuteIndirectMacro(slot, params, param_count, param1_gva)) {
            return;
        }
    } else if (subch == 1u && !param1_indirect && !prof_frame_) {
        const bool own_bank = channels_[cur_channel_].compute_uploaded;
        if (own_bank ? !compute_mme_dirty_ : !compute_on3d_dirty_) {
            const uint32_t slot = (method - kM3dMacroBase) >> 1;
            Mme64Jit& bank_jit = own_bank ? compute_mme64_jit_ : compute_on3d_mme64_jit_;
            if (Mme64JitFn jit_fn = bank_jit.GetSlot(slot)) {
                ++stats_.macro_calls;
                compute_jit_ctx_.params = params;
                compute_jit_ctx_.param_count = param_count;
                if (bank_jit.SlotHasCf(slot)) {
                    compute_jit_ctx_.end_next = 0;
                    compute_jit_ctx_.loop_count = 0;
                    compute_jit_ctx_.branch_taken = 0;
                    compute_jit_ctx_.stopped = 0;
                    compute_jit_ctx_.branch_cancels_end = 0;
                    compute_jit_ctx_.step_budget = 4096;
                }
                jit_fn(&compute_jit_ctx_);
                return;
            }
        }
    }
    ExecuteMacroSlow(method, params, param_count, subch, param1_gva, param1_indirect);
}

[[gnu::noinline]] void Stage1FrontEnd::ExecuteMacroSlow(uint32_t method, const uint32_t* params, size_t param_count,
                                     uint32_t subch, uint64_t param1_gva, bool param1_indirect) {
    if (subch == 0u && IsMaxwell3D()) {
        ExecuteMaxwellMme32((method - kM3dMacroBase) >> 1, params, param_count);
        return;
    }
    // Fast shadow-RAM-aware JIT path (covers TRACK dirty, PASSTHROUGH, and REPLAY via fast_action swap!).
    if (subch == 0u && !param1_indirect && !mme_dirty_ && !prof_frame_) {
        const uint32_t slot = (method - kM3dMacroBase) >> 1;
        const auto fs = mme64_jit_.GetOrCompileShadowFastSlot(slot, mme64_.SharedCode(),
                                                              mme64_.SharedCodeSize(), mme64_.SlotStartPc(slot));
        if (__builtin_expect(fs.fn != nullptr, 1)) {
            ++stats_.macro_calls;
            jit_ctx_.params = params;
            jit_ctx_.param_count = param_count;
            if (fs.cf_mask != 0u) {
                if (fs.cf_mask & Mme64Jit::kCfBudget) jit_ctx_.step_budget = 4096;
                if (fs.cf_mask & Mme64Jit::kCfEnd) jit_ctx_.end_next = 0;
                if (fs.cf_mask & Mme64Jit::kCfStopped) jit_ctx_.stopped = 0;
                if (fs.cf_mask & Mme64Jit::kCfLoop) jit_ctx_.loop_count = 0;
            }
            fs.fn(&jit_ctx_);
            pending_fifo_indirect_gva_ = 0;
            return;
        }
    }
    if (prof_frame_ && shadow_active_) ++prof_shadow_macro_calls_;
    const uint64_t tp_m0 = prof_frame_ ? platform::NowNs() : 0ull;
    const uint32_t tp_slot = ((method - kM3dMacroBase) >> 1) & 255u;
    struct MacroProfGuard {
        Stage1FrontEnd* s; uint64_t t0; uint32_t sl;
        ~MacroProfGuard() {
            if (t0 != 0ull) {
                const uint64_t dt = platform::NowNs() - t0;
                s->prof_macro_ns_ += dt;
                s->prof_macro_slot_ns_[sl] += dt;
                ++s->prof_macro_slot_cnt_[sl];
            }
        }
    } macro_prof{this, tp_m0, tp_slot};
    if (subch == 1u) {
        // A channel that never uploaded compute macros runs its compute calls from the 3D macro bank.
        const bool own_bank = channels_[cur_channel_].compute_uploaded;
        Mme64Interpreter& bank = own_bank ? compute_mme64_ : compute_on3d_mme64_;
        Mme64Jit& bank_jit = own_bank ? compute_mme64_jit_ : compute_on3d_mme64_jit_;
        if (own_bank && compute_mme_dirty_) {
            const uint32_t slots = bank.LoadSharedMacroBank(
                compute_mme_code_ram_.data(), compute_mme_code_ram_.size(), compute_mme_positions_, 256);
            compute_mme_dirty_ = false;
            platform::Log("stage1: Compute MME64 bank loaded (%u active macro slots, %u JIT-compiled)",
                          slots, bank_jit.CompiledSlotCount());
        } else if (!own_bank && compute_on3d_dirty_) {
            bank.LoadSharedMacroBank(mme_code_ram_.data(), mme_code_ram_.size(), mme_positions_, 256);
            compute_on3d_dirty_ = false;
        }
        ++stats_.macro_calls;
        const uint32_t slot = (method - kM3dMacroBase) >> 1;
        uint32_t comp_synth[3]{};
        const uint32_t* eff_params = params;
        if (param1_indirect && param1_gva != 0 && param_count == 3u) {
            const uint32_t cs_idx = comp_ind_next_++ & 63u;
            comp_ind_gvas_[cs_idx] = param1_gva;
            comp_synth[0] = 0x7E740000u | cs_idx;
            comp_synth[1] = params[1] ? params[1] : 1u;
            comp_synth[2] = params[2] ? params[2] : 1u;
            eff_params = comp_synth;
        }
        if (Mme64JitFn jit_fn = bank_jit.GetSlot(slot)) {
            compute_jit_ctx_.params = eff_params;
            compute_jit_ctx_.param_count = param_count;
            if (bank_jit.SlotHasCf(slot)) {
                compute_jit_ctx_.end_next = 0;
                compute_jit_ctx_.loop_count = 0;
                compute_jit_ctx_.branch_taken = 0;
                compute_jit_ctx_.stopped = 0;
                compute_jit_ctx_.branch_cancels_end = 0;
                compute_jit_ctx_.step_budget = 4096;
            }
            jit_fn(&compute_jit_ctx_);
            return;
        }
        if (bank.HasMacro(slot)) {
            bank.Execute(slot, eff_params, param_count, compute_jit_ctx_.read_fn, compute_jit_ctx_.emit_fn, this,
                                   compute_regs_, compute_method_needs_action_, 0x800u);
        }
        return;
    }
    if (mme_dirty_ && !mme_code_ram_.empty()) {
        uint64_t h = 14695981039346656037ull;
        for (uint32_t w : mme_code_ram_) { h ^= w; h *= 1099511628211ull; }
        for (uint32_t p : mme_positions_) { h ^= p; h *= 1099511628211ull; }
        mme_dirty_ = false;
        if (h == 0ull) h = 1ull;
        if (h != last_mme_bank_hash_) {
            last_mme_bank_hash_ = h;
            const uint32_t slots = mme64_.LoadSharedMacroBank(
                mme_code_ram_.data(), mme_code_ram_.size(), mme_positions_, 256);
            std::memset(mme_indirect_kind_, 0, sizeof(mme_indirect_kind_));
            for (uint32_t i = 0; i < 256u; ++i) {
                mme_indirect_bv_delta_[i] = -1;
                mme_indirect_bi_delta_[i] = -1;
            }
            platform::Log("stage1: MME64 bank loaded (%u active macro slots, %u JIT-compiled, %u linear, %zu bytes)",
                          slots, mme64_jit_.CompiledSlotCount(), mme64_jit_.LinearSlotCount(), mme64_jit_.CodeBytesUsed());
        }
    }
    ++stats_.macro_calls;
    const uint32_t slot = (method - kM3dMacroBase) >> 1;
    auto get_jit_slot = [&](uint32_t s) -> Mme64JitFn {
        return !shadow_active_
                   ? mme64_jit_.GetSlot(s)
                   : mme64_jit_.GetOrCompileShadowSlot(s, mme64_.SharedCode(),
                                                       mme64_.SharedCodeSize(), mme64_.SlotStartPc(s));
    };
    if (prof_frame_ && !shadow_ram_special_ && mme64_jit_.SlotIsLinear(slot)) ++prof_linear_calls_;
    // GPU-indirect mesh draw macro (2 words {count, first} read from GPU-written SSBO)
    if (param1_indirect && param1_gva != 0 && (regs_[kM3dMeshControl] & 1u) != 0u && param_count == 2u) {
        pending_indirect_gva_ = param1_gva;
        pending_indirect_kind_ = 4u; // DrawMeshTasksIndirect
        const uint32_t p_synth[2] = {params[0] ? params[0] : 1u, params[1]};
        const size_t draws_before = draws_.size();
        if (Mme64JitFn jit_fn = get_jit_slot(slot)) {
            jit_ctx_.params = p_synth;
            jit_ctx_.param_count = 2u;
            if (mme64_jit_.SlotHasCf(slot)) {
                jit_ctx_.end_next = 0;
                jit_ctx_.loop_count = 0;
                jit_ctx_.branch_taken = 0;
                jit_ctx_.stopped = 0;
                jit_ctx_.branch_cancels_end = 0;
                jit_ctx_.step_budget = 4096;
            }
            if (mme64_jit_.SlotUsesDmaFifo(slot)) {
                mme64_.ClearDmaFifo();
                jit_ctx_.dma_fifo = nullptr;
                jit_ctx_.dma_fifo_pos = 0;
                jit_ctx_.dma_fifo_len = 0;
            }
            jit_fn(&jit_ctx_);
        } else if (mme64_.HasMacro(slot)) {
            mme64_.Execute(slot, p_synth, 2u, jit_ctx_.read_fn, jit_ctx_.emit_fn, this,
                           regs_, method_needs_action_, kNumRegs);
        }
        if (draws_.size() == draws_before) {
            EmitDrawPacket(0u, 1u, false, param1_gva);
        }
        pending_indirect_gva_ = 0;
        pending_indirect_kind_ = 0;
        return;
    }
    // Hardware GPU indirect draw fast-path: when parameter 1 came from a separate GPFIFO segment
    // (indirect buffer in VRAM), auto-classify the macro once via side-effect-free probe and emit
    // a native GPU-indirect DrawPacket (vkCmdDrawIndexedIndirect / vkCmdDrawIndirect) with zero CPU readback!
    if (param1_indirect && param1_gva != 0 && slot < 256u && (param_count == 6u || param_count == 5u)) {
        uint8_t kind = mme_indirect_kind_[slot];
        if (kind == 0u && mme64_.HasMacro(slot)) {
            struct ProbeCtx {
                const Stage1FrontEnd* self;
                bool wrote_icnt;
                bool wrote_vcnt;
                bool wrote_draw;
                uint32_t cb_pos0;
                uint32_t cb_pos;
                int16_t bv_delta;
                int16_t bi_delta;
                size_t param_cnt;
            } pctx{this, false, false, false, regs_[kM3dCbPos], regs_[kM3dCbPos], -1, -1, param_count};
            const uint32_t p_probe[6] = {params[0], 0x1111u, 1u, 0x3333u, 0x4444u, 0x5555u};
            auto p_read = [](uint32_t m, void* u) -> uint32_t {
                const auto* pc = static_cast<const ProbeCtx*>(u);
                return m < kNumRegs ? pc->self->regs_[m] : 0u;
            };
            auto p_emit = [](uint32_t m, uint32_t v, void* u) {
                auto* pc = static_cast<ProbeCtx*>(u);
                if (m == kM3dCbPos) {
                    pc->cb_pos = v;
                } else if (m >= kM3dCbDataFirst && m <= kM3dCbDataLast) {
                    const int32_t d = static_cast<int32_t>(pc->cb_pos - pc->cb_pos0);
                    if (d >= 0 && d < 32768) {
                        if (pc->param_cnt == 6u) {
                            if (v == 0x4444u && pc->bv_delta < 0) pc->bv_delta = static_cast<int16_t>(d);
                            if (v == 0x5555u && pc->bi_delta < 0) pc->bi_delta = static_cast<int16_t>(d);
                        } else if (pc->param_cnt == 5u) {
                            if (v == 0x4444u && pc->bi_delta < 0) pc->bi_delta = static_cast<int16_t>(d);
                        }
                    }
                    pc->cb_pos += 4u;
                }
                if (m == kM3dIndexCount || m == kAmpereDrawIndexCount ||
                    m == kM3dIndex32First || m == kM3dIndex16First || m == kM3dIndex8First) {
                    pc->wrote_icnt = true;
                }
                if (m == kM3dVertexCount || m == kAmpereDrawVertexCount) pc->wrote_vcnt = true;
                if (m == kM3dDrawEnd || m == kAmpereDrawIndexCount || m == kAmpereDrawVertexCount ||
                    m == kM3dIndex32First || m == kM3dIndex16First || m == kM3dIndex8First) {
                    pc->wrote_draw = true;
                }
            };
            uint32_t probe_regs[kNumRegs];
            std::memcpy(probe_regs, regs_, kNumRegs * sizeof(uint32_t));
            mme64_.Execute(slot, p_probe, param_count, p_read, p_emit, &pctx, probe_regs, method_needs_action_, kNumRegs);
            if (pctx.wrote_draw && pctx.wrote_icnt && param_count == 6u) {
                kind = 2u; // DrawIndexedIndirect
            } else if (pctx.wrote_draw && pctx.wrote_vcnt && param_count == 5u) {
                kind = 1u; // DrawArraysIndirect
            } else {
                kind = 3u; // Non-indirect macro
            }
            mme_indirect_kind_[slot] = kind;
            mme_indirect_bv_delta_[slot] = pctx.bv_delta;
            mme_indirect_bi_delta_[slot] = pctx.bi_delta;
            platform::Log("stage1: MME64 indirect probe slot=%u (m=0x%03x) pc=%zu -> kind=%u (bv_d=%d bi_d=%d cb_pos=0x%x)",
                          slot, method, param_count, kind, static_cast<int>(pctx.bv_delta),
                          static_cast<int>(pctx.bi_delta), pctx.cb_pos0);
        }
        if (kind == 2u || kind == 1u) {
            const size_t draws_before = draws_.size();
            const uint32_t cb_pos0 = regs_[kM3dCbPos];
            const int16_t bvd = mme_indirect_bv_delta_[slot];
            const int16_t bid = mme_indirect_bi_delta_[slot];
            uint32_t hle_bank = 0u;
            if (bvd >= 0 || bid >= 0) {
                const uint64_t cb_va = (static_cast<uint64_t>(regs_[kM3dCbAddrHi]) << 32) | regs_[kM3dCbAddrLo];
                if ((cbuf_bound_mask_[0] & 1u) != 0u && bound_cbuf_va_[0][0] == cb_va) {
                    hle_bank = 0u;
                } else {
                    uint32_t bm = cbuf_bound_mask_[0] & ~1u;
                    while (bm != 0) {
                        const uint32_t b = static_cast<uint32_t>(__builtin_ctz(bm));
                        bm &= bm - 1u;
                        if (bound_cbuf_va_[0][b] == cb_va) { hle_bank = b; break; }
                    }
                }
            }
            pending_hle_cb_bank_ = hle_bank;
            pending_hle_bv_off_ = (bvd >= 0) ? (cb_pos0 + static_cast<uint32_t>(bvd)) : UINT32_MAX;
            pending_hle_bi_off_ = (bid >= 0) ? (cb_pos0 + static_cast<uint32_t>(bid)) : UINT32_MAX;
            pending_indirect_bv_hint_ =
                (kind == 2u && param_count >= 5u && params[4] > 0u && params[4] < 0x1000000u)
                    ? static_cast<int32_t>(params[4])
                    : 0;
            pending_indirect_gva_ = param1_gva;
            pending_indirect_kind_ = kind;
            uint32_t p_synth[6]{};
            const uint32_t* eff_p = params;
            // GPU-written indirect buffers can hold stale floats/0xFFFFFFFF at Stage 1 parse time;
            // sanitize out-of-range indirect arguments so regs_/DrawPacket never receive garbage counts or base_vertex.
            const bool bad_indirect_params =
                params[1] == 0u || params[1] > 0x1000000u ||
                params[2] == 0u || params[2] > 0x100000u ||
                params[3] > 0x1000000u || params[4] > 0x1000000u ||
                (param_count >= 6u && params[5] > 0x100000u);
            if (bad_indirect_params) {
                p_synth[0] = params[0];
                p_synth[1] = (params[1] > 0u && params[1] <= 0x1000000u) ? params[1] : 3u;
                p_synth[2] = (params[2] > 0u && params[2] <= 0x100000u) ? params[2] : 1u;
                p_synth[3] = (params[3] <= 0x1000000u) ? params[3] : 0u;
                p_synth[4] = (params[4] <= 0x1000000u) ? params[4] : 0u;
                p_synth[5] = (param_count >= 6u && params[5] <= 0x100000u) ? params[5] : 0u;
                eff_p = p_synth;
            }
            if (Mme64JitFn jit_fn = get_jit_slot(slot)) {
                jit_ctx_.params = eff_p;
                jit_ctx_.param_count = param_count;
                if (mme64_jit_.SlotHasCf(slot)) {
                    jit_ctx_.end_next = 0;
                    jit_ctx_.loop_count = 0;
                    jit_ctx_.branch_taken = 0;
                    jit_ctx_.stopped = 0;
                    jit_ctx_.branch_cancels_end = 0;
                    jit_ctx_.step_budget = 4096;
                }
                if (mme64_jit_.SlotUsesDmaFifo(slot)) {
                    mme64_.ClearDmaFifo();
                    jit_ctx_.dma_fifo = nullptr;
                    jit_ctx_.dma_fifo_pos = 0;
                    jit_ctx_.dma_fifo_len = 0;
                }
                jit_fn(&jit_ctx_);
            } else if (mme64_.HasMacro(slot)) {
                mme64_.Execute(slot, eff_p, param_count, jit_ctx_.read_fn, jit_ctx_.emit_fn, this,
                               regs_, method_needs_action_, kNumRegs);
            }
            if (draws_.size() == draws_before) {
                regs_[kM3dDrawBegin] = params[0];
                cur_instance_idx_ = 0;
                cur_draw_subsequent_ = false;
                EmitDrawPacket(0u, 1u, kind == 2u, param1_gva);
            }
            pending_indirect_gva_ = 0;
            pending_indirect_kind_ = 0;
            pending_indirect_bv_hint_ = 0;
            pending_hle_cb_bank_ = 0;
            pending_hle_bv_off_ = UINT32_MAX;
            pending_hle_bi_off_ = UINT32_MAX;
            return;
        }
    }
    if (Mme64JitFn jit_fn = get_jit_slot(slot)) {
        jit_ctx_.params = params;
        jit_ctx_.param_count = param_count;
        if (mme64_jit_.SlotHasCf(slot)) {
            jit_ctx_.end_next = 0;
            jit_ctx_.loop_count = 0;
            jit_ctx_.branch_taken = 0;
            jit_ctx_.stopped = 0;
            jit_ctx_.branch_cancels_end = 0;
            jit_ctx_.step_budget = 4096;
        }
        if (mme64_jit_.SlotUsesDmaFifo(slot)) {
            mme64_.ClearDmaFifo();
            jit_ctx_.dma_fifo = nullptr;
            jit_ctx_.dma_fifo_pos = 0;
            jit_ctx_.dma_fifo_len = 0;
        }
        jit_fn(&jit_ctx_);
        pending_fifo_indirect_gva_ = 0;
        return;
    }
    if (mme64_.HasMacro(slot)) {
        mme64_.Execute(slot, params, param_count, jit_ctx_.read_fn, jit_ctx_.emit_fn, this,
                       regs_, method_needs_action_, kNumRegs);
        pending_fifo_indirect_gva_ = 0;
    } else {
        EmitDrawPacket(3, 1);
    }
}

void Stage1FrontEnd::WriteGuestBytes(uint64_t gva, const void* src, size_t len) {
    if (!gpu_va_fn_ || !src || len == 0 || gva < 0x100000ull) return;
    MarkInlineCbuf(gva, len);
    auto mark_ptr = [&](const uint8_t* dst, size_t chunk) {
        MarkDirtyHostPtr(dst, chunk);
    };
    const auto* s = static_cast<const uint8_t*>(src);
    size_t done = 0;
    if (gpu_va_span_fn_ != nullptr) {
        while (done < len) {
            uint64_t contig = 0;
            uint8_t* dst = gpu_va_span_fn_(gva + done, &contig, gpu_va_span_user_);
            if (dst == nullptr || contig == 0) break;
            const size_t chunk = (len - done < contig) ? (len - done) : static_cast<size_t>(contig);
            std::memcpy(dst, s + done, chunk);
            mark_ptr(dst, chunk);
            done += chunk;
        }
        return;
    }
    while (done < len) {
        const uint64_t cur = gva + done;
        const size_t pg_rem = 0x1000u - static_cast<size_t>(cur & 0xFFFu);
        const size_t chunk = (len - done < pg_rem) ? (len - done) : pg_rem;
        uint8_t* dst = gpu_va_fn_(cur, gpu_va_user_);
        if (dst != nullptr) {
            std::memcpy(dst, s + done, chunk);
            mark_ptr(dst, chunk);
        }
        done += chunk;
    }
}

void Stage1FrontEnd::InvalidateGuestCbuf(uint64_t gva, uint64_t size) {
    if (size == 0 || gva < 0x100000ull) return;
    const uint64_t end = gva + size;
    for (uint32_t st = 0; st < 4u; ++st) {
        uint32_t bm = cbuf_bound_mask_[st];
        while (bm != 0) {
            const uint32_t sl = static_cast<uint32_t>(__builtin_ctz(bm));
            bm &= bm - 1u;
            const uint64_t bva = bound_cbuf_va_[st][sl];
            const uint64_t bsz = bound_cbuf_size_[st][sl] ? bound_cbuf_size_[st][sl] : 256ull;
            if (bva < end && (bva + bsz) > gva) {
                const uint32_t sbit = 1u << sl;
                cbuf_dirty_mask_[st] |= sbit;
                if ((cbuf_is_inline_mask_[st] & sbit) == 0u) {
                    cbuf_is_inline_mask_[st] |= sbit;
                    ++cbuf_ver_;
                }
                const uint32_t fslot = static_cast<uint32_t>(((bva >> 8) ^ (bva >> 20)) & 4095u);
                if (cbuf_frame_cache_[fslot].gva == bva) cbuf_frame_cache_[fslot].epoch = 0;
            }
        }
    }
    InvalidateCbufFrameCacheRange(gva, size, /*mark_inline_bits=*/true);
}

inline void Stage1FrontEnd::WriteInlineCbufWord(uint32_t value) {
    ++stats_.cb_inline_words;
    const uint64_t cb_va = (static_cast<uint64_t>(regs_[kM3dCbAddrHi]) << 32) | regs_[kM3dCbAddrLo];
    const uint32_t cb_sz = regs_[kM3dCbSize];
    uint32_t& cb_pos = regs_[kM3dCbPos];
    if (cb_va != 0 && gpu_va_fn_ != nullptr) {
        if (cb_sz == 0 || cb_pos + 4u <= cb_sz) {
            const uint64_t gva = cb_va + cb_pos;
            const uint64_t page = gva & ~0xFFFull;
            uint8_t* page_ptr = ResolveCbPage(page);
            bool is_gpu_ssbo = false;
            if (__builtin_expect(current_cb_page_may_ssbo_, 0) &&
                MayTouchGpuWrittenSsbo(gva, 4u)) {
                RecordInlineSsboWrite(gva, &value, 4u);
                is_gpu_ssbo = IsInsideGpuWrittenSsbo(gva, 4u);
            }
            if (page_ptr != nullptr) {
                uint8_t* dst_p = page_ptr + (gva & 0xFFFu);
                uint32_t old_v = 0;
                std::memcpy(&old_v, dst_p, 4);
                if (old_v != value) {
                    PrepareInlineCbufFast(cb_va, cb_sz);
                    std::memcpy(dst_p, &value, 4);
                    if (!is_gpu_ssbo) MarkDirtyHostPtr(dst_p, 4u);
                }
            }
        }
        cb_pos += 4u;
    }
    if (inline_ubo_count_ < 64) {
        inline_ubo_words_[inline_ubo_count_++] = value;
    }
}

[[gnu::noinline]] void Stage1FrontEnd::WriteSwappedGuestBytes(uint64_t dst_addr, const uint8_t* src, size_t len) {
    alignas(32) uint8_t swap_tmp[16384];
    size_t off = 0;
    while (off < len) {
        const size_t piece = ((len - off) < sizeof(swap_tmp)) ? (len - off) : sizeof(swap_tmp);
        const uint8_t* sp = src + off;
        for (size_t k = 0; k + 3 < piece; k += 4) {
            swap_tmp[k + 0] = sp[k + 2];
            swap_tmp[k + 1] = sp[k + 1];
            swap_tmp[k + 2] = sp[k + 0];
            swap_tmp[k + 3] = sp[k + 3];
        }
        WriteGuestBytes(dst_addr + off, swap_tmp, piece);
        off += piece;
    }
}

[[gnu::noinline]] void Stage1FrontEnd::FillGuestBytes(uint64_t dst_addr, uint64_t total_bytes, uint32_t val, uint32_t comp_sz) {
    alignas(16) uint8_t fill_buf[65536];
    const size_t fill_init = (total_bytes < sizeof(fill_buf))
                                 ? static_cast<size_t>(total_bytes)
                                 : sizeof(fill_buf);
    if (comp_sz == 4u) {
        auto* w = reinterpret_cast<uint32_t*>(fill_buf);
        const size_t cnt = fill_init / 4u;
        for (size_t k = 0; k < cnt; ++k) w[k] = val;
    } else if (comp_sz == 2u) {
        auto* w = reinterpret_cast<uint16_t*>(fill_buf);
        const size_t cnt = fill_init / 2u;
        for (size_t k = 0; k < cnt; ++k) w[k] = static_cast<uint16_t>(val);
    } else {
        std::memset(fill_buf, static_cast<int>(val & 0xFFu), fill_init);
    }
    size_t done = 0;
    const size_t total_sz = static_cast<size_t>(total_bytes);
    while (done < total_sz) {
        const size_t chunk = (total_sz - done < sizeof(fill_buf))
                                 ? (total_sz - done)
                                 : sizeof(fill_buf);
        WriteGuestBytes(dst_addr + done, fill_buf, chunk);
        done += chunk;
    }
}

void Stage1FrontEnd::WriteMethod(uint32_t method, uint32_t value, uint32_t subchannel) {
    const uint64_t tp_w0 = prof_frame_ ? platform::NowNs() : 0ull;
    struct WmProfGuard {
        Stage1FrontEnd* s; uint64_t t0;
        ~WmProfGuard() { if (t0 != 0ull) { s->prof_wm_ns_ += platform::NowNs() - t0; ++s->prof_wm_calls_; } }
    } wm_prof{this, tp_w0};
    if (method == 0x0u && subchannel < 8u) { // SetObject
        const uint32_t cls = value & 0xFFFFu;
        subch_class_[subchannel] = cls;
        const uint32_t low = cls & 0xFFu;
        if (low == 0x97u || low == 0xC0u || low == 0xB5u) {
            if ((cls >> 8) < 0xC5u) seen_maxwell_class_ = true;
            else seen_ampere_class_ = true;
        }
        return;
    }
    const bool subch0_m3d =
        (subchannel == 0u && (subch_class_[0] & 0xFFu) != 0xB5u && (subch_class_[0] & 0xFFu) != 0x2Du);
    if (subch0_m3d && method == kM3dMmeShadowRamControl) {
        regs_[kM3dMmeShadowRamControl] = value;
        SetShadowRamMode(value);
        return;
    }
    if (__builtin_expect(shadow_active_, 0) &&
        (shadow_ram_special_ || (method < kNumRegs && shadow_saved_[method])) &&
        subch0_m3d && method < kNumRegs) {
        ApplyShadowRam(method, value);
    }
    if (__builtin_expect(subch0_m3d && method < kNumRegs, 1)) {
        if ((method_needs_action_[method] & 1u) == 0u) {
            regs_[method] = value;
            jit_ctx_.state_dirty_mask |= reg_dirty_bits_[method];
            return;
        }
        if (__builtin_expect(method >= 0x080u && method != kM3dMmeDmaRead && method != kM3dMmeDmaReadFifoed, 1)) {
            regs_[method] = value;
            jit_ctx_.state_dirty_mask |= reg_dirty_bits_[method];
            goto m3d_action_fast;
        }
    }
    if (subch0_m3d && method == kM3dMmeDmaRead) {
        // shortcut: reads guest memory as it is now, so words the GPU wrote this frame are stale; indirect
        // draw arguments take the hardware-indirect path instead. Needs a readback if a title loads those here.
        const uint64_t src = (static_cast<uint64_t>(regs_[kM3dMmeDmaSrcHi] & 0x1FFFFFFu) << 32) | regs_[kM3dMmeDmaSrcLo];
        const uint32_t ram = regs_[kM3dMmeDmaRamIndex];
        uint32_t* dram = channels_[cur_channel_].dram;
        const uint32_t max_w = (ram < Mme64Interpreter::kDataRamWords)
                                   ? (Mme64Interpreter::kDataRamWords - ram)
                                   : 0u;
        const uint32_t n = (value < 0x1000u ? value : 0x1000u);
        const uint32_t words_to_read = (n < max_w) ? n : max_w;
        if (words_to_read > 0u && gpu_va_span_fn_ != nullptr) {
            size_t done = 0;
            const size_t total = static_cast<size_t>(words_to_read) * 4u;
            auto* dst = reinterpret_cast<uint8_t*>(&dram[ram]);
            while (done < total) {
                uint64_t contig = 0;
                const uint8_t* p = gpu_va_span_fn_(src + done, &contig, gpu_va_span_user_);
                if (p == nullptr || contig == 0) break;
                const size_t take = (total - done < contig) ? (total - done) : static_cast<size_t>(contig);
                std::memcpy(dst + done, p, take);
                done += take;
            }
        } else {
            for (uint32_t i = 0; i < words_to_read && gpu_va_fn_ != nullptr; ++i) {
                const uint8_t* p = gpu_va_fn_(src + static_cast<uint64_t>(i) * 4ull, gpu_va_user_);
                if (p == nullptr) break;
                std::memcpy(&dram[ram + i], p, 4);
            }
        }
        if (!occ_queries_.empty()) {
            for (uint32_t i = 0; i < words_to_read; ++i) {
                uint32_t ov = 0u;
                if (LookupOccFrameAddr(src + static_cast<uint64_t>(i) * 4ull, &ov)) {
                    dram[ram + i] = ov;
                }
            }
        }
        return;
    }
    if (subch0_m3d && method == kM3dMmeDmaReadFifoed) {
        const uint64_t src = (static_cast<uint64_t>(regs_[kM3dMmeDmaSrcHi] & 0x1FFFFFFu) << 32) | regs_[kM3dMmeDmaSrcLo];
        const uint32_t n = (value < 0x1000u) ? value : 0x1000u;
        if (n > 0u) {
            // Fill the active FIFO in place. resize zeroes an unmapped tail.
            uint32_t* dst_w = mme64_.AppendDmaFifo(n);
            if (gpu_va_span_fn_ != nullptr) {
                size_t done = 0;
                const size_t total = static_cast<size_t>(n) * 4u;
                auto* dst_b = reinterpret_cast<uint8_t*>(dst_w);
                while (done < total) {
                    uint64_t contig = 0;
                    const uint8_t* p = gpu_va_span_fn_(src + done, &contig, gpu_va_span_user_);
                    if (p == nullptr || contig == 0) break;
                    const size_t take = (total - done < contig) ? (total - done) : static_cast<size_t>(contig);
                    std::memcpy(dst_b + done, p, take);
                    done += take;
                }
            } else if (gpu_va_fn_ != nullptr) {
                for (uint32_t i = 0; i < n; ++i) {
                    const uint8_t* p = gpu_va_fn_(src + static_cast<uint64_t>(i) * 4ull, gpu_va_user_);
                    if (p == nullptr) break;
                    std::memcpy(&dst_w[i], p, 4);
                }
            }
            if (sem_table_used_ > 0u && n <= 32u) {
                sem_words_.Visit(src, n, [&](uint32_t i) {
                    const uint64_t wva = src + i * 4ull;
                    const uint32_t h = static_cast<uint32_t>((wva >> 2) * 2654435761ull);
                    for (uint32_t p = 0; p < 64u; ++p) {
                        const SemEntry& e = sem_table_[(h + p) & (kSemSlots - 1u)];
                        if (!e.addr) break;
                        if (e.addr == wva) {
                            dst_w[i] = e.value;
                            break;
                        }
                    }
                });
            }
            if (!occ_queries_.empty()) {
                occ_words_.Visit(src, n, [&](uint32_t i) {
                    LookupOccFrameAddr(src + i * 4ull, &dst_w[i]);
                });
            }
            if ((n == 4u || n == 5u) &&
                (IsInsideGpuWrittenSsbo(src, static_cast<uint64_t>(n) * 4ull) ||
                 (!computes_.empty() && dst_w[0] == 0u && dst_w[1] == 0u))) {
                pending_fifo_indirect_gva_ = src;
                dst_w[0] = 3u;
                dst_w[1] = 1u;
                dst_w[2] = 0u;
                dst_w[3] = 0u;
                if (n == 5u) dst_w[4] = 0u;
            }
            jit_ctx_.dma_fifo = mme64_.DmaFifoData();
            jit_ctx_.dma_fifo_len = static_cast<uint32_t>(mme64_.DmaFifoSize());
        }
        return;
    }
    if (method == 0x4u) {
        pull_sem_addr_ = (pull_sem_addr_ & 0xFFFFFFFFull) | (static_cast<uint64_t>(value) << 32);
        return;
    }
    if (method == 0x5u) {
        pull_sem_addr_ = (pull_sem_addr_ & 0xFFFFFFFF00000000ull) | value;
        return;
    }
    if (method == 0x6u) {
        pull_sem_payload_ = value;
        return;
    }
    if (method == 0x7u) { // Puller SemaphoreOperation: 2 = release, 1 / 4 / 8 = acquire (equal, >=, mask)
        const uint32_t op = value & 0x1Fu;
        if (op == 1u || op == 4u || op == 8u) MarkComputeBarrier(4u);
        if (op == 2u) {
            // SEMAPHORED.RELEASE_WFI_DIS allows front-end progress without
            // waiting for engine writes. Guest inputs must still be immutable.
            const auto point = (value & (1u << 20)) != 0u
                                   ? ReleasePoint::InputsConsumed : ReleasePoint::Completion;
            ReleaseSemaphore(pull_sem_addr_, pull_sem_payload_, (value & (1u << 24)) == 0u, point);
        } else if (op == 1u || op == 4u || op == 8u) {
            uint8_t acq_prod = kProdNone;
            if (!AcquireMet(pull_sem_addr_, op, pull_sem_payload_, &acq_prod)) {
                ChannelState& ch = channels_[cur_channel_];
                ch.suspended = true;
                ch.acq_addr = pull_sem_addr_;
                ch.acq_op = op;
                ch.acq_value = pull_sem_payload_;
                ch.cpu_poll_generation = 0;
                suspend_now_ = true;
            } else if (acq_prod != kProdNone) {
                channels_[cur_channel_].producer_mask |= static_cast<uint8_t>(acq_prod | kProdCrossChannelAcq);
            }
        }
        return;
    }
    if (method == 0x9u || method == 0xBu || method == 0xDu || method == 0x1Eu) {
        // Puller FB_FLUSH / MEM_OP_B / MEM_OP_D / NVC56F_WFI
        MarkComputeBarrier(5u);
        return;
    }
    if (method == 0x1Bu) { // Puller SemaphoreRelease
        ReleaseSemaphore(pull_sem_addr_, value, false);
        return;
    }
    // FERMI_TWOD_A (0x902D on subchannel 3): full 2D subrect/scaled blitter (Switch 2 VT tiles, mipmaps, font/UI atlases!)
    if (subchannel < 8u && ((subch_class_[subchannel] & 0xFFu) == 0x2Du || (subchannel == 3u && subch_class_[3] == 0u))) {
        if (method < 0x258u) {
            fermi2d_regs_[method] = value;
        }
        if (method == 0x237u && gpu_va_fn_ != nullptr) { // pixels_from_memory.src_y0 high word -> Blit()
            auto rt_fmt_bpp = [](uint32_t fmt) -> uint32_t {
                if (fmt >= 0xC0u && fmt <= 0xC5u) return 16u;
                if (fmt >= 0xC6u && fmt <= 0xCEu) return 8u;
                if ((fmt >= 0xCFu && fmt <= 0xE7u) || fmt == 0xF9u || fmt == 0xFAu) return 4u;
                if ((fmt >= 0xE8u && fmt <= 0xF2u) || fmt == 0xF8u) return 2u;
                if (fmt >= 0xF3u && fmt <= 0xF7u) return 1u;
                return 0u;
            };
            const uint32_t dst_fmt = fermi2d_regs_[0x80u];
            const bool dst_linear = (fermi2d_regs_[0x81u] != 0u);
            const uint32_t dst_bh = 1u << ((fermi2d_regs_[0x82u] >> 4) & 0xFu);
            const uint32_t dst_pitch = fermi2d_regs_[0x85u];
            const uint32_t dst_w = fermi2d_regs_[0x86u];
            const uint32_t dst_h = fermi2d_regs_[0x87u];
            const uint64_t dst_addr = (static_cast<uint64_t>(fermi2d_regs_[0x88u]) << 32) | fermi2d_regs_[0x89u];

            const uint32_t src_fmt = fermi2d_regs_[0x8Cu];
            const bool src_linear = (fermi2d_regs_[0x8Du] != 0u);
            const uint32_t src_bh = 1u << ((fermi2d_regs_[0x8Eu] >> 4) & 0xFu);
            const uint32_t src_pitch = fermi2d_regs_[0x91u];
            const uint32_t src_w = fermi2d_regs_[0x92u];
            const uint32_t src_h = fermi2d_regs_[0x93u];
            const uint64_t src_addr = (static_cast<uint64_t>(fermi2d_regs_[0x94u]) << 32) | fermi2d_regs_[0x95u];

            const uint32_t bpp = rt_fmt_bpp(src_fmt);
            const uint32_t dst_bpp = rt_fmt_bpp(dst_fmt);
            const uint32_t sample_mode = fermi2d_regs_[0x223u];
            const int32_t dx0 = static_cast<int32_t>(fermi2d_regs_[0x22Cu]);
            const int32_t dy0 = static_cast<int32_t>(fermi2d_regs_[0x22Du]);
            const int32_t dw = static_cast<int32_t>(fermi2d_regs_[0x22Eu]);
            const int32_t dh = static_cast<int32_t>(fermi2d_regs_[0x22Fu]);
            const int64_t du_dx = static_cast<int64_t>(static_cast<uint64_t>(fermi2d_regs_[0x230u]) |
                                                       (static_cast<uint64_t>(fermi2d_regs_[0x231u]) << 32));
            const int64_t dv_dy = static_cast<int64_t>(static_cast<uint64_t>(fermi2d_regs_[0x232u]) |
                                                       (static_cast<uint64_t>(fermi2d_regs_[0x233u]) << 32));
            int64_t sx0_fx = static_cast<int64_t>(static_cast<uint64_t>(fermi2d_regs_[0x234u]) |
                                                  (static_cast<uint64_t>(fermi2d_regs_[0x235u]) << 32));
            int64_t sy0_fx = static_cast<int64_t>(static_cast<uint64_t>(fermi2d_regs_[0x236u]) |
                                                  (static_cast<uint64_t>(fermi2d_regs_[0x237u]) << 32));
            if ((sample_mode & 1u) != 0u) { // Origin::Corner
                sx0_fx -= (du_dx >> 33) << 32;
                sy0_fx -= (dv_dy >> 33) << 32;
            }
            const int32_t sx0 = static_cast<int32_t>(sx0_fx >> 32);
            const int32_t sy0 = static_cast<int32_t>(sy0_fx >> 32);
            const int32_t sx1 = static_cast<int32_t>((sx0_fx + du_dx * dw) >> 32);
            const int32_t sy1 = static_cast<int32_t>((sy0_fx + dv_dy * dh) >> 32);
            const int32_t sw = sx1 - sx0;
            const int32_t sh = sy1 - sy0;

            if (src_addr >= 0x100000ull && dst_addr >= 0x100000ull &&
                src_w > 0 && src_h > 0 && dst_w > 0 && dst_h > 0 &&
                sw > 0 && sh > 0 && dw > 0 && dh > 0 &&
                sx0 >= 0 && sy0 >= 0 && dx0 >= 0 && dy0 >= 0 &&
                src_w <= 16384u && src_h <= 16384u && dst_w <= 16384u && dst_h <= 16384u &&
                gpu_copies_.size() < 2048u) {
                GpuCopyPacket gp{};
                gp.before_pass_index = CurrentBeforePassIndex();
                gp.before_compute_index = static_cast<uint32_t>(computes_.size());
                gp.kind = GpuCopyKind::Fermi2DBlit;
                gp.src_rt_fmt = static_cast<uint8_t>(src_fmt & 0xFFu);
                gp.dst_rt_fmt = static_cast<uint8_t>(dst_fmt & 0xFFu);
                gp.filter_linear = ((sample_mode >> 4) & 1u) != 0 ? 1u : 0u;
                gp.dst_linear = dst_linear ? 1u : 0u;
                gp.dst_pitch = dst_pitch;
                gp.src_layer = static_cast<uint16_t>(fermi2d_regs_[0x90u] & 0xFFFFu);
                gp.dst_layer = static_cast<uint16_t>(fermi2d_regs_[0x84u] & 0xFFFFu);
                gp.src_va = src_addr;
                gp.dst_va = dst_addr;
                gp.src_w = src_w;
                gp.src_h = src_h;
                gp.dst_w = dst_w;
                gp.dst_h = dst_h;
                gp.sx0 = sx0; gp.sy0 = sy0; gp.sx1 = sx1; gp.sy1 = sy1;
                gp.dx0 = dx0; gp.dy0 = dy0; gp.dx1 = dx0 + dw; gp.dy1 = dy0 + dh;
                gp.bpp = bpp > 0 ? bpp : 4u;
                gpu_copies_.push_back(gp);
                if (gp.dst_linear != 0u) channels_[cur_channel_].producer_mask |= kProdDmaReadback;
                if (!passes_.empty() &&
                    (passes_.back().draw_count > 0u || passes_.back().clear_on_load ||
                     passes_.back().rt_clear_mask != 0u || passes_.back().clear_depth_on_load ||
                     passes_.back().clear_stencil_on_load || passes_.back().clear_rect_count > 0u)) {
                    current_rt_set_hash_ = 0; // force pass boundary after GPU copy
                }
            }

            // A source rendered this frame lives on the GPU, not in guest RAM: the recorder's GPU copy (and its
            // readback for linear destinations) is the only correct path, a software blit would write stale bytes.
            bool src_on_gpu = false;
            for (const auto& ps : passes_) {
                if (ps.draw_count == 0 && ps.rt_clear_mask == 0 && !ps.clear_depth_on_load && !ps.clear_stencil_on_load && ps.clear_rect_count == 0u) continue;
                for (uint32_t ri = 0; ri < ps.rt_count && ri < 8u; ++ri) {
                    const uint64_t rva = (ri == 0 && ps.rt_vas[0] == 0) ? ps.rt_va : ps.rt_vas[ri];
                    if (rva == src_addr) src_on_gpu = true;
                    else if (ps.rt_depth > 1u && ps.rt_layer_stride > 0u && src_addr >= rva &&
                             src_addr < rva + static_cast<uint64_t>(ps.rt_depth) * ps.rt_layer_stride) {
                        src_on_gpu = true;
                    }
                }
                if (ps.zeta_va == src_addr) src_on_gpu = true;
            }
            if (!src_on_gpu && bpp > 0 && bpp == dst_bpp && src_addr >= 0x100000ull && dst_addr >= 0x100000ull &&
                src_w > 0 && src_h > 0 && dst_w > 0 && dst_h > 0 &&
                sw > 0 && sh > 0 && dw > 0 && dh > 0 &&
                sx0 >= 0 && sy0 >= 0 && dx0 >= 0 && dy0 >= 0 &&
                static_cast<uint32_t>(sx0 + sw) <= src_w && static_cast<uint32_t>(sy0 + sh) <= src_h &&
                static_cast<uint32_t>(dx0 + dw) <= dst_w && static_cast<uint32_t>(dy0 + dh) <= dst_h &&
                src_w <= 16384u && src_h <= 16384u && dst_w <= 16384u && dst_h <= 16384u) {
                auto read_guest = [&](uint64_t gva, uint8_t* out, size_t len) {
                    size_t done = 0;
                    if (gpu_va_span_fn_ != nullptr) {
                        while (done < len) {
                            uint64_t contig = 0;
                            const uint8_t* p = gpu_va_span_fn_(gva + done, &contig, gpu_va_span_user_);
                            if (!p || contig == 0) break;
                            const size_t chunk = (len - done < contig) ? (len - done) : static_cast<size_t>(contig);
                            std::memcpy(out + done, p, chunk);
                            done += chunk;
                        }
                        return;
                    }
                    while (done < len) {
                        const uint64_t cur = gva + done;
                        const size_t rem = 0x1000u - static_cast<size_t>(cur & 0xFFFu);
                        const size_t chunk = (len - done < rem) ? (len - done) : rem;
                        const uint8_t* p = gpu_va_fn_(cur, gpu_va_user_);
                        if (!p) break;
                        std::memcpy(out + done, p, chunk);
                        done += chunk;
                    }
                };
                const uint32_t eff_sp = src_pitch >= src_w * bpp ? src_pitch : src_w * bpp;
                const uint32_t eff_dp = dst_pitch >= dst_w * bpp ? dst_pitch : dst_w * bpp;
                uint32_t eff_sbh = src_bh > 0 ? src_bh : 1u;
                while (eff_sbh > 1u && src_h <= (eff_sbh >> 1) * 8u) eff_sbh >>= 1;
                uint32_t eff_dbh = dst_bh > 0 ? dst_bh : 1u;
                while (eff_dbh > 1u && dst_h <= (eff_dbh >> 1) * 8u) eff_dbh >>= 1;
                const size_t src_bytes = src_linear ? (static_cast<size_t>(eff_sp) * src_h)
                                                    : BlockLinearSize(src_w, src_h, bpp, eff_sbh);
                const size_t dst_bytes = dst_linear ? (static_cast<size_t>(eff_dp) * dst_h)
                                                    : BlockLinearSize(dst_w, dst_h, bpp, eff_dbh);
                const size_t lin_src_pitch = static_cast<size_t>(sw) * bpp;
                const size_t lin_dst_pitch = static_cast<size_t>(dw) * bpp;
                const size_t lin_src_sz = lin_src_pitch * static_cast<size_t>(sh);
                const size_t lin_dst_sz = lin_dst_pitch * static_cast<size_t>(dh);
                auto is_bgra_fmt = [](uint32_t fmt) -> bool {
                    return fmt == 0xCFu || fmt == 0xD0u || fmt == 0xE6u || fmt == 0xE7u;
                };
                auto is_rgba_fmt = [](uint32_t fmt) -> bool {
                    return fmt == 0xD5u || fmt == 0xD6u || fmt == 0xF9u || fmt == 0xFAu;
                };
                const bool swap_rb = (bpp == 4u) &&
                    ((is_bgra_fmt(src_fmt) && is_rgba_fmt(dst_fmt)) ||
                     (is_rgba_fmt(src_fmt) && is_bgra_fmt(dst_fmt)));
                auto swap_rb_copy = [](uint8_t* dst, const uint8_t* src, size_t nbytes) {
                    size_t i = 0;
#ifdef __AVX2__
                    const __m256i shuf = _mm256_setr_epi8(
                        2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15,
                        2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
                    for (; i + 32u <= nbytes; i += 32u) {
                        const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i));
                        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_shuffle_epi8(v, shuf));
                    }
#endif
                    for (; i + 4u <= nbytes; i += 4u) {
                        const uint8_t r = src[i + 0u];
                        const uint8_t g = src[i + 1u];
                        const uint8_t b = src[i + 2u];
                        const uint8_t a = src[i + 3u];
                        dst[i + 0u] = b;
                        dst[i + 1u] = g;
                        dst[i + 2u] = r;
                        dst[i + 3u] = a;
                    }
                };
                constexpr size_t kMaxSwCopyBytes = 32ull * 1024 * 1024;
                const bool full_bl_same_dims =
                    !src_linear && !dst_linear && src_w == dst_w && src_h == dst_h &&
                    sx0 == 0 && sy0 == 0 && dx0 == 0 && dy0 == 0 &&
                    static_cast<uint32_t>(sw) == src_w && static_cast<uint32_t>(sh) == src_h &&
                    static_cast<uint32_t>(dw) == dst_w && static_cast<uint32_t>(dh) == dst_h;
                if (full_bl_same_dims && eff_sbh == eff_dbh &&
                    src_bytes > 0 && src_bytes == dst_bytes && src_bytes <= kMaxSwCopyBytes) {
                    // Identical full-surface block-linear blit: copy/swap raw swizzled bytes directly!
                    size_t done = 0;
                    while (done < src_bytes) {
                        size_t chunk = 0;
                        const uint8_t* sp = nullptr;
                        if (gpu_va_span_fn_ != nullptr) {
                            uint64_t span = 0;
                            sp = gpu_va_span_fn_(src_addr + done, &span, gpu_va_span_user_);
                            if (!sp || span == 0) break;
                            chunk = (src_bytes - done < span) ? (src_bytes - done) : static_cast<size_t>(span);
                        } else {
                            const uint64_t cur = src_addr + done;
                            const size_t rem = 0x1000u - static_cast<size_t>(cur & 0xFFFu);
                            chunk = (src_bytes - done < rem) ? (src_bytes - done) : rem;
                            sp = gpu_va_fn_(cur, gpu_va_user_);
                            if (!sp) break;
                        }
                        if (!swap_rb) {
                            WriteGuestBytes(dst_addr + done, sp, chunk);
                            done += chunk;
                        } else {
                            WriteSwappedGuestBytes(dst_addr + done, sp, chunk);
                            done += chunk;
                        }
                    }
                    InvalidateGuestCbuf(dst_addr, dst_bytes);
                    if (dma_tex_invalidations_.size() < 4096u) {
                        dma_tex_invalidations_.push_back({dst_addr, dst_bytes});
                    }
                    ++fermi2d_blits_executed_;
                } else if (full_bl_same_dims && eff_sbh != eff_dbh &&
                           src_bytes > 0 && dst_bytes > 0 &&
                           src_bytes <= kMaxSwCopyBytes && dst_bytes <= kMaxSwCopyBytes) {
                    // Full-surface block-linear -> block-linear with different block_height:
                    // copy/swap whole 512-byte GOBs directly without unswizzling/reswizzling!
                    ScopedDmaScratch s_src, s_dst;
                    if (s_src.Acquire(dma_scratch_src_, src_bytes) &&
                        s_dst.Acquire(dma_scratch_dst_, dst_bytes)) {
                        read_guest(src_addr, s_src.ptr, src_bytes);
                        const uint32_t gobs_x = (src_w * bpp + 63u) / 64u;
                        const uint32_t gobs_y = (src_h + 7u) / 8u;
                        const size_t src_bstride = static_cast<size_t>(eff_sbh) * 512u;
                        const size_t dst_bstride = static_cast<size_t>(eff_dbh) * 512u;
                        const size_t src_row_b = static_cast<size_t>(gobs_x) * src_bstride;
                        const size_t dst_row_b = static_cast<size_t>(gobs_x) * dst_bstride;
                        for (uint32_t gy = 0; gy < gobs_y; ++gy) {
                            const size_t s_yoff = static_cast<size_t>(gy / eff_sbh) * src_row_b +
                                                  static_cast<size_t>(gy % eff_sbh) * 512u;
                            const size_t d_yoff = static_cast<size_t>(gy / eff_dbh) * dst_row_b +
                                                  static_cast<size_t>(gy % eff_dbh) * 512u;
                            for (uint32_t gx = 0; gx < gobs_x; ++gx) {
                                const size_t soff = s_yoff + static_cast<size_t>(gx) * src_bstride;
                                const size_t doff = d_yoff + static_cast<size_t>(gx) * dst_bstride;
                                if (soff + 512u <= src_bytes && doff + 512u <= dst_bytes) {
                                    if (swap_rb) {
                                        swap_rb_copy(s_dst.ptr + doff, s_src.ptr + soff, 512u);
                                    } else {
                                        std::memcpy(s_dst.ptr + doff, s_src.ptr + soff, 512u);
                                    }
                                }
                            }
                        }
                        WriteGuestBytes(dst_addr, s_dst.ptr, dst_bytes);
                        if (!IsMaxwellGob() && sw_native_order_writes_.size() < 4096u) {
                            sw_native_order_writes_.push_back({dst_addr, dst_bytes});
                        }
                        InvalidateGuestCbuf(dst_addr, dst_bytes);
                        if (dma_tex_invalidations_.size() < 4096u) {
                            dma_tex_invalidations_.push_back({dst_addr, dst_bytes});
                        }
                        ++fermi2d_blits_executed_;
                    }
                } else if (src_bytes > 0 && src_bytes <= kMaxSwCopyBytes &&
                    dst_bytes > 0 && dst_bytes <= kMaxSwCopyBytes &&
                    lin_src_sz <= kMaxSwCopyBytes && lin_dst_sz <= kMaxSwCopyBytes) {
                    ScopedDmaScratch s_src, s_mid, s_lin, s_dst;
                    const bool need_scale = (sw != dw || sh != dh);
                    if (s_src.Acquire(dma_scratch_src_, src_bytes) &&
                        s_mid.Acquire(dma_scratch_mid_, lin_src_sz) &&
                        (!need_scale || s_lin.Acquire(dma_scratch_lin_, lin_dst_sz)) &&
                        (dst_linear || s_dst.Acquire(dma_scratch_dst_, dst_bytes))) {
                        read_guest(src_addr, s_src.ptr, src_bytes);
                        const bool f2d_maxwell_gob = IsMaxwellGob();
                        if (src_linear) {
                            for (int32_t y = 0; y < sh; ++y) {
                                const size_t so = static_cast<size_t>(sy0 + y) * eff_sp + static_cast<size_t>(sx0) * bpp;
                                if (so + lin_src_pitch <= src_bytes) {
                                    std::memcpy(s_mid.ptr + static_cast<size_t>(y) * lin_src_pitch,
                                                s_src.ptr + so, lin_src_pitch);
                                }
                            }
                        } else {
                            UnswizzleSubrect(s_mid.ptr, s_mid.len, s_src.ptr, src_bytes,
                                             bpp, src_w, src_h, static_cast<uint32_t>(sx0), static_cast<uint32_t>(sy0),
                                             static_cast<uint32_t>(sw), static_cast<uint32_t>(sh), eff_sbh,
                                             static_cast<uint32_t>(lin_src_pitch), f2d_maxwell_gob);
                        }
                        uint8_t* write_lin = s_mid.ptr;
                        size_t write_lin_sz = s_mid.len;
                        if (need_scale) {
                            for (int32_t y = 0; y < dh; ++y) {
                                const int32_t sy = (y * sh) / dh;
                                for (int32_t x = 0; x < dw; ++x) {
                                    const int32_t sx = (x * sw) / dw;
                                    std::memcpy(s_lin.ptr + static_cast<size_t>(y) * lin_dst_pitch + static_cast<size_t>(x) * bpp,
                                                s_mid.ptr + static_cast<size_t>(sy) * lin_src_pitch + static_cast<size_t>(sx) * bpp,
                                                bpp);
                                }
                            }
                            write_lin = s_lin.ptr;
                            write_lin_sz = s_lin.len;
                        }
                        if (swap_rb) {
                            swap_rb_copy(write_lin, write_lin, write_lin_sz);
                        }
                        if (dst_linear) {
                            for (int32_t y = 0; y < dh; ++y) {
                                const uint64_t gva = dst_addr + static_cast<uint64_t>(dy0 + y) * eff_dp + static_cast<uint64_t>(dx0) * bpp;
                                WriteGuestBytes(gva, write_lin + static_cast<size_t>(y) * lin_dst_pitch, lin_dst_pitch);
                            }
                        } else {
                            if (dx0 != 0 || dy0 != 0 || static_cast<uint32_t>(dw) < dst_w || static_cast<uint32_t>(dh) < dst_h) {
                                read_guest(dst_addr, s_dst.ptr, dst_bytes);
                            } else if (!s_dst.mapped) {
                                std::memset(s_dst.ptr, 0, dst_bytes);
                            }
                            SwizzleSubrect(s_dst.ptr, dst_bytes, write_lin, write_lin_sz,
                                           bpp, dst_w, dst_h, static_cast<uint32_t>(dx0), static_cast<uint32_t>(dy0),
                                           static_cast<uint32_t>(dw), static_cast<uint32_t>(dh), eff_dbh,
                                           static_cast<uint32_t>(lin_dst_pitch), f2d_maxwell_gob);
                            WriteGuestBytes(dst_addr, s_dst.ptr, dst_bytes);
                            // Track complete block-linear software Fermi2D blits as Switch 2 native-order
                            // so a hinted Maxwell-GOB TIC (tic[2] bit 24) does not scramble these bytes.
                            if (!f2d_maxwell_gob && dx0 == 0 && dy0 == 0 && static_cast<uint32_t>(dw) >= dst_w &&
                                static_cast<uint32_t>(dh) >= dst_h && dst_bytes > 0u &&
                                sw_native_order_writes_.size() < 4096u) {
                                sw_native_order_writes_.push_back({dst_addr, dst_bytes});
                            }
                        }
                        InvalidateGuestCbuf(dst_addr, dst_bytes);
                        if (dma_tex_invalidations_.size() < 4096u) {
                            dma_tex_invalidations_.push_back({dst_addr, dst_bytes});
                        }
                        ++fermi2d_blits_executed_;
                    }
                }
            }
        }
        return;
    }
    // AMPERE_DMA_COPY_B / MAXWELL_DMA_COPY_A (in exact pushbuffer order!)
    if (subchannel < 8u && ((subch_class_[subchannel] & 0xFFu) == 0xB5u || (subchannel == 4u && subch_class_[4] == 0u))) {
        if (method == 0x90u) dma_sem_addr_ = (dma_sem_addr_ & 0xFFFFFFFFull) | (static_cast<uint64_t>(value) << 32);
        else if (method == 0x91u) dma_sem_addr_ = (dma_sem_addr_ & 0xFFFFFFFF00000000ull) | value;
        else if (method == 0x92u) dma_sem_payload_ = value;
        else if (method == 0x100u) dma_src_addr_ = (dma_src_addr_ & 0xFFFFFFFFull) | (static_cast<uint64_t>(value) << 32);
        else if (method == 0x101u) dma_src_addr_ = (dma_src_addr_ & 0xFFFFFFFF00000000ull) | value;
        else if (method == 0x102u) dma_dst_addr_ = (dma_dst_addr_ & 0xFFFFFFFFull) | (static_cast<uint64_t>(value) << 32);
        else if (method == 0x103u) dma_dst_addr_ = (dma_dst_addr_ & 0xFFFFFFFF00000000ull) | value;
        else if (method == 0x104u) dma_pitch_in_ = value;
        else if (method == 0x105u) dma_pitch_out_ = value;
        else if (method == 0x106u) dma_line_len_ = value;
        else if (method == 0x107u) dma_line_count_ = value;
        else if (method >= 0x1C0u && method <= 0x1C2u) dma_remap_[method - 0x1C0u] = value;
        else if (method >= 0x1C3u && method <= 0x1C8u) dma_dst_params_[method - 0x1C3u] = value;
        else if (method >= 0x1CAu && method <= 0x1CFu) dma_src_params_[method - 0x1CAu] = value;
        else if (method == 0xC0u) { // LaunchDMA
            const uint32_t xfer = value & 3u;
            const uint32_t sem_type = (value >> 3) & 3u;
            const bool src_pitch = ((value >> 7) & 1u) != 0;
            const bool dst_pitch = ((value >> 8) & 1u) != 0;
            const bool multi_line = ((value >> 9) & 1u) != 0;
            const bool remap = ((value >> 10) & 1u) != 0;
            auto read_guest = [&](uint64_t gva, uint8_t* dst, size_t len) -> size_t {
                size_t done = 0;
                if (gpu_va_span_fn_ != nullptr) {
                    while (done < len) {
                        uint64_t contig = 0;
                        const uint8_t* p = gpu_va_span_fn_(gva + done, &contig, gpu_va_span_user_);
                        if (!p || contig == 0) break;
                        const size_t chunk = (len - done < contig) ? (len - done) : static_cast<size_t>(contig);
                        std::memcpy(dst + done, p, chunk);
                        done += chunk;
                    }
                    return done;
                }
                while (done < len) {
                    const uint64_t cur = gva + done;
                    const size_t rem = 0x1000u - static_cast<size_t>(cur & 0xFFFu);
                    const size_t chunk = (len - done < rem) ? (len - done) : rem;
                    const uint8_t* p = gpu_va_fn_(cur, gpu_va_user_);
                    if (!p) break;
                    std::memcpy(dst + done, p, chunk);
                    done += chunk;
                }
                return done;
            };
            auto note_tex_inval = [&](uint64_t gva, uint64_t sz) {
                if (gva >= 0x100000ull && sz > 0 && dma_tex_invalidations_.size() < 16384u) {
                    dma_tex_invalidations_.push_back({gva, sz});
                }
            };
            if (xfer != 0u && dma_line_len_ > 0 && gpu_va_fn_ != nullptr) {
                const uint32_t remap_dst_x = dma_remap_[2] & 7u;
                const uint32_t remap_comp_sz = ((dma_remap_[2] >> 16) & 3u) + 1u;
                const uint32_t remap_num_dst = ((dma_remap_[2] >> 24) & 3u) + 1u;
                if (!multi_line && remap && remap_dst_x == 4u) {
                    // BufferClear (CONST_A)
                    const uint64_t total_bytes = static_cast<uint64_t>(dma_line_len_) * remap_comp_sz;
                    if (total_bytes > 0 && total_bytes <= 64ull * 1024 * 1024) {
                        const uint32_t val = dma_remap_[0];
                        bool queued_gpu_clear = false;
                        if (gpu_copies_.size() < 16384u) {
                            GpuCopyPacket gp{};
                            gp.before_pass_index = CurrentBeforePassIndex();
                            gp.before_compute_index = static_cast<uint32_t>(computes_.size());
                            gp.kind = GpuCopyKind::DmaBufferClear;
                            gp.dst_va = dma_dst_addr_;
                            gp.copy_bytes = static_cast<uint32_t>(total_bytes);
                            gp.clear_value = (remap_comp_sz == 4u)
                                                 ? val
                                                 : ((remap_comp_sz == 2u)
                                                        ? ((val & 0xFFFFu) | ((val & 0xFFFFu) << 16))
                                                        : ((val & 0xFFu) * 0x01010101u));
                            gpu_copies_.push_back(gp);
                            queued_gpu_clear = true;
                            if (!passes_.empty() &&
                                (passes_.back().draw_count > 0u || passes_.back().clear_on_load ||
                                 passes_.back().rt_clear_mask != 0u || passes_.back().clear_depth_on_load ||
                                 passes_.back().clear_stencil_on_load || passes_.back().clear_rect_count > 0u)) {
                                current_rt_set_hash_ = 0;
                            }
                        }
                        // GPU-timeline CmdFillBuffer is authoritative for GPU-owned SSBOs:
                        // never mutate guest RAM out-of-order or falsely dirty-mark GPU-owned pages!
                        const bool skip_guest_wr =
                            queued_gpu_clear && IsInsideGpuWrittenSsbo(dma_dst_addr_, total_bytes);
                        if (!skip_guest_wr) {
                            FillGuestBytes(dma_dst_addr_, total_bytes, val, remap_comp_sz);
                        }
                        InvalidateGuestCbuf(dma_dst_addr_, total_bytes);
                        note_tex_inval(dma_dst_addr_, total_bytes);
                        ++dma_buf_clear_count_;
                        ++dma_copies_executed_;
                    }
                } else if (!multi_line && !remap && dma_line_len_ <= 64u * 1024u * 1024u) {
                    bool queued_gpu_copy = false;
                    if (dma_src_addr_ >= 0x100000ull && dma_dst_addr_ >= 0x100000ull && gpu_copies_.size() < 16384u) {
                        GpuCopyPacket gp{};
                        gp.before_pass_index = CurrentBeforePassIndex();
                        gp.before_compute_index = static_cast<uint32_t>(computes_.size());
                        gp.kind = GpuCopyKind::DmaBufferCopy;
                        gp.src_va = dma_src_addr_;
                        gp.dst_va = dma_dst_addr_;
                        gp.copy_bytes = dma_line_len_;
                        gpu_copies_.push_back(gp);
                        if (gp.copy_bytes >= 4u && gp.copy_bytes <= 2097152u) {
                            channels_[cur_channel_].producer_mask |= kProdDmaReadback;
                        }
                        queued_gpu_copy = true;
                        if (!passes_.empty() &&
                            (passes_.back().draw_count > 0u || passes_.back().clear_on_load ||
                             passes_.back().rt_clear_mask != 0u || passes_.back().clear_depth_on_load ||
                             passes_.back().clear_stencil_on_load || passes_.back().clear_rect_count > 0u)) {
                            current_rt_set_hash_ = 0;
                        }
                    }
                    MarkInlineCbuf(dma_dst_addr_, dma_line_len_);
                    // Skip guest RAM memcpy whenever src is a GPU-written SSBO: guest RAM at src is
                    // stale relative to ssbo_pool_, so copying src->dst on CPU would clobber dst (e.g.
                    // a fresh GPU->CPU readback buffer) while the authoritative GPU vkCmdCopyBuffer is
                    // queued. CPU staging -> GPU SSBO copies (src not GPU-written) still land in RAM.
                    const bool skip_guest_copy =
                        queued_gpu_copy &&
                        IsInsideGpuWrittenSsbo(dma_src_addr_, dma_line_len_);
                    if (skip_guest_copy && queued_gpu_copy && !gpu_copies_.empty()) {
                        gpu_copies_.back().skip_cpu_copy = 1u;
                    }
                    size_t done = skip_guest_copy ? dma_line_len_ : 0u;
                    if (!skip_guest_copy && gpu_va_span_fn_ != nullptr) {
                        while (done < dma_line_len_) {
                            uint64_t sc = 0, dc = 0;
                            const uint8_t* sp = gpu_va_span_fn_(dma_src_addr_ + done, &sc, gpu_va_span_user_);
                            uint8_t* dp = gpu_va_span_fn_(dma_dst_addr_ + done, &dc, gpu_va_span_user_);
                            if (!sp || !dp || sc == 0 || dc == 0) break;
                            size_t chunk = dma_line_len_ - done;
                            if (sc < chunk) chunk = static_cast<size_t>(sc);
                            if (dc < chunk) chunk = static_cast<size_t>(dc);
                            std::memcpy(dp, sp, chunk);
                            MarkDirtyHostPtr(dp, chunk);
                            done += chunk;
                        }
                    } else if (!skip_guest_copy) {
                        while (done < dma_line_len_) {
                            const uint64_t sg = dma_src_addr_ + done;
                            const uint64_t dg = dma_dst_addr_ + done;
                            const size_t sr = 0x1000u - static_cast<size_t>(sg & 0xFFFu);
                            const size_t dr = 0x1000u - static_cast<size_t>(dg & 0xFFFu);
                            size_t chunk = dma_line_len_ - done;
                            if (sr < chunk) chunk = sr;
                            if (dr < chunk) chunk = dr;
                            const uint8_t* sp = gpu_va_fn_(sg, gpu_va_user_);
                            uint8_t* dp = gpu_va_fn_(dg, gpu_va_user_);
                            if (!sp || !dp) break;
                            std::memcpy(dp, sp, chunk);
                            MarkDirtyHostPtr(dp, chunk);
                            done += chunk;
                        }
                    }
                    if (done > 0) {
                        InvalidateGuestCbuf(dma_dst_addr_, done);
                        note_tex_inval(dma_dst_addr_, done);
                        ++dma_copies_executed_;
                    }
                } else if (multi_line && src_pitch && dst_pitch && !remap) {
                    const uint32_t lines = dma_line_count_ > 0 ? dma_line_count_ : 1u;
                    if (dma_line_len_ <= 16u * 1024u * 1024u && lines <= 16384u) {
                        const uint64_t ssz_pre = static_cast<uint64_t>(lines) * (dma_pitch_in_ > 0 ? dma_pitch_in_ : dma_line_len_);
                        const uint64_t dsz_pre = static_cast<uint64_t>(lines) * (dma_pitch_out_ > 0 ? dma_pitch_out_ : dma_line_len_);
                        MarkInlineCbuf(dma_dst_addr_, dsz_pre);
                        bool queued_gpu_copy = false;
                        if (dma_src_addr_ >= 0x100000ull && dma_dst_addr_ >= 0x100000ull &&
                            (MayTouchGpuWrittenSsbo(dma_dst_addr_, dsz_pre) ||
                             MayTouchGpuWrittenSsbo(dma_src_addr_, ssz_pre))) {
                            if (lines == 1u || (dma_pitch_in_ == dma_line_len_ && dma_pitch_out_ == dma_line_len_)) {
                                if (gpu_copies_.size() < 4096u) {
                                    GpuCopyPacket gp{};
                                    gp.before_pass_index = CurrentBeforePassIndex();
                                    gp.before_compute_index = static_cast<uint32_t>(computes_.size());
                                    gp.kind = GpuCopyKind::DmaBufferCopy;
                                    gp.src_va = dma_src_addr_;
                                    gp.dst_va = dma_dst_addr_;
                                    gp.copy_bytes = dma_line_len_ * lines;
                                    gpu_copies_.push_back(gp);
                                    if (gp.copy_bytes >= 4u && gp.copy_bytes <= 2097152u) {
                                        channels_[cur_channel_].producer_mask |= kProdDmaReadback;
                                    }
                                    queued_gpu_copy = true;
                                }
                            } else {
                                for (uint32_t ly = 0; ly < lines && gpu_copies_.size() < 4096u; ++ly) {
                                    GpuCopyPacket gp{};
                                    gp.before_pass_index = CurrentBeforePassIndex();
                                    gp.before_compute_index = static_cast<uint32_t>(computes_.size());
                                    gp.kind = GpuCopyKind::DmaBufferCopy;
                                    gp.src_va = dma_src_addr_ + static_cast<uint64_t>(ly) * dma_pitch_in_;
                                    gp.dst_va = dma_dst_addr_ + static_cast<uint64_t>(ly) * dma_pitch_out_;
                                    gp.copy_bytes = dma_line_len_;
                                    gpu_copies_.push_back(gp);
                                    if (gp.copy_bytes >= 4u && gp.copy_bytes <= 2097152u) {
                                        channels_[cur_channel_].producer_mask |= kProdDmaReadback;
                                    }
                                    queued_gpu_copy = true;
                                }
                            }
                        }
                        const bool skip_guest_ml =
                            queued_gpu_copy && IsInsideGpuWrittenSsbo(dma_src_addr_, ssz_pre);
                        if (skip_guest_ml && queued_gpu_copy) {
                            for (size_t gi = gpu_copies_.size(); gi > 0u; --gi) {
                                auto& g = gpu_copies_[gi - 1u];
                                if (g.kind != GpuCopyKind::DmaBufferCopy ||
                                    g.before_compute_index != static_cast<uint32_t>(computes_.size())) break;
                                g.skip_cpu_copy = 1u;
                            }
                        }
                        if (!skip_guest_ml) {
                            for (uint32_t ly = 0; ly < lines; ++ly) {
                                const uint64_t sbase = dma_src_addr_ + static_cast<uint64_t>(ly) * dma_pitch_in_;
                                const uint64_t dbase = dma_dst_addr_ + static_cast<uint64_t>(ly) * dma_pitch_out_;
                                size_t done = 0;
                                while (done < dma_line_len_) {
                                    const uint64_t sg = sbase + done;
                                    const uint64_t dg = dbase + done;
                                    const size_t sr = 0x1000u - static_cast<size_t>(sg & 0xFFFu);
                                    const size_t dr = 0x1000u - static_cast<size_t>(dg & 0xFFFu);
                                    size_t chunk = dma_line_len_ - done;
                                    if (sr < chunk) chunk = sr;
                                    if (dr < chunk) chunk = dr;
                                    const uint8_t* sp = gpu_va_fn_(sg, gpu_va_user_);
                                    uint8_t* dp = gpu_va_fn_(dg, gpu_va_user_);
                                    if (!sp || !dp) break;
                                    std::memcpy(dp, sp, chunk);
                                    MarkDirtyHostPtr(dp, chunk);
                                    done += chunk;
                                }
                            }
                        }
                        const uint64_t dsz = static_cast<uint64_t>(lines) * (dma_pitch_out_ > 0 ? dma_pitch_out_ : dma_line_len_);
                        InvalidateGuestCbuf(dma_dst_addr_, dsz);
                        note_tex_inval(dma_dst_addr_, dsz);
                        ++dma_copies_executed_;
                    }
                } else if (multi_line && src_pitch && !dst_pitch) {
                    // CopyPitchToBlockLinear (Switch 2 streamed textures, VT tiles, UI/font atlases!)
                    const uint32_t base_bpp = remap ? (remap_num_dst * remap_comp_sz) : 1u;
                    const uint32_t dw = dma_dst_params_[1];
                    const uint32_t dh = dma_dst_params_[2];
                    const uint32_t dx = dma_dst_params_[5] & 0xFFFFu;
                    const uint32_t dy = (dma_dst_params_[5] >> 16) & 0xFFFFu;
                    const uint32_t dbh = 1u << ((dma_dst_params_[0] >> 4) & 0xFu);
                    const uint32_t lines = dma_line_count_ > 0 ? dma_line_count_ : 1u;
                    const uint32_t spitch = dma_pitch_in_ > 0 ? dma_pitch_in_ : (dma_line_len_ * base_bpp);
                    const size_t src_bytes = static_cast<size_t>(spitch) * lines;
                    const size_t dst_bytes = BlockLinearSize(dw, dh, base_bpp, dbh);
                    if (dw > 0 && dh > 0 && dw <= 16384u && dh <= 16384u &&
                        src_bytes > 0 && src_bytes <= 32ull * 1024 * 1024 &&
                        dst_bytes > 0 && dst_bytes <= 32ull * 1024 * 1024) {
                        ScopedDmaScratch s_src, s_dst;
                        if (s_src.Acquire(dma_scratch_src_, src_bytes) &&
                            s_dst.Acquire(dma_scratch_dst_, dst_bytes)) {
                            read_guest(dma_src_addr_, s_src.ptr, src_bytes);
                            // Preserve existing dst surface bytes if copying a subrect
                            if (dx != 0 || dy != 0 || dma_line_len_ < dw || lines < dh) {
                                read_guest(dma_dst_addr_, s_dst.ptr, dst_bytes);
                            } else if (!s_dst.mapped) {
                                std::memset(s_dst.ptr, 0, dst_bytes);
                            }
                            SwizzleSubrect(s_dst.ptr, dst_bytes, s_src.ptr, src_bytes,
                                           base_bpp, dw, dh, dx, dy, dma_line_len_, lines, dbh, spitch,
                                           IsMaxwellGob());
                            WriteGuestBytes(dma_dst_addr_, s_dst.ptr, dst_bytes);
                            InvalidateGuestCbuf(dma_dst_addr_, dst_bytes);
                            note_tex_inval(dma_dst_addr_, dst_bytes);
                            if (dx == 0u && dy == 0u && dma_line_len_ * 2u >= dw && lines * 2u >= dh &&
                                dma_dst_addr_ >= 0x100000ull && dst_bytes > 0u &&
                                dma_cpu_tex_uploads_.size() < 16384u) {
                                dma_cpu_tex_uploads_.push_back({dma_dst_addr_, dst_bytes});
                            }
                            ++dma_pitch_to_bl_count_;
                            ++dma_copies_executed_;
                        }
                    }
                } else if (multi_line && !src_pitch && dst_pitch) {
                    // CopyBlockLinearToPitch: queue GPU-side ImageToBuffer readback for GPU-resident
                    // sources (rt_pool_ / vol_pool_), and also run SW deswizzle for CPU-resident textures.
                    const uint32_t base_bpp = remap ? (remap_num_dst * remap_comp_sz) : 1u;
                    const uint32_t sw = dma_src_params_[1];
                    const uint32_t sh = dma_src_params_[2];
                    const uint32_t sd = dma_src_params_[3] > 0u ? dma_src_params_[3] : 1u;
                    const uint32_t slayer = dma_src_params_[4];
                    const uint32_t sx = dma_src_params_[5] & 0xFFFFu;
                    const uint32_t sy = (dma_src_params_[5] >> 16) & 0xFFFFu;
                    const uint32_t sbh = 1u << ((dma_src_params_[0] >> 4) & 0xFu);
                    const uint32_t lines = dma_line_count_ > 0 ? dma_line_count_ : 1u;
                    const int32_t spitch_out = static_cast<int32_t>(dma_pitch_out_);
                    const uint32_t abs_pitch = spitch_out < 0 ? static_cast<uint32_t>(-spitch_out)
                                                              : static_cast<uint32_t>(spitch_out);
                    const uint32_t dpitch = abs_pitch > 0 ? abs_pitch : (dma_line_len_ * base_bpp);
                    uint32_t eff_sbh = sbh > 0 ? sbh : 1u;
                    while (eff_sbh > 1u && sh <= (eff_sbh >> 1) * 8u) eff_sbh >>= 1;
                    const size_t src_bytes = BlockLinearSize(sw, sh, base_bpp, eff_sbh);
                    const size_t dst_bytes = static_cast<size_t>(dpitch) * lines;
                    if (dma_src_addr_ >= 0x100000ull && dma_dst_addr_ >= 0x100000ull &&
                        sw > 0 && sh > 0 && lines > 0 && dma_line_len_ > 0 &&
                        gpu_copies_.size() < 4096u) {
                        GpuCopyPacket gp{};
                        gp.before_pass_index = CurrentBeforePassIndex();
                        gp.before_compute_index = static_cast<uint32_t>(computes_.size());
                        gp.kind = GpuCopyKind::DmaImageToBuffer;
                        gp.dst_linear = 1u;
                        gp.dst_pitch = dpitch;
                        gp.src_layer = static_cast<uint16_t>(slayer & 0xFFFFu);
                        gp.src_va = dma_src_addr_;
                        gp.dst_va = dma_dst_addr_;
                        gp.src_w = sw;
                        gp.src_h = sh;
                        gp.dst_w = dma_line_len_;
                        gp.dst_h = lines;
                        gp.sx0 = static_cast<int32_t>(sx);
                        gp.sy0 = static_cast<int32_t>(sy);
                        gp.sx1 = static_cast<int32_t>(sx + dma_line_len_);
                        gp.sy1 = static_cast<int32_t>(sy + lines);
                        gp.dx0 = 0;
                        gp.dy0 = 0;
                        gp.dx1 = static_cast<int32_t>(dma_line_len_);
                        gp.dy1 = static_cast<int32_t>(lines);
                        gp.bpp = base_bpp;
                        gpu_copies_.push_back(gp);
                        channels_[cur_channel_].producer_mask |= kProdDmaReadback;
                        if (!passes_.empty() &&
                            (passes_.back().draw_count > 0u || passes_.back().clear_on_load ||
                             passes_.back().rt_clear_mask != 0u || passes_.back().clear_depth_on_load ||
                             passes_.back().clear_stencil_on_load || passes_.back().clear_rect_count > 0u)) {
                            current_rt_set_hash_ = 0;
                        }
                    }
                    bool src_on_gpu = false;
                    for (const auto& ps : passes_) {
                        if (ps.draw_count == 0 && ps.rt_clear_mask == 0 && !ps.clear_depth_on_load && !ps.clear_stencil_on_load && ps.clear_rect_count == 0u) continue;
                        for (uint32_t ri = 0; ri < ps.rt_count && ri < 8u; ++ri) {
                            const uint64_t rva = (ri == 0 && ps.rt_vas[0] == 0) ? ps.rt_va : ps.rt_vas[ri];
                            if (rva == dma_src_addr_) src_on_gpu = true;
                            else if (ps.rt_depth > 1u && ps.rt_layer_stride > 0u && dma_src_addr_ >= rva &&
                                     dma_src_addr_ < rva + static_cast<uint64_t>(ps.rt_depth) * ps.rt_layer_stride) {
                                src_on_gpu = true;
                            }
                        }
                        if (ps.zeta_va == dma_src_addr_) src_on_gpu = true;
                    }
                    if (!src_on_gpu && sw > 0 && sh > 0 && sw <= 16384u && sh <= 16384u &&
                        src_bytes > 0 && src_bytes <= 32ull * 1024 * 1024 &&
                        dst_bytes > 0 && dst_bytes <= 32ull * 1024 * 1024) {
                        const uint64_t src_layer_va =
                            (slayer > 0u && sd > 1u)
                                ? (dma_src_addr_ + static_cast<uint64_t>(slayer) * src_bytes)
                                : dma_src_addr_;
                        ScopedDmaScratch s_src, s_dst;
                        if (s_src.Acquire(dma_scratch_src_, src_bytes) &&
                            s_dst.Acquire(dma_scratch_dst_, dst_bytes, /*zero=*/true)) {
                            read_guest(src_layer_va, s_src.ptr, src_bytes);
                            UnswizzleSubrect(s_dst.ptr, dst_bytes, s_src.ptr, src_bytes,
                                             base_bpp, sw, sh, sx, sy, dma_line_len_, lines, eff_sbh, dpitch,
                                             IsMaxwellGob());
                            WriteGuestBytes(dma_dst_addr_, s_dst.ptr, dst_bytes);
                            InvalidateGuestCbuf(dma_dst_addr_, dst_bytes);
                            note_tex_inval(dma_dst_addr_, dst_bytes);
                            ++dma_copies_executed_;
                        }
                    }
                } else if (multi_line && !src_pitch && !dst_pitch) {
                    // CopyBlockLinearToBlockLinear
                    const uint32_t base_bpp = remap ? (remap_num_dst * remap_comp_sz) : 1u;
                    const uint32_t sw = dma_src_params_[1];
                    const uint32_t sh = dma_src_params_[2];
                    const uint32_t sx = dma_src_params_[5] & 0xFFFFu;
                    const uint32_t sy = (dma_src_params_[5] >> 16) & 0xFFFFu;
                    const uint32_t sbh = 1u << ((dma_src_params_[0] >> 4) & 0xFu);
                    const uint32_t dw = dma_dst_params_[1];
                    const uint32_t dh = dma_dst_params_[2];
                    const uint32_t dx = dma_dst_params_[5] & 0xFFFFu;
                    const uint32_t dy = (dma_dst_params_[5] >> 16) & 0xFFFFu;
                    const uint32_t dbh = 1u << ((dma_dst_params_[0] >> 4) & 0xFu);
                    const uint32_t lines = dma_line_count_ > 0 ? dma_line_count_ : 1u;
                    const uint32_t mid_pitch = dma_line_len_ * base_bpp;
                    const size_t src_bytes = BlockLinearSize(sw, sh, base_bpp, sbh);
                    const size_t dst_bytes = BlockLinearSize(dw, dh, base_bpp, dbh);
                    const size_t mid_bytes = static_cast<size_t>(mid_pitch) * lines;
                    if (dma_src_addr_ >= 0x100000ull && dma_dst_addr_ >= 0x100000ull &&
                        sw > 0 && sh > 0 && dw > 0 && dh > 0 && lines > 0 && dma_line_len_ > 0 &&
                        gpu_copies_.size() < 2048u) {
                        GpuCopyPacket gp{};
                        gp.before_pass_index = CurrentBeforePassIndex();
                        gp.before_compute_index = static_cast<uint32_t>(computes_.size());
                        gp.kind = GpuCopyKind::DmaImageCopy;
                        gp.src_layer = static_cast<uint16_t>(dma_src_params_[4] & 0xFFFFu);
                        gp.dst_layer = static_cast<uint16_t>(dma_dst_params_[4] & 0xFFFFu);
                        gp.src_va = dma_src_addr_;
                        gp.dst_va = dma_dst_addr_;
                        gp.src_w = sw;
                        gp.src_h = sh;
                        gp.dst_w = dw;
                        gp.dst_h = dh;
                        gp.sx0 = static_cast<int32_t>(sx);
                        gp.sy0 = static_cast<int32_t>(sy);
                        gp.sx1 = static_cast<int32_t>(sx + dma_line_len_);
                        gp.sy1 = static_cast<int32_t>(sy + lines);
                        gp.dx0 = static_cast<int32_t>(dx);
                        gp.dy0 = static_cast<int32_t>(dy);
                        gp.dx1 = static_cast<int32_t>(dx + dma_line_len_);
                        gp.dy1 = static_cast<int32_t>(dy + lines);
                        gp.bpp = base_bpp;
                        gpu_copies_.push_back(gp);
                        if (!passes_.empty() &&
                            (passes_.back().draw_count > 0u || passes_.back().clear_on_load ||
                             passes_.back().rt_clear_mask != 0u || passes_.back().clear_depth_on_load ||
                             passes_.back().clear_stencil_on_load || passes_.back().clear_rect_count > 0u)) {
                            current_rt_set_hash_ = 0;
                        }
                    }
                    constexpr size_t kMaxSwBlBytes = 32ull * 1024 * 1024;
                    const bool identical_full_bl =
                        !remap && sw == dw && sh == dh && sbh == dbh &&
                        sx == 0u && sy == 0u && dx == 0u && dy == 0u &&
                        dma_line_len_ == dw && lines == dh &&
                        src_bytes == dst_bytes && src_bytes > 0 && src_bytes <= kMaxSwBlBytes;
                    if (identical_full_bl) {
                        size_t done = 0;
                        if (gpu_va_span_fn_ != nullptr) {
                            while (done < src_bytes) {
                                uint64_t sc = 0, dc = 0;
                                const uint8_t* sp = gpu_va_span_fn_(dma_src_addr_ + done, &sc, gpu_va_span_user_);
                                uint8_t* dp = gpu_va_span_fn_(dma_dst_addr_ + done, &dc, gpu_va_span_user_);
                                if (!sp || !dp || sc == 0 || dc == 0) break;
                                size_t chunk = src_bytes - done;
                                if (sc < chunk) chunk = static_cast<size_t>(sc);
                                if (dc < chunk) chunk = static_cast<size_t>(dc);
                                std::memcpy(dp, sp, chunk);
                                MarkDirtyHostPtr(dp, chunk);
                                done += chunk;
                            }
                        } else if (gpu_va_fn_ != nullptr) {
                            while (done < src_bytes) {
                                const uint64_t sg = dma_src_addr_ + done;
                                const uint64_t dg = dma_dst_addr_ + done;
                                const size_t sr = 0x1000u - static_cast<size_t>(sg & 0xFFFu);
                                const size_t dr = 0x1000u - static_cast<size_t>(dg & 0xFFFu);
                                size_t chunk = src_bytes - done;
                                if (sr < chunk) chunk = sr;
                                if (dr < chunk) chunk = dr;
                                const uint8_t* sp = gpu_va_fn_(sg, gpu_va_user_);
                                uint8_t* dp = gpu_va_fn_(dg, gpu_va_user_);
                                if (!sp || !dp) break;
                                std::memcpy(dp, sp, chunk);
                                MarkDirtyHostPtr(dp, chunk);
                                done += chunk;
                            }
                        }
                        InvalidateGuestCbuf(dma_dst_addr_, dst_bytes);
                        note_tex_inval(dma_dst_addr_, dst_bytes);
                        ++dma_bl_to_bl_count_;
                        ++dma_copies_executed_;
                    } else if (sw > 0 && sh > 0 && dw > 0 && dh > 0 &&
                        src_bytes > 0 && src_bytes <= kMaxSwBlBytes &&
                        dst_bytes > 0 && dst_bytes <= kMaxSwBlBytes &&
                        mid_bytes > 0 && mid_bytes <= kMaxSwBlBytes) {
                        ScopedDmaScratch s_mid, s_src, s_dst;
                        if (s_mid.Acquire(dma_scratch_mid_, mid_bytes, /*zero=*/true) &&
                            s_src.Acquire(dma_scratch_src_, src_bytes) &&
                            s_dst.Acquire(dma_scratch_dst_, dst_bytes)) {
                            read_guest(dma_src_addr_, s_src.ptr, src_bytes);
                            const bool dma_maxwell_gob = IsMaxwellGob();
                            UnswizzleSubrect(s_mid.ptr, mid_bytes, s_src.ptr, src_bytes,
                                             base_bpp, sw, sh, sx, sy, dma_line_len_, lines, sbh, mid_pitch,
                                             dma_maxwell_gob);
                            if (dx != 0 || dy != 0 || dma_line_len_ < dw || lines < dh) {
                                read_guest(dma_dst_addr_, s_dst.ptr, dst_bytes);
                            } else if (!s_dst.mapped) {
                                std::memset(s_dst.ptr, 0, dst_bytes);
                            }
                            SwizzleSubrect(s_dst.ptr, dst_bytes, s_mid.ptr, mid_bytes,
                                           base_bpp, dw, dh, dx, dy, dma_line_len_, lines, dbh, mid_pitch,
                                           dma_maxwell_gob);
                            WriteGuestBytes(dma_dst_addr_, s_dst.ptr, dst_bytes);
                            InvalidateGuestCbuf(dma_dst_addr_, dst_bytes);
                            note_tex_inval(dma_dst_addr_, dst_bytes);
                            ++dma_bl_to_bl_count_;
                            ++dma_copies_executed_;
                        }
                    }
                }
            }
            if (sem_type == 1u || sem_type == 2u) {
                ReleaseSemaphore(dma_sem_addr_, dma_sem_payload_, sem_type == 2u);
            }
        }
        return;
    }
    // Inline I2M / Engine Upload (0x60..0x6D) on Maxwell3D (subch 0), KeplerCompute (subch 1), KeplerMemory (subch 2/3)
    if (subchannel < 8u && method >= 0x60u && method <= 0x6Du) {
        auto& u = upload_[subchannel];
        if (subchannel == 0 && method < kNumRegs) regs_[method] = value;
        else if (subchannel == 1 && method < 0x800u) compute_regs_[method] = value;
        if (method == 0x60u) u.line_len = value;
        else if (method == 0x61u) u.line_count = value;
        else if (method == 0x62u) u.dst_addr = (u.dst_addr & 0xFFFFFFFFull) | (static_cast<uint64_t>(value) << 32);
        else if (method == 0x63u) u.dst_addr = (u.dst_addr & 0xFFFFFFFF00000000ull) | value;
        else if (method == 0x64u) u.dst_pitch = value;
        else if (method == 0x6Cu) { // exec_upload
            u.linear = (value & 1u) != 0;
            u.cur_line = 0;
            u.line_off = 0;
            u.cached_dst = nullptr;
            u.cached_contig = 0;
            u.inv_sent = false;
            u.may_hit_ssbo = false;
            u.active = u.linear && u.line_len > 0 && u.line_len <= 16u * 1024u * 1024u;
            if (!u.linear) {
                static uint32_t s_bl_i2m = 0;
                if (s_bl_i2m < 12u) {
                    ++s_bl_i2m;
                    platform::Log("stage1: I2M_BL subch=%u dst=0x%llx len=%u lines=%u val=0x%x",
                                  subchannel, static_cast<unsigned long long>(u.dst_addr), u.line_len, u.line_count, value);
                }
            }
            if (u.active) {
                ++i2m_uploads_executed_;
                const uint32_t lines = u.line_count > 0 ? u.line_count : 1u;
                const uint32_t pitch = u.dst_pitch > 0 ? u.dst_pitch : u.line_len;
                const uint64_t total_span = (lines > 1u)
                    ? (static_cast<uint64_t>(lines - 1u) * pitch + u.line_len)
                    : static_cast<uint64_t>(u.line_len);
                u.may_hit_ssbo = MayTouchGpuWrittenSsbo(u.dst_addr, total_span);
                MarkInlineCbuf(u.dst_addr, total_span);
                InvalidateGuestCbuf(u.dst_addr, total_span);
                if (u.dst_addr >= 0x100000ull && total_span > 0 && dma_tex_invalidations_.size() < 4096u) {
                    dma_tex_invalidations_.push_back({u.dst_addr, total_span});
                }
                u.inv_sent = true;
                if (gpu_va_span_fn_ != nullptr) {
                    uint64_t contig = 0;
                    u.cached_dst = gpu_va_span_fn_(u.dst_addr, &contig, gpu_va_span_user_);
                    u.cached_contig = (u.cached_dst != nullptr) ? contig : 0ull;
                }
            }
        } else if (method == 0x6Du) { // data_upload
            if (u.active) {
                const uint32_t lines = u.line_count > 0 ? u.line_count : 1u;
                if (u.cur_line < lines) {
                    const uint32_t rem = u.line_len - u.line_off;
                    const uint32_t take = rem < 4u ? rem : 4u;
                    bool skip_guest_wr = false;
                    if (__builtin_expect(u.may_hit_ssbo, 0)) {
                        const uint32_t pitch = u.dst_pitch > 0 ? u.dst_pitch : u.line_len;
                        const uint64_t gva = u.dst_addr + static_cast<uint64_t>(u.cur_line) * pitch + u.line_off;
                        const bool rec = RecordInlineSsboWrite(gva, &value, take);
                        skip_guest_wr = rec && (!passes_.empty() || !computes_.empty()) && IsInsideGpuWrittenSsbo(gva, take);
                    }
                    if (!skip_guest_wr) {
                        if (u.cached_dst != nullptr && u.cached_contig >= take) {
                            std::memcpy(u.cached_dst, &value, take);
                            MarkDirtyHostPtr(u.cached_dst, take);
                            u.cached_dst += take;
                            u.cached_contig -= take;
                        } else {
                            const uint32_t pitch = u.dst_pitch > 0 ? u.dst_pitch : u.line_len;
                            const uint64_t gva = u.dst_addr + static_cast<uint64_t>(u.cur_line) * pitch + u.line_off;
                            if (gpu_va_span_fn_ != nullptr) {
                                uint64_t contig = 0;
                                uint8_t* ptr = gpu_va_span_fn_(gva, &contig, gpu_va_span_user_);
                                if (ptr != nullptr && contig >= take) {
                                    std::memcpy(ptr, &value, take);
                                    MarkDirtyHostPtr(ptr, take);
                                    u.cached_dst = ptr + take;
                                    u.cached_contig = contig - take;
                                } else {
                                    WriteGuestBytes(gva, &value, take);
                                    u.cached_dst = nullptr;
                                    u.cached_contig = 0;
                                }
                            } else {
                                WriteGuestBytes(gva, &value, take);
                            }
                            if (!u.inv_sent) InvalidateGuestCbuf(gva, take);
                        }
                    } else {
                        u.cached_dst = nullptr;
                        u.cached_contig = 0;
                    }
                    u.line_off += take;
                    if (u.line_off >= u.line_len) {
                        u.line_off = 0;
                        ++u.cur_line;
                        u.cached_dst = nullptr;
                        u.cached_contig = 0;
                        if (u.cur_line >= lines) u.active = false;
                    }
                }
            }
        }
        return;
    }
    if (subchannel == 0) {
        if (method == kM3dMmeCodePtr) {
            const uint64_t off = IsMaxwell3D() ? static_cast<uint64_t>(value)
                                               : (static_cast<uint64_t>(value) * 3u);
            mme_write_offset_ = off < mme_code_ram_.size() ? static_cast<uint32_t>(off)
                                                           : static_cast<uint32_t>(mme_code_ram_.size());
            return;
        }
        if (method == kM3dMmeCodeData) {
            if (mme_write_offset_ < mme_code_ram_.size()) {
                mme_code_ram_[mme_write_offset_++] = value;
                ++stats_.mme_code_words;
                mme_dirty_ = true;
                compute_on3d_dirty_ = true;
            }
            return;
        }
        if (method == kM3dMmeBindPtr) {
            mme_bind_ptr_ = value;
            return;
        }
        if (method == kM3dMmeBindData) {
            if (mme_bind_ptr_ < 256u) {
                mme_positions_[mme_bind_ptr_++] = value;
                ++stats_.mme_binds;
                mme_dirty_ = true;
                compute_on3d_dirty_ = true;
            }
            return;
        }
    }
    if (method < kNumRegs) {
        regs_[method] = value;
        jit_ctx_.state_dirty_mask |= reg_dirty_bits_[method];
    }

    if (subchannel == 1u) {
        if (method == kM3dMmeCodePtr || method == kM3dMmeBindPtr) channels_[cur_channel_].compute_uploaded = true;
        if (method == kM3dMmeCodePtr) {
            const uint64_t off = static_cast<uint64_t>(value) * 3u;
            compute_mme_write_offset_ = off < compute_mme_code_ram_.size()
                                            ? static_cast<uint32_t>(off)
                                            : static_cast<uint32_t>(compute_mme_code_ram_.size());
            return;
        }
        if (method == kM3dMmeCodeData) {
            if (compute_mme_write_offset_ < compute_mme_code_ram_.size()) {
                compute_mme_code_ram_[compute_mme_write_offset_++] = value;
                compute_mme_dirty_ = true;
            }
            return;
        }
        if (method == kM3dMmeBindPtr) {
            compute_mme_bind_ptr_ = value;
            return;
        }
        if (method == kM3dMmeBindData) {
            if (compute_mme_bind_ptr_ < 256u) {
                compute_mme_positions_[compute_mme_bind_ptr_++] = value;
                compute_mme_dirty_ = true;
            }
            return;
        }
        if (method == tegra::kM3dBindlessTexCbSlot) {
            compute_tex_cb_index_ = value & 0x1Fu;
            return;
        }
        if (method < 0x800u) {
            compute_regs_[method] = value;
        }
        if (method == 0x107u) { // Inline QMD last word
            uint64_t qmd_gpu = 0;
            if (gpu_va_fn_ != nullptr) {
                qmd_gpu = ((static_cast<uint64_t>(compute_regs_[0xC6]) << 32) | compute_regs_[0xC7]) << 8;
                if (uint8_t* dst = gpu_va_fn_(qmd_gpu, gpu_va_user_)) {
                    std::memcpy(dst, &compute_regs_[0xC8], 64u * 4u);
                }
            }
            const uint32_t ctrl = compute_regs_[0xA7];
            const uint32_t dep_cnt = (compute_regs_[0xCC] >> 14) & 0xFFFFu;
            if ((ctrl & (1u << 24)) != 0u || (compute_regs_[0xCC] & (1u << 12)) == 0u || dep_cnt == 0u) {
                if (qmd_gpu >= 0x100000ull) {
                    SignalComputeQmd(qmd_gpu, 3u);
                } else {
                    EnqueueComputeQmd(&compute_regs_[0xC8]);
                }
            }
            return;
        }
        if (method == 0xAFu || method == 0xB0u) { // PCAS Launch / QMD Signal
            if (method == 0xAFu && IsMaxwellCompute()) {
                if (compute_regs_[0xAD] != 0 && gpu_va_fn_ != nullptr) {
                    const uint64_t qmd_gpu = static_cast<uint64_t>(compute_regs_[0xAD]) << 8;
                    uint32_t qmd[64]{};
                    if (const uint8_t* src = gpu_va_fn_(qmd_gpu, gpu_va_user_)) {
                        std::memcpy(qmd, src, sizeof(qmd));
                        EnqueueComputeQmd(qmd);
                    }
                }
                return;
            }
            const bool fire = (method == 0xAFu && (value & 2u) != 0) ||
                              (method == 0xB0u && ((value & 15u) >= 2u));
            if (fire && compute_regs_[0xAD] != 0 && gpu_va_fn_ != nullptr) {
                const uint64_t qmd_gpu = static_cast<uint64_t>(compute_regs_[0xAD]) << 8;
                const uint32_t sig_arg = (method == 0xAFu) ? 3u : value;
                SignalComputeQmd(qmd_gpu, sig_arg);
            }
            return;
        }
        if (method == 0x044u || method == 0x0A5u) {
            MarkComputeBarrier(1u);
            return;
        }
        if (method == 0x087u || method == 0x369u || method == 0x3DDu || method == 0x5A6u) {
            MarkComputeBarrier(2u);
            return;
        }
        if (method == 0x4A2u || method == 0x4CEu) {
            MarkComputeBarrier(3u);
            return;
        }
        if (method == 0x05Au) {
            if ((value & 3u) == 1u) MarkComputeBarrier(4u); // Acquire only (Release/Report does not stall SKED)
            return;
        }
        if (method == kM3dSemReport) {
            if ((value & 3u) == 1u) MarkComputeBarrier(4u);
            if ((value & 3u) == 0u || ((value & 3u) == 2u && ((value >> 23) & 0x1Fu) == 0u)) {
                const uint64_t sem_va = (static_cast<uint64_t>(compute_regs_[kM3dSemAddrHi]) << 32) |
                                        compute_regs_[kM3dSemAddrLo];
                ReleaseSemaphore(sem_va, compute_regs_[kM3dSemPayload], ((value >> 28) & 1u) == 0u);
            }
        }
        return;
    }

m3d_action_fast:
    // Inline constant-buffer upload words (writes directly into guest cbuf memory at regs_[kM3dCbAddr] + regs_[kM3dCbPos])
    if (method >= kM3dCbDataFirst && method <= kM3dCbDataLast) {
        WriteInlineCbufWord(value);
        return;
    }

    // Track Switch 2 native SM86 shader VAs: pipelines[stage].reserved[0..1] at base + 5 (hi8) / + 6 (lo32)
    if (method >= kM3dPipelineBase && method < kM3dPipelineBase + 6 * 0x10) {
        const uint32_t rel = method - kM3dPipelineBase;
        const uint32_t st = rel >> 4;
        const uint32_t word = rel & 0xFu;
        const uint32_t base = kM3dPipelineBase + st * 0x10;
        if (IsMaxwell3D()) {
            if (word == 1 && program_region_va_ >= 0x100000ull) {
                RecordShaderVa(st, program_region_va_ + static_cast<uint64_t>(regs_[base + 1]));
            }
        } else if (word == 6) {
            const uint64_t native_va =
                (static_cast<uint64_t>(regs_[base + 5] & 0xFFu) << 32) | regs_[base + 6];
            if (native_va >= 0x100000ull && (native_va & 0xFFFFFFFFull) != 0) {
                RecordShaderVa(st, native_va);
            }
        }
        return;
    }

    // Track RT[0..7] address/width/height/format/depth/base_layer changes (0x200..0x27F, stride 0x10)
    if (method >= kM3dRt0AddrHi && method < kM3dRt0AddrHi + 8u * 0x10u) {
        const uint32_t word = (method - kM3dRt0AddrHi) & 0xFu;
        if (word == 1u || word == 2u || word == 3u || word == 4u || word == 6u || word == 7u || word == 8u) {
            UpdateActiveRt();
        }
        return;
    }

    switch (method) {
    case kM3dRtControl:
        UpdateActiveRt();
        break;

    case 0x8C4u: // falcon[4] -> ProcessFirmwareCall4 (Maxwell3D shadow_scratch[0] = 1)
        regs_[0xD00u] = 1u;
        break;

    case kM3dProgramRegionLo:
        program_region_va_ = (static_cast<uint64_t>(regs_[kM3dProgramRegionHi]) << 32) | value;
        break;

    case kM3dTscPoolLo:
        tsc_pool_va_ = (static_cast<uint64_t>(regs_[kM3dTscPoolHi] & 0xFFu) << 32) | value;
        break;

    case kM3dTicPoolLo:
        tic_pool_va_ = (static_cast<uint64_t>(regs_[kM3dTicPoolHi] & 0xFFu) << 32) | value;
        break;

    case kM3dCbBindVs:
    case kM3dCbBindTe:
    case kM3dCbBindGs:
    case kM3dCbBindFs: {
        const uint32_t st_idx = (method == kM3dCbBindVs) ? 0u
                              : ((method == kM3dCbBindFs) ? 1u
                              : ((method == kM3dCbBindGs) ? 2u : 3u));
        const uint32_t slot = (value >> 4) & 0x1Fu;
        if (slot < 18u) {
            const uint32_t bit = 1u << slot;
            const uint64_t cb_va = (static_cast<uint64_t>(regs_[kM3dCbAddrHi]) << 32) | regs_[kM3dCbAddrLo];
            const uint32_t cb_sz = regs_[kM3dCbSize];
            if ((value & 1u) != 0 && cb_va != 0) {
                const bool was_bound = (cbuf_bound_mask_[st_idx] & bit) != 0u;
                cbuf_bound_mask_[st_idx] |= bit;
                if (!was_bound || bound_cbuf_va_[st_idx][slot] != cb_va ||
                    bound_cbuf_size_[st_idx][slot] != cb_sz) {
                    IndexCbuf(st_idx, slot, cb_va, cb_sz);
                    bound_cbuf_va_[st_idx][slot] = cb_va;
                    bound_cbuf_size_[st_idx][slot] = cb_sz;
                    cbuf_dirty_mask_[st_idx] |= bit;
                    cbuf_tracked_size_[st_idx][slot] = 0;
                    if (IsInlineCbuf(cb_va)) cbuf_is_inline_mask_[st_idx] |= bit;
                    else cbuf_is_inline_mask_[st_idx] &= ~bit;
                    ++cbuf_ver_;
                }
            } else if ((cbuf_bound_mask_[st_idx] & bit) != 0u) {
                cbuf_bound_mask_[st_idx] &= ~bit;
                cbuf_dirty_mask_[st_idx] &= ~bit;
                OnCbufUnbound(st_idx, bit);
                cbuf_tracked_size_[st_idx][slot] = 0;
                cbuf_is_inline_mask_[st_idx] &= ~bit;
                bound_cbuf_va_[st_idx][slot] = 0;
                bound_cbuf_size_[st_idx][slot] = 0;
                cbuf_host_va_[st_idx][slot] = 0;
                ++cbuf_ver_;
            }
        }
        break;
    }

    case kM3dZetaAddrLo: {
        FlushActiveRt();
        const uint64_t z_va = (static_cast<uint64_t>(regs_[kM3dZetaAddrHi] & 0xFFu) << 32) | value;
        if (z_va != current_zeta_va_) {
            current_zeta_va_ = z_va;
            if (!passes_.empty() &&
                (passes_.back().draw_count > 0 || passes_.back().clear_depth_on_load ||
                 passes_.back().clear_stencil_on_load || passes_.back().clear_rect_count > 0u)) {
                StartNewPass(false, false);
            } else if (!passes_.empty()) {
                auto& pb = passes_.back();
                pb.zeta_va = ((regs_[tegra::kM3dZetaEnable] & 1u) != 0) ? z_va : 0ull;
                pb.zeta_fmt = (pb.zeta_va != 0ull) ? static_cast<uint8_t>(regs_[kM3dZetaFormat] & 0xFFu) : 0u;
                const uint32_t zw = regs_[kM3dZetaWidth];
                const uint32_t zh = regs_[kM3dZetaHeight];
                const uint32_t zd_raw = regs_[kM3dZetaDepth];
                const uint32_t zlayers = ((zd_raw >> 16) & 1u) ? 1u : ((zd_raw & 0xFFFFu) > 0u ? (zd_raw & 0xFFFFu) : 1u);
                pb.zeta_width = static_cast<uint16_t>(zw <= ParallelRecorder::kMaxRtDimW ? zw : ParallelRecorder::kMaxRtDimW);
                pb.zeta_height = static_cast<uint16_t>(zh <= ParallelRecorder::kMaxRtDimH ? zh : ParallelRecorder::kMaxRtDimH);
                pb.zeta_layers = static_cast<uint16_t>(zlayers <= 8u ? zlayers : 8u);
                pb.zeta_layer = static_cast<uint16_t>(regs_[kM3dZetaLayerOffset] & 0xFFFFu);
                if (pb.rt_va == 0 && pb.zeta_va != 0 && zw >= 16u && zh >= 16u) {
                    pb.width = pb.zeta_width;
                    pb.height = pb.zeta_height;
                }
            }
        }
        break;
    }

    case kM3dZetaLayerOffset: {
        FlushActiveRt();
        const uint16_t layer = static_cast<uint16_t>(value & 0xFFFFu);
        if (!passes_.empty() && passes_.back().zeta_layer != layer) {
            if (passes_.back().draw_count > 0 || passes_.back().clear_depth_on_load ||
                passes_.back().clear_stencil_on_load || passes_.back().clear_rect_count > 0u) {
                StartNewPass(false, false);
            } else {
                passes_.back().zeta_layer = layer;
            }
        }
        break;
    }

    case kM3dClearSurface: {
        MarkComputeBarrier(6u);
        if (__builtin_expect(channel_rt_stale_, 0)) {
            jit_ctx_.state_dirty_mask &= ~kDirtyRt;
            UpdateActiveRt();
        } else {
            FlushActiveRt();
        }
        ++stats_.clears;
        const uint32_t re_ovr = regs_[0x651u];
        const uint32_t re_mode = regs_[0x556u];
        if (re_ovr == 2u || (re_ovr == 0u && re_mode == 0u)) break;
        const bool zeta_en = (regs_[tegra::kM3dZetaEnable] & 1u) != 0;
        const uint32_t clr_layer = (value >> 10) & 0x7FFu;
        const bool clr_z = ((value & 1u) != 0) && zeta_en;
        const bool clr_s = ((value & 2u) != 0) && zeta_en;
        const uint32_t cmask = (value >> 2) & 0xFu;
        // LOAD_OP_CLEAR writes all 4 channels: require full RGBA (0xF) or RGB (0x7) so partial/alpha-only
        // channel clears never wipe untouched color channels via LOAD_OP_CLEAR.
        const bool clr_rgba = (cmask == 0xFu || cmask == 0x7u);
        const uint32_t clr_rt = (value >> 6) & 0xFu;
        // Respect Maxwell3D ClearControl (0x43E): bit 4=use_clear_rect, bit 8=use_scissor, bit 12=use_viewport_clip0.
        bool partial_scissor = false;
        uint32_t rtw = 0, rth = 0;
        (void)ActiveRt0Va(&rtw, &rth);
        uint32_t rx0 = 0u, ry0 = 0u, rx1 = rtw, ry1 = rth;
        const uint32_t cc = regs_[kM3dClearControl];
        const bool use_scissor = ((cc & (1u << 8)) != 0u) && ((regs_[kM3dScissor0Enable] & 1u) != 0u);
        if (use_scissor && rtw >= 16u && rth >= 16u) {
            const uint32_t sc_x0 = regs_[kM3dScissor0Horiz] & 0xFFFFu;
            const uint32_t sc_x1 = (regs_[kM3dScissor0Horiz] >> 16) & 0xFFFFu;
            const uint32_t sc_y0 = regs_[kM3dScissor0Vert] & 0xFFFFu;
            const uint32_t sc_y1 = (regs_[kM3dScissor0Vert] >> 16) & 0xFFFFu;
            if (sc_x0 > rx0) rx0 = sc_x0;
            if (sc_y0 > ry0) ry0 = sc_y0;
            if (sc_x1 < rx1) rx1 = sc_x1;
            if (sc_y1 < ry1) ry1 = sc_y1;
            // Dynamic-resolution RTs can be GOB-padded in Maxwell3D RT width/height (up to 64px x 8px),
            // so a (0,0)-(logical_w,logical_h) scissor covering within 1 GOB of (rtw,rth) is a full clear.
            const uint32_t gob_tol_x = (rtw >= 128u) ? 63u : 0u;
            const uint32_t gob_tol_y = (rth >= 64u) ? 7u : 0u;
            if (sc_x0 > 0u || sc_y0 > 0u || (sc_x1 + gob_tol_x) < rtw || (sc_y1 + gob_tol_y) < rth) {
                partial_scissor = true;
            }
        }
        if ((cc & (1u << 4)) != 0u && rtw >= 16u && rth >= 16u) {
            // ClearRect (0x35B/0x35C = byte offset 0x0D6C/0x0D70 in Maxwell3D): check if smaller than active RT
            const uint32_t cr_x0 = regs_[0x35Bu] & 0xFFFFu;
            const uint32_t cr_x1 = (regs_[0x35Bu] >> 16) & 0xFFFFu;
            const uint32_t cr_y0 = regs_[0x35Cu] & 0xFFFFu;
            const uint32_t cr_y1 = (regs_[0x35Cu] >> 16) & 0xFFFFu;
            if (cr_x0 > rx0) rx0 = cr_x0;
            if (cr_y0 > ry0) ry0 = cr_y0;
            if (cr_x1 < rx1) rx1 = cr_x1;
            if (cr_y1 < ry1) ry1 = cr_y1;
            const uint32_t gob_tol_x = (rtw >= 128u) ? 63u : 0u;
            const uint32_t gob_tol_y = (rth >= 64u) ? 7u : 0u;
            if (cr_x0 > 0u || cr_y0 > 0u || (cr_x1 + gob_tol_x) < rtw || (cr_y1 + gob_tol_y) < rth) {
                partial_scissor = true;
            }
        }
        if (partial_scissor) {
            // Execute partial scissor / ClearRect clears via vkCmdClearAttachments inside the active pass!
            const uint8_t amask = static_cast<uint8_t>(
                ((clr_rgba && clr_rt < 8u) ? 1u : 0u) |
                (clr_z ? 2u : 0u) |
                (clr_s ? 4u : 0u));
            if (amask != 0u && rx1 > rx0 && ry1 > ry0) {
                if (passes_.empty() || passes_.back().draw_count > 0u || passes_.back().clear_rect_count >= 8u) {
                    StartNewPass(false, false);
                }
                if (!passes_.empty() && passes_.back().clear_rect_count < 8u) {
                    auto& cr = passes_.back().clear_rects[passes_.back().clear_rect_count++];
                    cr.x0 = static_cast<uint16_t>(rx0);
                    cr.y0 = static_cast<uint16_t>(ry0);
                    cr.x1 = static_cast<uint16_t>(rx1);
                    cr.y1 = static_cast<uint16_t>(ry1);
                    cr.aspect_mask = amask;
                    cr.rt_index = static_cast<uint8_t>(clr_rt & 7u);
                    cr.stencil = static_cast<uint8_t>(regs_[tegra::kM3dClearStencil] & 0xFFu);
                    cr.base_layer = static_cast<uint8_t>(clr_layer & 0xFFu);
                    std::memcpy(cr.color, &regs_[kM3dClearColor0], sizeof(cr.color));
                    std::memcpy(&cr.depth, &regs_[kM3dClearDepth], sizeof(cr.depth));
                }
            }
            break;
        }
        const bool clr_any_rt = clr_rgba && (clr_rt < 8u) && !partial_scissor && (clr_layer == 0u);
        const bool clr_rt0 = clr_rgba && (clr_rt == 0u) && (current_rt_va_ != 0u) && !partial_scissor;
        const bool eff_clr_z = clr_z && !partial_scissor && (clr_layer == (regs_[kM3dZetaLayerOffset] & 0xFFFFu));
        const bool eff_clr_s = clr_s && !partial_scissor;
        if (!clr_any_rt && !eff_clr_z && !eff_clr_s) break;
        // Never merge a full LOAD_OP_CLEAR into a pass that already queued partial ClearRectOps:
        // LOAD_OP_CLEAR runs before vkCmdClearAttachments, which would reverse clear ordering and
        // overwrite the full clear inside the stale partial scissor rectangle.
        if (passes_.empty() || passes_.back().draw_count > 0 || passes_.back().clear_rect_count > 0u) {
            StartNewPass(clr_rt0, eff_clr_z);
            if (!passes_.empty()) {
                if (clr_any_rt) {
                    passes_.back().rt_clear_mask |= static_cast<uint8_t>(1u << clr_rt);
                    std::memcpy(passes_.back().rt_clear_colors[clr_rt], &regs_[kM3dClearColor0], sizeof(passes_.back().clear_color));
                    if (clr_rt == 0u) {
                        std::memcpy(passes_.back().clear_color, &regs_[kM3dClearColor0], sizeof(passes_.back().clear_color));
                    }
                }
                if (eff_clr_s) {
                    passes_.back().clear_stencil_on_load = true;
                    passes_.back().clear_stencil = static_cast<uint8_t>(regs_[tegra::kM3dClearStencil] & 0xFFu);
                }
            }
        } else {
            // Refresh zeta/RT metadata from current regs before merging clears into an empty placeholder pass,
            // because guests write RT0/Zeta width & height (0x202/0x203/0x48A/0x48B) AFTER RT0 Lo / Zeta Lo.
            auto& pb = passes_.back();
            if (current_zeta_va_ != 0 && zeta_en) {
                pb.zeta_va = current_zeta_va_;
                pb.zeta_fmt = static_cast<uint8_t>(regs_[kM3dZetaFormat] & 0xFFu);
                const uint32_t zw = regs_[kM3dZetaWidth];
                const uint32_t zh = regs_[kM3dZetaHeight];
                const uint32_t zd_raw = regs_[kM3dZetaDepth];
                const uint32_t zlayers = ((zd_raw >> 16) & 1u) ? 1u : ((zd_raw & 0xFFFFu) > 0u ? (zd_raw & 0xFFFFu) : 1u);
                pb.zeta_width = static_cast<uint16_t>(zw <= ParallelRecorder::kMaxRtDimW ? zw : ParallelRecorder::kMaxRtDimW);
                pb.zeta_height = static_cast<uint16_t>(zh <= ParallelRecorder::kMaxRtDimH ? zh : ParallelRecorder::kMaxRtDimH);
                pb.zeta_layers = static_cast<uint16_t>(zlayers <= 8u ? zlayers : 8u);
                pb.zeta_layer = static_cast<uint16_t>(regs_[kM3dZetaLayerOffset] & 0xFFFFu);
                if (pb.rt_va == 0 && zw >= 16u && zh >= 16u) {
                    pb.width = pb.zeta_width;
                    pb.height = pb.zeta_height;
                }
            } else if (!zeta_en) {
                pb.zeta_va = 0ull;
                pb.zeta_fmt = 0u;
            }
            if (clr_rt0) {
                pb.clear_on_load = true;
            }
            if (clr_any_rt) {
                pb.rt_clear_mask |= static_cast<uint8_t>(1u << clr_rt);
                std::memcpy(pb.rt_clear_colors[clr_rt], &regs_[kM3dClearColor0], sizeof(pb.clear_color));
                if (clr_rt == 0u) {
                    std::memcpy(pb.clear_color, &regs_[kM3dClearColor0], sizeof(pb.clear_color));
                }
            }
            if (eff_clr_z) {
                if (pb.zeta_layer == clr_layer) {
                    pb.clear_depth_on_load = true;
                    std::memcpy(&pb.clear_depth, &regs_[kM3dClearDepth], sizeof(pb.clear_depth));
                }
            }
            if (eff_clr_s) {
                pb.clear_stencil_on_load = true;
                pb.clear_stencil = static_cast<uint8_t>(regs_[tegra::kM3dClearStencil] & 0xFFu);
            }
        }
        // Mirror whole-surface unconditional full-RGBA zero RT clears into any overlapping GPU SSBOs
        // (zero-cost no-op when no GPU buffer aliases this RT address). Require exact whole-target
        // coverage (surface clip, scissor, no clear rect / viewport clip, full render area) and
        // zero tiling-padding bytes so neighboring SSBOs can never be clobbered.
        if (clr_any_rt && cmask == 0xFu && !partial_scissor && clr_layer == 0u &&
            ((cc & ((1u << 4) | (1u << 12))) == 0u) &&
            ((re_ovr == 1u) || (re_ovr == 0u && re_mode == 1u)) &&
            regs_[kM3dClearColor0] == 0u && regs_[kM3dClearColor0 + 1u] == 0u &&
            regs_[kM3dClearColor0 + 2u] == 0u && regs_[kM3dClearColor0 + 3u] == 0u &&
            !passes_.empty() && gpu_copies_.size() < 4096u) {
            const uint32_t rtc0 = regs_[kM3dRtControl];
            const uint32_t ridx = (rtc0 != 0u) ? ((rtc0 >> (4u + clr_rt * 3u)) & 7u) : clr_rt;
            const uint32_t rbase = kM3dRt0AddrHi + ridx * 0x10u;
            const uint64_t rva = (static_cast<uint64_t>(regs_[rbase] & 0xFFu) << 32) | regs_[rbase + 1u];
            const uint32_t rw = regs_[rbase + 2u];
            const uint32_t rh = regs_[rbase + 3u];
            const uint8_t rfmt = static_cast<uint8_t>(regs_[rbase + 4u] & 0xFFu);
            const uint32_t rmem = regs_[rbase + 5u];
            const uint32_t rarr = regs_[rbase + 6u];
            const uint32_t rdepth = (rarr & 0xFFFFu) > 0u ? (rarr & 0xFFFFu) : 1u;
            const bool rvol = ((rarr >> 16) & 1u) != 0u;
            const bool rlin = ((rmem >> 12) & 1u) != 0u;
            const uint32_t bpp = tegra::RtFormatBpp(rfmt);
            const uint32_t clip_w = (regs_[kM3dSurfaceClipX] >> 16) & 0xFFFFu;
            const uint32_t clip_h = (regs_[kM3dSurfaceClipY] >> 16) & 0xFFFFu;
            const bool clip_covers =
                (clip_w == 0u || clip_w >= rw) && (clip_h == 0u || clip_h >= rh);
            bool exact_scissor_covers = true;
            if (use_scissor) {
                const bool lower_left = (regs_[kM3dWindowOrigin] & 1u) != 0u;
                const int64_t ch = (clip_h != 0u) ? static_cast<int64_t>(clip_h) : static_cast<int64_t>(rh);
                const uint32_t sx0 = regs_[kM3dScissor0Horiz] & 0xFFFFu;
                const uint32_t sx1 = (regs_[kM3dScissor0Horiz] >> 16) & 0xFFFFu;
                const int64_t sy0_raw = static_cast<int64_t>(regs_[kM3dScissor0Vert] & 0xFFFFu);
                const int64_t sy1_raw = static_cast<int64_t>((regs_[kM3dScissor0Vert] >> 16) & 0xFFFFu);
                const int64_t min_y = lower_left ? (ch - sy1_raw) : sy0_raw;
                const int64_t max_y = lower_left ? (ch - sy0_raw) : sy1_raw;
                exact_scissor_covers =
                    (sx0 == 0u && sx1 >= rw && min_y <= 0 && max_y >= static_cast<int64_t>(rh));
            }
            const bool area_covers = (passes_.back().width >= rw && passes_.back().height >= rh);
            const uint32_t bh_gobs = 1u << ((rmem >> 4) & 7u);
            const size_t rt_bytes = !rlin ? BlockLinearSize(rw, rh, bpp, bh_gobs) : 0u;
            const size_t pixel_bytes = static_cast<size_t>(rw) * rh * bpp;
            const bool all_bytes_are_pixels = (!rlin && pixel_bytes > 0u && rt_bytes == pixel_bytes);
            if (rva >= 0x100000ull && !rvol && rdepth <= 1u && rw > 0u && rh > 0u && bpp > 0u &&
                clip_covers && exact_scissor_covers && area_covers && all_bytes_are_pixels &&
                rt_bytes >= 4u && rt_bytes <= 64ull * 1024 * 1024 &&
                (MayTouchGpuWrittenSsbo(rva, rt_bytes) || !computes_.empty() || !draws_.empty())) {
                    GpuCopyPacket zp{};
                    zp.kind = GpuCopyKind::DmaBufferClear;
                    zp.before_pass_index = static_cast<uint32_t>(passes_.size() - 1u);
                    zp.before_compute_index = static_cast<uint32_t>(computes_.size());
                    zp.dst_va = rva;
                    zp.copy_bytes = static_cast<uint32_t>(rt_bytes);
                zp.clear_value = 0u;
                gpu_copies_.push_back(zp);
            }
        }
        break;
    }

    case kM3dSetZpassPixelCount: {
        const bool en = (value & 1u) != 0u;
        zpass_ever_set_ = true;
        if (zpass_enabled_ && !en) {
            FlushOpenOccSpan();
        }
        zpass_enabled_ = en;
        break;
    }

    case kM3dClearReportValue: {
        // TYPE == 0x01 resets ZPASS_PIXEL_CNT / ZPASS_PIXEL_CNT64 hardware counter.
        if ((value & 0xFFu) == 0x01u) {
            FlushOpenOccSpan();
            zpass_acc_first_span_ = static_cast<uint32_t>(occ_spans_.size());
            zpass_cleared_this_frame_ = true;
        }
        break;
    }

    case 0x044u: // WAIT_FOR_IDLE
    case 0x0A5u: // WAIT_FOR_IDLE_SCG_TYPE
        MarkComputeBarrier(1u);
        break;
    case 0x087u: // INVALIDATE_SHADER_CACHES
    case 0x369u: // INVALIDATE_SHADER_CACHES_NO_WFI
        MarkComputeBarrier(2u);
        break;
    case 0x3DDu: // INVALIDATE_TEXTURE_DATA_CACHE
    case 0x4A2u: // INVALIDATE_TEXTURE_DATA_CACHE_NO_WFI
    case 0x4CEu: // INVALIDATE_TEXTURE_DATA_CACHE_ALT
        MarkComputeBarrier(3u);
        break;
    case 0x05Au: // REPORT_SEMAPHORE_EXECUTE
        if ((value & 3u) == 1u) MarkComputeBarrier(4u);
        break;

    case kM3dSemReport: {
        const uint32_t op = value & 3u;
        if (op == 1u) MarkComputeBarrier(4u);
        const uint32_t rpt = (value >> 23) & 0x1Fu;
        const bool long_rep = ((value >> 28) & 1u) == 0u;
        // Release, or ReportOnly of Report::Payload (GPU timestamps); short_query is bit 28.
        if (op == 0u || (op == 2u && rpt == 0u)) {
            const uint64_t sem_va = (static_cast<uint64_t>(regs_[kM3dSemAddrHi]) << 32) | regs_[kM3dSemAddrLo];
            ReleaseSemaphore(sem_va, regs_[kM3dSemPayload], long_rep);
        } else if (op == 2u && (rpt == 21u || rpt == 2u)) {
            // ZPASS_PIXEL_CNT64 (rpt=21) / ZPASS_PIXEL_CNT (rpt=2): queue real Vulkan VK_QUERY_TYPE_OCCLUSION!
            FlushOpenOccSpan();
            const uint64_t sem_va = (static_cast<uint64_t>(regs_[kM3dSemAddrHi]) << 32) | regs_[kM3dSemAddrLo];
            const uint32_t fsp = zpass_acc_first_span_;
            const uint32_t spc = (occ_spans_.size() >= fsp) ? (static_cast<uint32_t>(occ_spans_.size()) - fsp) : 0u;
            if (sem_va >= 0x100000ull && occ_queries_.size() < 4096u) {
                occ_queries_.push_back({fsp, spc, sem_va, long_rep});
                channels_[cur_channel_].producer_mask |= kProdOccQuery;
                RecordOccFrameAddr(sem_va, spc);
                if (long_rep) RecordOccFrameAddr(sem_va + 4ull, 0u);
            } else if (sem_va >= 0x100000ull && sem_ex_cb_ != nullptr) {
                sem_ex_cb_(sem_va, spc, long_rep, ReleasePoint::Completion,
                           static_cast<uint8_t>(channels_[cur_channel_].producer_mask | kProdOccQuery),
                           channels_[cur_channel_].id, sem_ex_cb_user_);
            } else if (sem_va >= 0x100000ull && sem_cb_ != nullptr) {
                sem_cb_(sem_va, spc, long_rep, ReleasePoint::Completion, sem_cb_user_);
            } else if (gpu_va_fn_ != nullptr && sem_va >= 0x100000ull) {
                const uint32_t v = spc;
                if (long_rep) {
                    const uint64_t rep[2] = {static_cast<uint64_t>(v), 0ull};
                    WriteGuestBytes(sem_va, rep, sizeof(rep));
                } else {
                    WriteGuestBytes(sem_va, &v, sizeof(v));
                }
            }
        } else if (op == 2u && rpt != 0u) {
            // Other hardware counter / timestamp query (e.g. rpt=20 TIMESTAMP).
            const uint64_t sem_va = (static_cast<uint64_t>(regs_[kM3dSemAddrHi]) << 32) | regs_[kM3dSemAddrLo];
            constexpr uint32_t kQueryPassCount = 1u;
            if (sem_va >= 0x100000ull && sem_ex_cb_ != nullptr) {
                sem_ex_cb_(sem_va, kQueryPassCount, long_rep, ReleasePoint::Completion,
                           channels_[cur_channel_].producer_mask, channels_[cur_channel_].id, sem_ex_cb_user_);
            } else if (sem_va >= 0x100000ull && sem_cb_ != nullptr) {
                sem_cb_(sem_va, kQueryPassCount, long_rep, ReleasePoint::Completion, sem_cb_user_);
            } else if (gpu_va_fn_ != nullptr && sem_va >= 0x100000ull) {
                if (long_rep) {
                    const uint64_t rep[2] = {static_cast<uint64_t>(kQueryPassCount), 0ull};
                    WriteGuestBytes(sem_va, rep, sizeof(rep));
                } else {
                    WriteGuestBytes(sem_va, &kQueryPassCount, sizeof(kQueryPassCount));
                }
            }
        }
        break;
    }

    case kM3dVertexCount:
        regs_[kM3dIndexCount] = 0;
        break;
    case kM3dIndexCount:
        regs_[kM3dVertexCount] = 0;
        break;

    case kM3dIndex32Subseq:
    case kM3dIndex16Subseq:
    case kM3dIndex8Subseq: {
        ++cur_instance_idx_;
        const uint32_t vcnt = (value >> 16) & 0xFFFu;
        const uint32_t ifirst = value & 0xFFFFu;
        const uint32_t topo = (value >> 28) & 0xFu;
        if (!draws_.empty() && !passes_.empty() &&
            draws_.back().pass_index == passes_.back().pass_index &&
            draws_.back().vertex_count == (vcnt > 0 ? vcnt : 3u) &&
            draws_.back().first_vertex == ifirst &&
            draws_.back().topology == topo) {
            ++draws_.back().instance_count;
            break;
        }
        ++stats_.direct_draws;
        regs_[kM3dIndexFirst] = ifirst;
        regs_[kM3dIndexCount] = vcnt;
        regs_[kM3dIndexFormat] = (method == kM3dIndex32Subseq) ? 2u : (method == kM3dIndex16Subseq ? 1u : 0u);
        regs_[kM3dDrawBegin] = topo;
        EmitDrawPacket(vcnt > 0 ? vcnt : 3u, 1, true);
        regs_[kM3dVertexCount] = 0;
        regs_[kM3dIndexCount] = 0;
        break;
    }

    case kM3dIndex32First:
    case kM3dIndex16First:
    case kM3dIndex8First: {
        cur_instance_idx_ = 0;
        cur_draw_subsequent_ = false;
        ++stats_.direct_draws;
        regs_[kM3dIndexFirst] = value & 0xFFFFu;
        const uint32_t vcnt = (value >> 16) & 0xFFFu;
        regs_[kM3dIndexCount] = vcnt;
        regs_[kM3dIndexFormat] = (method == kM3dIndex32First) ? 2u : (method == kM3dIndex16First ? 1u : 0u);
        regs_[kM3dDrawBegin] = (value >> 28) & 0xFu;
        EmitDrawPacket(vcnt > 0 ? vcnt : 3u, 1, true);
        regs_[kM3dVertexCount] = 0;
        regs_[kM3dIndexCount] = 0;
        break;
    }

    case kM3dDrawBegin: {
        const uint32_t inst_id = (value >> 26) & 3u;
        if (inst_id == 0u) {
            cur_instance_idx_ = 0;
            cur_draw_subsequent_ = false;
        } else if (inst_id == 1u) {
            ++cur_instance_idx_;
            cur_draw_subsequent_ = true;
        } else {
            cur_draw_subsequent_ = false;
        }
        break;
    }

    case kM3dDrawEnd:
    case kM3dDrawInlineIndex: {
        // GPU-indirect indexed macros (kind==2, e.g. m=0xe50) must stay indexed even when the
        // CPU-side indirect indexCount is 0 (written/compacted on GPU before vkCmdDrawIndexedIndirect).
        const bool indexed = (method == kM3dDrawEnd &&
                              (regs_[kM3dIndexCount] > 0 || pending_indirect_kind_ == 2u));
        uint32_t vcnt = 3u;
        if (indexed && regs_[kM3dIndexCount] > 0) {
            vcnt = regs_[kM3dIndexCount];
        } else if (pending_indirect_kind_ != 0u) {
            vcnt = 0u;
        } else if (regs_[kM3dVertexCount] > 0) {
            vcnt = regs_[kM3dVertexCount];
        }
        if (pending_indirect_kind_ == 0u && (vcnt == 0 || vcnt > 1048576u)) vcnt = 3u;
        if (cur_draw_subsequent_ && !draws_.empty() && !passes_.empty() &&
            draws_.back().pass_index == passes_.back().pass_index &&
            draws_.back().vertex_count == vcnt &&
            ((draws_.back().draw_flags & 1u) != 0u) == indexed) {
            ++draws_.back().instance_count;
            cur_draw_subsequent_ = false;
            regs_[kM3dVertexCount] = 0;
            regs_[kM3dIndexCount] = 0;
            break;
        }
        ++stats_.direct_draws;
        EmitDrawPacket(vcnt, 1, indexed);
        cur_draw_subsequent_ = false;
        regs_[kM3dVertexCount] = 0;
        regs_[kM3dIndexCount] = 0;
        break;
    }

    case kAmpereRootTableSelect:
        root_table_sel_ = value & 7u;
        root_table_off_ = (value >> 8) & 0xFFu;
        break;

    case kAmpereRootTableLoad:
        if (root_table_off_ < 256u && (root_table_off_ & 3u) == 0u) {
            uint32_t& cell = root_tables_[root_table_sel_][root_table_off_ >> 2];
            if (!root_tables_loaded_ || cell != value) {
                cell = value;
                root_tables_loaded_ = true;
                root_tables_dirty_ = true;
            }
        }
        root_table_off_ += 4u;
        break;

    case kAmpereDrawTopology:
        regs_[kM3dDrawBegin] = AmpereToMaxwellTopology(value);
        break;

    case kAmpereDrawFirstIndex:
        regs_[kM3dIndexFirst] = value;
        break;

    case kAmpereDrawFirstVertex:
        regs_[kM3dVertexFirst] = value;
        break;

    case kAmpereDrawIndexCount:
    case kAmpereDrawVertexCount: {
        const bool indexed = (method == kAmpereDrawIndexCount);
        regs_[indexed ? kM3dIndexCount : kM3dVertexCount] = value;
        regs_[indexed ? kM3dVertexCount : kM3dIndexCount] = 0u;
        cur_instance_idx_ = 0u;
        cur_draw_subsequent_ = false;
        const uint64_t ind_gva = pending_fifo_indirect_gva_;
        pending_fifo_indirect_gva_ = 0ull;
        const uint32_t icnt =
            (ind_gva != 0ull)
                ? 1u
                : ((regs_[kAmpereDrawCtrl] != 0u) ? regs_[kAmpereDrawInstCount]
                                                  : (regs_[kAmpereDrawInstCount] > 0u
                                                         ? regs_[kAmpereDrawInstCount]
                                                         : 1u));
        if (ind_gva == 0ull && (value == 0u || icnt == 0u)) {
            break;
        }
        ++stats_.direct_draws;
        EmitDrawPacket(ind_gva != 0ull ? 0u : value, icnt, indexed, ind_gva);
        regs_[kM3dVertexCount] = 0;
        regs_[kM3dIndexCount] = 0;
        break;
    }

    default:
        // NX2 MME macro calls (method >= 0xE00; even addresses start a macro call)
        if (subchannel == 0 && method >= kM3dMacroBase && (method & 1u) == 0) {
            ExecuteMacroCall(method, &value, 1);
        }
        break;
    }
}

inline bool Stage1FrontEnd::TryFastM3dAction(uint32_t m, uint32_t v) {
    if (m >= kM3dCbDataFirst && m <= kM3dCbDataLast) {
        regs_[m] = v;
        jit_ctx_.state_dirty_mask |= reg_dirty_bits_[m];
        WriteInlineCbufWord(v);
        return true;
    }
    if (m == kM3dMmeShadowRamControl) {
        regs_[kM3dMmeShadowRamControl] = v;
        SetShadowRamMode(v);
        return true;
    }
    if (m == kM3dSetZpassPixelCount) {
        regs_[m] = v;
        const bool en = (v & 1u) != 0u;
        zpass_ever_set_ = true;
        if (zpass_enabled_ && !en) FlushOpenOccSpan();
        zpass_enabled_ = en;
        return true;
    }
    if (m == kM3dClearReportValue) {
        regs_[m] = v;
        if ((v & 0xFFu) == 0x01u) {
            FlushOpenOccSpan();
            zpass_acc_first_span_ = static_cast<uint32_t>(occ_spans_.size());
            zpass_cleared_this_frame_ = true;
        }
        return true;
    }
    if (m == kM3dSemReport) {
        regs_[m] = v;
        const uint32_t op = v & 3u;
        const uint32_t rpt = (v >> 23) & 0x1Fu;
        const bool long_rep = ((v >> 28) & 1u) == 0u;
        if (op == 2u && (rpt == 21u || rpt == 2u)) {
            FlushOpenOccSpan();
            const uint64_t sem_va = (static_cast<uint64_t>(regs_[kM3dSemAddrHi]) << 32) | regs_[kM3dSemAddrLo];
            const uint32_t fsp = zpass_acc_first_span_;
            const uint32_t spc = (occ_spans_.size() >= fsp) ? (static_cast<uint32_t>(occ_spans_.size()) - fsp) : 0u;
            if (sem_va >= 0x100000ull && occ_queries_.size() < 4096u) {
                occ_queries_.push_back({fsp, spc, sem_va, long_rep});
                channels_[cur_channel_].producer_mask |= kProdOccQuery;
                RecordOccFrameAddr(sem_va, spc);
                if (long_rep) RecordOccFrameAddr(sem_va + 4ull, 0u);
                return true;
            }
        } else if (op == 0u || (op == 2u && rpt == 0u)) {
            const uint64_t sem_va = (static_cast<uint64_t>(regs_[kM3dSemAddrHi]) << 32) | regs_[kM3dSemAddrLo];
            ReleaseSemaphore(sem_va, regs_[kM3dSemPayload], long_rep);
            return true;
        }
        return false;
    }
    if (m == kM3dCbBindVs || m == kM3dCbBindFs || m == kM3dCbBindGs || m == kM3dCbBindTe) {
        regs_[m] = v;
        const uint32_t st_idx = (m == kM3dCbBindVs) ? 0u : ((m == kM3dCbBindFs) ? 1u : ((m == kM3dCbBindGs) ? 2u : 3u));
        const uint32_t slot = (v >> 4) & 0x1Fu;
        if (slot < 18u) {
            const uint32_t bit = 1u << slot;
            const uint64_t cb_va = (static_cast<uint64_t>(regs_[kM3dCbAddrHi]) << 32) | regs_[kM3dCbAddrLo];
            const uint32_t cb_sz = regs_[kM3dCbSize];
            if ((v & 1u) != 0 && cb_va != 0) {
                const bool was_bound = (cbuf_bound_mask_[st_idx] & bit) != 0u;
                cbuf_bound_mask_[st_idx] |= bit;
                if (!was_bound || bound_cbuf_va_[st_idx][slot] != cb_va || bound_cbuf_size_[st_idx][slot] != cb_sz) {
                    IndexCbuf(st_idx, slot, cb_va, cb_sz);
                    bound_cbuf_va_[st_idx][slot] = cb_va;
                    bound_cbuf_size_[st_idx][slot] = cb_sz;
                    cbuf_dirty_mask_[st_idx] |= bit;
                    cbuf_tracked_size_[st_idx][slot] = 0;
                    if (IsInlineCbuf(cb_va)) cbuf_is_inline_mask_[st_idx] |= bit;
                    else cbuf_is_inline_mask_[st_idx] &= ~bit;
                    ++cbuf_ver_;
                }
            } else if ((cbuf_bound_mask_[st_idx] & bit) != 0u) {
                cbuf_bound_mask_[st_idx] &= ~bit;
                cbuf_dirty_mask_[st_idx] &= ~bit;
                OnCbufUnbound(st_idx, bit);
                cbuf_tracked_size_[st_idx][slot] = 0;
                cbuf_is_inline_mask_[st_idx] &= ~bit;
                bound_cbuf_va_[st_idx][slot] = 0;
                bound_cbuf_size_[st_idx][slot] = 0;
                cbuf_host_va_[st_idx][slot] = 0;
                ++cbuf_ver_;
            }
        }
        return true;
    }
    if (m == kAmpereRootTableSelect) {
        regs_[m] = v;
        root_table_sel_ = v & 7u;
        root_table_off_ = (v >> 8) & 0xFFu;
        return true;
    }
    if (m == kAmpereRootTableLoad) {
        regs_[m] = v;
        if (root_table_off_ < 256u && (root_table_off_ & 3u) == 0u) {
            uint32_t& cell = root_tables_[root_table_sel_][root_table_off_ >> 2];
            if (!root_tables_loaded_ || cell != v) {
                cell = v;
                root_tables_loaded_ = true;
                root_tables_dirty_ = true;
            }
        }
        root_table_off_ += 4u;
        return true;
    }
    if (m == kAmpereDrawTopology) {
        regs_[kAmpereDrawTopology] = v;
        regs_[kM3dDrawBegin] = AmpereToMaxwellTopology(v);
        return true;
    }
    if (m == kAmpereDrawFirstIndex) {
        regs_[kAmpereDrawFirstIndex] = v;
        regs_[kM3dIndexFirst] = v;
        return true;
    }
    if (m == kAmpereDrawFirstVertex) {
        regs_[kAmpereDrawFirstVertex] = v;
        regs_[kM3dVertexFirst] = v;
        return true;
    }
    if (m == kM3dIndexCount) {
        regs_[kM3dIndexCount] = v;
        regs_[kM3dVertexCount] = 0;
        return true;
    }
    if (m == kM3dVertexCount) {
        regs_[kM3dVertexCount] = v;
        regs_[kM3dIndexCount] = 0;
        return true;
    }
    if (m == kM3dDrawBegin) {
        regs_[kM3dDrawBegin] = v;
        const uint32_t inst_id = (v >> 26) & 3u;
        if (inst_id == 0u) {
            cur_instance_idx_ = 0;
            cur_draw_subsequent_ = false;
        } else if (inst_id == 1u) {
            ++cur_instance_idx_;
            cur_draw_subsequent_ = true;
        } else {
            cur_draw_subsequent_ = false;
        }
        return true;
    }
    if (m == kM3dDrawEnd) {
        regs_[kM3dDrawEnd] = v;
        const bool indexed = (regs_[kM3dIndexCount] > 0 || pending_indirect_kind_ == 2u);
        uint32_t vcnt = 3u;
        if (indexed && regs_[kM3dIndexCount] > 0) {
            vcnt = regs_[kM3dIndexCount];
        } else if (pending_indirect_kind_ != 0u) {
            vcnt = 0u;
        } else if (regs_[kM3dVertexCount] > 0) {
            vcnt = regs_[kM3dVertexCount];
        }
        if (pending_indirect_kind_ == 0u && (vcnt == 0 || vcnt > 1048576u)) vcnt = 3u;
        if (cur_draw_subsequent_ && !draws_.empty() && !passes_.empty() &&
            draws_.back().pass_index == passes_.back().pass_index &&
            draws_.back().vertex_count == vcnt &&
            ((draws_.back().draw_flags & 1u) != 0u) == indexed) {
            ++draws_.back().instance_count;
        } else {
            ++stats_.direct_draws;
            EmitDrawPacket(vcnt, 1, indexed);
        }
        cur_draw_subsequent_ = false;
        regs_[kM3dVertexCount] = 0;
        regs_[kM3dIndexCount] = 0;
        return true;
    }
    if (m == kAmpereDrawIndexCount || m == kAmpereDrawVertexCount) {
        regs_[m] = v;
        const bool indexed = (m == kAmpereDrawIndexCount);
        regs_[indexed ? kM3dIndexCount : kM3dVertexCount] = v;
        regs_[indexed ? kM3dVertexCount : kM3dIndexCount] = 0u;
        cur_instance_idx_ = 0u;
        cur_draw_subsequent_ = false;
        const uint64_t ind_gva = pending_fifo_indirect_gva_;
        pending_fifo_indirect_gva_ = 0ull;
        const uint32_t icnt =
            (ind_gva != 0ull)
                ? 1u
                : ((regs_[kAmpereDrawCtrl] != 0u) ? regs_[kAmpereDrawInstCount]
                                                  : (regs_[kAmpereDrawInstCount] > 0u
                                                         ? regs_[kAmpereDrawInstCount]
                                                         : 1u));
        if (ind_gva != 0ull || (v != 0u && icnt != 0u)) {
            ++stats_.direct_draws;
            EmitDrawPacket(ind_gva != 0ull ? 0u : v, icnt, indexed, ind_gva);
            regs_[kM3dVertexCount] = 0;
            regs_[kM3dIndexCount] = 0;
        }
        return true;
    }
    if (m >= kM3dIndex32First && m <= kM3dIndex8Subseq) {
        regs_[m] = v;
        if (m >= kM3dIndex32Subseq) {
            ++cur_instance_idx_;
            const uint32_t vcnt = (v >> 16) & 0xFFFu;
            const uint32_t ifirst = v & 0xFFFFu;
            const uint32_t topo = (v >> 28) & 0xFu;
            if (!draws_.empty() && !passes_.empty() &&
                draws_.back().pass_index == passes_.back().pass_index &&
                draws_.back().vertex_count == (vcnt > 0 ? vcnt : 3u) &&
                draws_.back().first_vertex == ifirst &&
                draws_.back().topology == topo) {
                ++draws_.back().instance_count;
                return true;
            }
            ++stats_.direct_draws;
            regs_[kM3dIndexFirst] = ifirst;
            regs_[kM3dIndexCount] = vcnt;
            regs_[kM3dIndexFormat] = (m == kM3dIndex32Subseq) ? 2u : (m == kM3dIndex16Subseq ? 1u : 0u);
            regs_[kM3dDrawBegin] = topo;
            EmitDrawPacket(vcnt > 0 ? vcnt : 3u, 1, true);
            regs_[kM3dVertexCount] = 0;
            regs_[kM3dIndexCount] = 0;
            return true;
        }
        cur_instance_idx_ = 0;
        cur_draw_subsequent_ = false;
        ++stats_.direct_draws;
        regs_[kM3dIndexFirst] = v & 0xFFFFu;
        const uint32_t vcnt = (v >> 16) & 0xFFFu;
        regs_[kM3dIndexCount] = vcnt;
        regs_[kM3dIndexFormat] = (m == kM3dIndex32First) ? 2u : (m == kM3dIndex16First ? 1u : 0u);
        regs_[kM3dDrawBegin] = (v >> 28) & 0xFu;
        EmitDrawPacket(vcnt > 0 ? vcnt : 3u, 1, true);
        regs_[kM3dVertexCount] = 0;
        regs_[kM3dIndexCount] = 0;
        return true;
    }
    return false;
}

void Stage1FrontEnd::ProcessPushbuffer(const uint32_t* words, size_t count, uint64_t base_gpu_va, uint32_t next_hdr) {
    if (__builtin_expect(prof_frame_, 0)) ++prof_pb_calls_;
    ++stats_.submits;
    stats_.pushbuffer_words += static_cast<uint32_t>(count);
    if (__builtin_expect(parked_channels_ == 0u, 1)) {
        const size_t done = ParseWords(words, count, base_gpu_va, next_hdr);
        if (__builtin_expect(done < count, 0)) {
            ParkWords(channels_[cur_channel_], words + done, count - done,
                      base_gpu_va != 0 ? base_gpu_va + done * 4ull : 0ull);
        }
        if (__builtin_expect(parked_channels_ != 0u, 0)) ResumeParkedChannels();
    } else {
        ChannelState& ch = channels_[cur_channel_];
        if (ch.suspended || ch.parked_next < ch.parked_runs.size()) {
            ParkWords(ch, words, count, base_gpu_va); // behind what this channel already has waiting
        } else {
            const size_t done = ParseWords(words, count, base_gpu_va, next_hdr);
            if (done < count) ParkWords(ch, words + done, count - done, base_gpu_va != 0 ? base_gpu_va + done * 4ull : 0ull);
        }
        if (parked_channels_ != 0) ResumeParkedChannels();
    }
    FlushActiveRt();
}

void Stage1FrontEnd::ProcessSubmissionEntries(const uint32_t* words, size_t total_words,
                                              const uint32_t* lengths, const uint64_t* gvas,
                                              size_t gvas_size, size_t n_ent, Progress* progress) {
    if (!words || !lengths || n_ent == 0u) return;
    size_t off = 0u;
    for (size_t ei = 0u; ei < n_ent; ++ei) {
        const uint32_t len = lengths[ei];
        if (len == 0u || off + len > total_words) {
            off += len;
            continue;
        }
        const uint64_t egva = (gvas != nullptr && ei < gvas_size) ? gvas[ei] : 0ull;
        const uint32_t next_hdr = (ei + 1u < n_ent && lengths[ei + 1u] > 0u && off + len < total_words)
                                      ? words[off + len]
                                      : 0u;
        if (__builtin_expect(prof_frame_, 0)) ++prof_pb_calls_;
        ++stats_.submits;
        stats_.pushbuffer_words += len;
        if (__builtin_expect(parked_channels_ == 0u, 1)) {
            const size_t done = ParseWords(words + off, len, egva, next_hdr);
            if (__builtin_expect(done < len, 0)) {
                ParkWords(channels_[cur_channel_], words + off + done, len - done,
                          egva != 0 ? egva + done * 4ull : 0ull);
            }
            if (__builtin_expect(parked_channels_ != 0u, 0)) ResumeParkedChannels();
        } else {
            ChannelState& ch = channels_[cur_channel_];
            if (ch.suspended || ch.parked_next < ch.parked_runs.size()) {
                ParkWords(ch, words + off, len, egva);
            } else {
                const size_t done = ParseWords(words + off, len, egva, next_hdr);
                if (done < len) {
                    ParkWords(ch, words + off + done, len - done, egva != 0 ? egva + done * 4ull : 0ull);
                }
            }
            if (parked_channels_ != 0) ResumeParkedChannels();
        }
        off += len;
        if ((ei & 31u) == 31u && progress && progress->pending.load(std::memory_order_relaxed) &&
            progress->pending.exchange(false, std::memory_order_acquire)) {
            const uint64_t start = platform::NowNs();
            progress->service(progress->owner);
            progress->service_ns += platform::NowNs() - start;
        }
    }
    FlushActiveRt();
}

void Stage1FrontEnd::UploadInlineWords(const uint32_t* words, size_t n) {
    if (!n) return;
    stats_.cb_inline_words += static_cast<uint32_t>(n);
    const uint64_t cb_va = (static_cast<uint64_t>(regs_[kM3dCbAddrHi]) << 32) | regs_[kM3dCbAddrLo];
    const uint32_t cb_sz = regs_[kM3dCbSize];
    uint32_t& cb_pos = regs_[kM3dCbPos];
    if (cb_va != 0 && gpu_va_fn_ != nullptr) {
        size_t rem_bytes = n * 4u;
        if (cb_sz > 0 && cb_pos < cb_sz) {
            const size_t avail = cb_sz - cb_pos;
            if (rem_bytes > avail) rem_bytes = avail;
        } else if (cb_sz > 0) {
            rem_bytes = 0;
        }
        size_t done = 0;
        bool changed = false;
        const auto* src_bytes = reinterpret_cast<const uint8_t*>(words);
        while (done < rem_bytes) {
            const uint64_t gva = cb_va + cb_pos + done;
            const size_t page_rem = 0x1000u - static_cast<size_t>(gva & 0xFFFu);
            const size_t chunk = (rem_bytes - done) < page_rem ? (rem_bytes - done) : page_rem;
            const uint64_t page = gva & ~0xFFFull;
            if (ResolveCbPage(page) != nullptr) {
                bool is_gpu_ssbo = false;
                if (__builtin_expect(current_cb_page_may_ssbo_, 0) &&
                    MayTouchGpuWrittenSsbo(gva, chunk)) {
                    RecordInlineSsboWrite(gva, src_bytes + done, chunk);
                    is_gpu_ssbo = IsInsideGpuWrittenSsbo(gva, chunk);
                }
                uint8_t* dst_p = current_cb_page_ptr_ + (gva & 0xFFFu);
                bool diff = changed;
                if (!diff) {
                    if (chunk == 12u) {
                        uint64_t a0, b0;
                        uint32_t a1, b1;
                        std::memcpy(&a0, dst_p, 8); std::memcpy(&b0, src_bytes + done, 8);
                        std::memcpy(&a1, dst_p + 8, 4); std::memcpy(&b1, src_bytes + done + 8, 4);
                        diff = (a0 != b0) || (a1 != b1);
                    } else if (chunk == 16u) {
                        uint64_t a0, b0, a1, b1;
                        std::memcpy(&a0, dst_p, 8); std::memcpy(&b0, src_bytes + done, 8);
                        std::memcpy(&a1, dst_p + 8, 8); std::memcpy(&b1, src_bytes + done + 8, 8);
                        diff = (a0 != b0) || (a1 != b1);
                    } else if (chunk == 8u) {
                        uint64_t a0, b0;
                        std::memcpy(&a0, dst_p, 8); std::memcpy(&b0, src_bytes + done, 8);
                        diff = (a0 != b0);
                    } else if (chunk == 4u) {
                        uint32_t a0, b0;
                        std::memcpy(&a0, dst_p, 4); std::memcpy(&b0, src_bytes + done, 4);
                        diff = (a0 != b0);
                    } else {
                        diff = (std::memcmp(dst_p, src_bytes + done, chunk) != 0);
                    }
                }
                if (diff) {
                    if (!changed) PrepareInlineCbufFast(cb_va, cb_sz);
                    std::memcpy(dst_p, src_bytes + done, chunk);
                    if (!is_gpu_ssbo &&
                        (last_dirty_cb_page_va_ != page || last_dirty_cb_epoch_ != cb_inline_epoch_)) {
                        MarkDirtyHostPtr(current_cb_page_ptr_, 4u);
                        last_dirty_cb_page_va_ = page;
                        last_dirty_cb_epoch_ = cb_inline_epoch_;
                    }
                    changed = true;
                }
            }
            done += chunk;
        }
        cb_pos += static_cast<uint32_t>(n * 4u);
    }
}

size_t Stage1FrontEnd::ParseWords(const uint32_t* words, size_t count, uint64_t base_gpu_va, uint32_t next_hdr) {
    ++parse_depth_;
#ifndef MARIACHII_PUBLIC_BUILD
    stage1_hot_active_ = (macro_loader_ != nullptr && macro_loader_->HasActive(hot::HotSlot::Stage1Prep));
#endif
    bool subch0_m3d = ((subch_class_[0] & 0xFFu) != 0xB5u && (subch_class_[0] & 0xFFu) != 0x2Du);
    auto refresh_subch0 = [&]() {
        subch0_m3d = ((subch_class_[0] & 0xFFu) != 0xB5u && (subch_class_[0] & 0xFFu) != 0x2Du);
    };
    size_t i = 0;
    bool check_rem = (rem_words_ != 0u);
    while (i < count) {
        if (__builtin_expect(suspend_now_ | resume_pending_, 0)) {
            if (suspend_now_) break; // unmet acquire: the rest of this channel's words wait
            ResumeParkedChannels();
            refresh_subch0();
            check_rem = (rem_words_ != 0u);
        }
        uint32_t mode, subchannel, method, arg_count;
        bool from_rem = false;
        if (__builtin_expect(check_rem, 0)) {
            check_rem = false;
            from_rem = true;
            mode = rem_mode_;
            subchannel = rem_subch_;
            method = rem_method_;
            arg_count = rem_words_;
            rem_words_ = 0;
        } else {
            const uint32_t hdr = words[i++];
            if (__builtin_expect(hdr == 0u, 0)) continue;
            mode = hdr >> 29;
            subchannel = (hdr >> 13) & 7u;
            method = hdr & 0xFFFu;
            arg_count = (hdr >> 16) & 0x1FFFu;
        }

        if (__builtin_expect((mode == 4u || mode == 5u) && subchannel == 0u &&
                             method >= kM3dMacroBase && (method & 1u) == 0u, 1)) {
            const bool immediate = mode == 4u;
            const uint32_t consumed = immediate ? 0u : arg_count;
            if (immediate || (consumed && consumed <= count - i)) {
                if (__builtin_expect(pending_macro_method_ != 0u, 0)) FlushPendingMacro();
                const size_t end = i + consumed;
                const uint32_t peek = end < count ? words[end] : next_hdr;
                if (__builtin_expect((end < count || next_hdr) && (peek & 0xEFFFu) != method + 1u, 1)) {
                    const uint64_t pgva = !immediate && base_gpu_va ? base_gpu_va + i * 4ull : 0ull;
                    ExecuteMacroCall(method, immediate ? &arg_count : words + i, immediate ? 1u : consumed,
                                     0u, pgva, !immediate && from_rem);
                    i = end;
                    continue;
                }
            }
        }

        if (mode == 4u) { // Inline method (argument is in bits 16..28)
            uint32_t inline_arg = arg_count;
            if ((subchannel <= 1u) && method >= kM3dMacroBase) {
                if (subchannel == 1u && (method & 1u) == 0u) {
                    if (__builtin_expect(pending_macro_method_ != 0u, 0)) FlushPendingMacro();
                    const bool has_peek = (i < count) || (next_hdr != 0u);
                    const uint32_t peek_hdr = (i < count) ? words[i] : next_hdr;
                    const bool can_exec_now = has_peek &&
                        ((peek_hdr & 0xEFFFu) != ((subchannel << 13) | (method + 1u)));
                    if (__builtin_expect(can_exec_now, 1)) {
                        ExecuteMacroCall(method, &inline_arg, 1u, subchannel);
                        continue;
                    }
                }
                QueueMacroWord(method, inline_arg, subchannel);
            } else {
                if (__builtin_expect(pending_macro_method_ != 0, 0)) FlushPendingMacro();
                if (__builtin_expect(subchannel == 0 && subch0_m3d && !shadow_ram_special_ && method < kNumRegs && !method_needs_action_[method], 1)) {
                    if (regs_[method] != inline_arg) {
                        regs_[method] = inline_arg;
                        jit_ctx_.state_dirty_mask |= reg_dirty_bits_[method];
                    }
                } else if (subchannel == 1 && method < 0x800u && !compute_method_needs_action_[method]) {
                    compute_regs_[method] = inline_arg;
                } else if (subchannel == 0 && subch0_m3d && !shadow_ram_special_ && TryFastM3dAction(method, inline_arg)) {
                } else {
                    WriteMethod(method, inline_arg, subchannel);
                    if (subchannel == 0 && method == 0x0u) refresh_subch0();
                }
            }
        } else if (mode == 1u) { // Increasing
            const size_t n = arg_count < (count - i) ? arg_count : (count - i);
            auto shadow_span_clean = [&](uint32_t m, size_t cnt) -> bool {
                if (__builtin_expect(!shadow_active_, 1)) return true;
                if (shadow_ram_special_) return false;
                const uint32_t b0 = m >> 6;
                const uint32_t b1 = (m + static_cast<uint32_t>(cnt) - 1u) >> 6;
                const uint64_t mask = (b0 == b1) ? (1ull << b0)
                                                 : (((b1 - b0) >= 63u) ? ~0ull : (((2ull << (b1 - b0)) - 1ull) << b0));
                return (shadow_saved_blk_mask_ & mask) == 0ull;
            };
            if (__builtin_expect(subchannel == 0 && subch0_m3d &&
                                 method < kM3dMacroBase && n > 0 && n <= pure_reg_span_[method] &&
                                 shadow_span_clean(method, n), 1)) {
                if (__builtin_expect(pending_macro_method_ != 0, 0)) FlushPendingMacro();
                uint32_t* dst = &regs_[method];
                const uint32_t* src = words + i;
                if (n <= 4u) {
                    uint32_t diff = dst[0] ^ src[0];
                    dst[0] = src[0];
                    if (n >= 2u) { diff |= dst[1] ^ src[1]; dst[1] = src[1]; }
                    if (n >= 3u) { diff |= dst[2] ^ src[2]; dst[2] = src[2]; }
                    if (n == 4u) { diff |= dst[3] ^ src[3]; dst[3] = src[3]; }
                    if (diff != 0u) {
                        if (n <= same_dirty_span_[method]) {
                            jit_ctx_.state_dirty_mask |= reg_dirty_bits_[method];
                        } else {
                            uint32_t dm = 0u;
                            for (size_t k = 0; k < n; ++k) dm |= reg_dirty_bits_[method + k];
                            jit_ctx_.state_dirty_mask |= dm;
                        }
                    }
                } else {
                    std::memcpy(dst, src, n * sizeof(uint32_t));
                    if (n <= same_dirty_span_[method]) {
                        jit_ctx_.state_dirty_mask |= reg_dirty_bits_[method];
                    } else {
                        uint32_t dm = 0u;
                        for (size_t k = 0; k < n; ++k) dm |= reg_dirty_bits_[method + k];
                        jit_ctx_.state_dirty_mask |= dm;
                    }
                }
            } else if (subchannel == 0 && subch0_m3d && n > 0 &&
                method >= kM3dCbDataFirst && method + n - 1u <= kM3dCbDataLast) {
                if (pending_macro_method_ != 0) FlushPendingMacro();
                UploadInlineWords(words + i, n);
            } else if (subchannel == 0 && subch0_m3d && method + n <= kNumRegs) {
                if (__builtin_expect(pending_macro_method_ != 0, 0)) FlushPendingMacro();
                for (size_t k = 0; k < n; ++k) {
                    const uint32_t m = method + static_cast<uint32_t>(k);
                    if (subch0_m3d && !shadow_ram_special_ && !method_needs_action_[m]) {
                        regs_[m] = words[i + k];
                        jit_ctx_.state_dirty_mask |= reg_dirty_bits_[m];
                    } else if (subch0_m3d && !shadow_ram_special_ && TryFastM3dAction(m, words[i + k])) {
                        // Fast inline occlusion query / cbuf bind action
                    } else {
                        WriteMethod(m, words[i + k], 0);
                        if (m == 0x0u) refresh_subch0();
                    }
                }
            } else if (subchannel == 1 && method + n <= 0x800u) {
                if (pending_macro_method_ != 0) FlushPendingMacro();
                if (method >= 0xC8u && method + n <= 0x108u && n > 0) {
                    // Ultra-hot KeplerCompute inline QMD upload (63 words + optional 0x107 launch!)
                    const bool has_launch = (method + n == 0x108u);
                    const size_t copy_n = has_launch ? (n - 1u) : n;
                    if (copy_n > 0) std::memcpy(&compute_regs_[method], words + i, copy_n * sizeof(uint32_t));
                    if (has_launch) WriteMethod(0x107u, words[i + n - 1u], 1);
                } else {
                    for (size_t k = 0; k < n; ++k) {
                        const uint32_t m = method + static_cast<uint32_t>(k);
                        if (!compute_method_needs_action_[m]) {
                            compute_regs_[m] = words[i + k];
                        } else {
                            WriteMethod(m, words[i + k], 1);
                        }
                    }
                }
            } else {
                for (size_t k = 0; k < n; ++k) {
                    const uint32_t m = method + static_cast<uint32_t>(k);
                    if ((subchannel == 0 || subchannel == 1) && m >= kM3dMacroBase) {
                        QueueMacroWord(m, words[i + k], subchannel);
                    } else {
                        if (pending_macro_method_ != 0) FlushPendingMacro();
                        WriteMethod(m, words[i + k], subchannel);
                        if (subchannel == 0 && m == 0x0u) refresh_subch0();
                    }
                }
            }
            i += n;
            if (n < arg_count) {
                rem_words_ = arg_count - static_cast<uint32_t>(n);
                rem_mode_ = 1u;
                rem_method_ = method + static_cast<uint32_t>(n);
                rem_subch_ = subchannel;
            }
        } else if (mode == 5u) { // Increment-once
            const size_t n = arg_count < (count - i) ? arg_count : (count - i);
            if (n > 0) {
                if ((subchannel == 0 || subchannel == 1) && method >= kM3dMacroBase) {
                    const uint64_t pgva = (base_gpu_va != 0) ? (base_gpu_va + static_cast<uint64_t>(i) * 4ull) : 0ull;
                    if ((method & 1u) == 0) {
                        if (__builtin_expect(pending_macro_method_ != 0, 0)) FlushPendingMacro();
                        const bool has_peek = (i + n < count) || (next_hdr != 0u);
                        const uint32_t peek_hdr = (i + n < count) ? words[i + n] : next_hdr;
                        const bool can_exec_now = (n == arg_count) && has_peek &&
                            ((peek_hdr & 0xEFFFu) != ((subchannel << 13) | (method + 1u)));
                        if (__builtin_expect(can_exec_now, 1)) {
                            ExecuteMacroCall(method, words + i, n, subchannel, pgva, from_rem);
                            i += n;
                            continue;
                        }
                    }
                    QueueMacroWord(method, words[i], subchannel, pgva, from_rem);
                    if (n > 1) QueueMacroWords(method + 1, words + i + 1, n - 1, subchannel);
                } else {
                    if (pending_macro_method_ != 0) FlushPendingMacro();
                    if (subchannel == 0 && subch0_m3d && !shadow_ram_special_ &&
                        method < kNumRegs && !method_needs_action_[method]) {
                        if (regs_[method] != words[i]) {
                            regs_[method] = words[i];
                            jit_ctx_.state_dirty_mask |= reg_dirty_bits_[method];
                        }
                    } else if (subchannel == 0 && subch0_m3d && !shadow_ram_special_ &&
                               method < kNumRegs && TryFastM3dAction(method, words[i])) {
                        // Fast inline occlusion query / cbuf bind action
                    } else {
                        WriteMethod(method, words[i], subchannel);
                        if (subchannel == 0 && method == 0x0u) refresh_subch0();
                    }
                    if (n > 1) {
                        const uint32_t m1 = method + 1u;
                        if (subchannel == 0 && subch0_m3d && !shadow_ram_special_ &&
                            m1 >= kM3dCbDataFirst && m1 <= kM3dCbDataLast) {
                            const size_t nw = n - 1u;
                            UploadInlineWords(words + i + 1u, nw);
                            if (__builtin_expect((regs_[kM3dPipelineBase + 0x10 + 6] |
                                                  regs_[kM3dPipelineBase + 0x10 + 5] |
                                                  regs_[kM3dPipelineBase + 0x10 + 1]) == 0u, 0)) {
                                const size_t take = nw < 64u ? nw : 64u;
                                std::memcpy(inline_ubo_words_, words + i + 1u, take * 4u);
                                inline_ubo_count_ = static_cast<uint32_t>(take);
                            }
                        } else if (subchannel == 0 && subch0_m3d && !shadow_ram_special_ &&
                                   m1 < kNumRegs && !method_needs_action_[m1]) {
                            const uint32_t nv = words[i + n - 1u];
                            if (regs_[m1] != nv) {
                                regs_[m1] = nv;
                                jit_ctx_.state_dirty_mask |= reg_dirty_bits_[m1];
                            }
                        } else if (subchannel == 1 && m1 < 0x800u && !compute_method_needs_action_[m1]) {
                            compute_regs_[m1] = words[i + n - 1u];
                        } else if (subchannel == 0 && subch0_m3d && !shadow_ram_special_ && m1 < kNumRegs) {
                            for (size_t k = 1; k < n; ++k) {
                                if (!TryFastM3dAction(m1, words[i + k])) {
                                    WriteMethod(m1, words[i + k], subchannel);
                                }
                            }
                        } else {
                            for (size_t k = 1; k < n; ++k) {
                                WriteMethod(m1, words[i + k], subchannel);
                            }
                        }
                    }
                }
            }
            i += n;
            if (n < arg_count) {
                rem_words_ = arg_count - static_cast<uint32_t>(n);
                rem_mode_ = (n == 0) ? 5u : 3u;
                rem_method_ = (n == 0) ? method : (method + 1u);
                rem_subch_ = subchannel;
            }
        } else if (mode == 3u) { // Non-increasing
            const size_t n = arg_count < (count - i) ? arg_count : (count - i);
            if ((subchannel == 0 || subchannel == 1) && method >= kM3dMacroBase) {
                if ((method & 1u) == 0) {
                    if (pending_macro_method_ != 0) FlushPendingMacro();
                    const bool has_peek = (i + n < count) || (next_hdr != 0u);
                    const uint32_t peek_hdr = (i + n < count) ? words[i + n] : next_hdr;
                    const bool can_exec_now = (n == arg_count) && has_peek &&
                        ((peek_hdr & 0xEFFFu) != ((subchannel << 13) | (method + 1u)));
                    if (can_exec_now) {
                        ExecuteMacroCall(method, words + i, n, subchannel);
                        i += n;
                        continue;
                    }
                }
                const uint64_t pgva = (base_gpu_va != 0) ? (base_gpu_va + static_cast<uint64_t>(i) * 4ull) : 0ull;
                QueueMacroWords(method, words + i, n, subchannel, pgva, from_rem);
            } else if (method == 0x6Du && subchannel < 8u &&
                       (subch_class_[subchannel] & 0xFFu) != 0xB5u && (subchannel != 4u || subch_class_[4] != 0u)) {
                if (pending_macro_method_ != 0) FlushPendingMacro();
                auto& u = upload_[subchannel];
                if (u.active && n > 0) {
                    u.cached_dst = nullptr;
                    u.cached_contig = 0;
                    const uint32_t lines = u.line_count > 0 ? u.line_count : 1u;
                    const uint32_t pitch = u.dst_pitch > 0 ? u.dst_pitch : u.line_len;
                    const auto* src_bytes = reinterpret_cast<const uint8_t*>(words + i);
                    size_t src_off = 0;
                    const size_t src_total = n * 4u;
                    const uint64_t first_gva = u.dst_addr + static_cast<uint64_t>(u.cur_line) * pitch + u.line_off;
                    uint64_t last_end = first_gva;
                    while (src_off < src_total && u.cur_line < lines) {
                        const size_t rem_line = u.line_len - u.line_off;
                        const size_t take = (src_total - src_off < rem_line) ? (src_total - src_off) : rem_line;
                        const uint64_t gva = u.dst_addr + static_cast<uint64_t>(u.cur_line) * pitch + u.line_off;
                        bool skip_guest_wr = false;
                        if (__builtin_expect(u.may_hit_ssbo, 0)) {
                            const bool rec = RecordInlineSsboWrite(gva, src_bytes + src_off, take);
                            skip_guest_wr = rec && (!passes_.empty() || !computes_.empty()) && IsInsideGpuWrittenSsbo(gva, take);
                        }
                        if (!skip_guest_wr) {
                            WriteGuestBytes(gva, src_bytes + src_off, take);
                        }
                        if (gva + take > last_end) last_end = gva + take;
                        src_off += take;
                        u.line_off += static_cast<uint32_t>(take);
                        if (u.line_off >= u.line_len) {
                            u.line_off = 0;
                            ++u.cur_line;
                        }
                    }
                    if (last_end > first_gva) InvalidateGuestCbuf(first_gva, last_end - first_gva);
                }
            } else if (method >= kM3dCbDataFirst && method <= kM3dCbDataLast) {
                if (pending_macro_method_ != 0) FlushPendingMacro();
                UploadInlineWords(words + i, n);
                if (__builtin_expect((regs_[kM3dPipelineBase + 0x10 + 6] |
                                      regs_[kM3dPipelineBase + 0x10 + 5] |
                                      regs_[kM3dPipelineBase + 0x10 + 1]) == 0u, 0)) {
                    const size_t take = n < 64 ? n : 64;
                    std::memcpy(inline_ubo_words_, words + i, take * 4);
                    inline_ubo_count_ = static_cast<uint32_t>(take);
                }
            } else {
                if (pending_macro_method_ != 0) FlushPendingMacro();
                if (subchannel == 0 && subch0_m3d && !shadow_ram_special_ && method < kNumRegs && !method_needs_action_[method]) {
                    if (n > 0) {
                        const uint32_t nv = words[i + n - 1u];
                        if (regs_[method] != nv) {
                            regs_[method] = nv;
                            jit_ctx_.state_dirty_mask |= reg_dirty_bits_[method];
                        }
                    }
                } else if (subchannel == 0 && subch0_m3d && !shadow_ram_special_ && method < kNumRegs) {
                    for (size_t k = 0; k < n; ++k) {
                        if (!TryFastM3dAction(method, words[i + k])) {
                            WriteMethod(method, words[i + k], subchannel);
                            if (method == 0x0u) refresh_subch0();
                        }
                    }
                } else if (subchannel == 1 && method < 0x800u && !compute_method_needs_action_[method]) {
                    if (n > 0) compute_regs_[method] = words[i + n - 1u];
                } else {
                    for (size_t k = 0; k < n; ++k) {
                        WriteMethod(method, words[i + k], subchannel);
                        if (subchannel == 0 && method == 0x0u) refresh_subch0();
                    }
                }
            }
            i += n;
            if (n < arg_count) {
                rem_words_ = arg_count - static_cast<uint32_t>(n);
                rem_mode_ = 3u;
                rem_method_ = ((subchannel == 0 || subchannel == 1) && method >= kM3dMacroBase)
                                  ? (method | 1u)
                                  : method;
                rem_subch_ = subchannel;
            }
        }
    }
    --parse_depth_;
    return i;
}

void Stage1FrontEnd::EndFrame() {
    if (parked_channels_ != 0) ResumeParkedChannels(ResumeMode::Seal);
    if (pending_macro_method_ != 0) FlushPendingMacro();
    FlushActiveRt();
    rem_words_ = 0;
    if (rcu_dirty_) {
        buffer_cache_.Publish();
        texture_cache_.Publish();
        rcu_dirty_ = false;
    }
    stats_.passes_built = static_cast<uint32_t>(passes_.size());
    stats_.draws_built = static_cast<uint32_t>(draws_.size());
    stats_.parse_ms = static_cast<double>(frame_parse_ns_) / 1e6;
    if (prof_frame_) {
        uint32_t top_sl[6]{};
        uint64_t top_ns[6]{};
        for (uint32_t sl = 0; sl < 256u; ++sl) {
            const uint64_t ns = prof_macro_slot_ns_[sl];
            if (ns == 0) continue;
            for (uint32_t k = 0; k < 6u; ++k) {
                if (ns > top_ns[k]) {
                    for (uint32_t j = 5u; j > k; --j) { top_ns[j] = top_ns[j - 1u]; top_sl[j] = top_sl[j - 1u]; }
                    top_ns[k] = ns; top_sl[k] = sl;
                    break;
                }
            }
        }
        platform::Log("PROF_LIVE_PARSE: total=%.2f ms | pb=%u(w=%u) macro=%.2f(n=%u) ed=%.2f(cb=%.2f snap=%.2f[%u/%.0fKB] match=%.2f rest=%.2f) cbi=%.2f(w=%u noop=%u bumps=%u) qmd=%.2f(n=%u) wm=%.2f(n=%u) | draws=%u(mesh=%u) hint=%u/%u linear3d=%u sh=%u/%u fast_poll=%u/%u",
                      stats_.parse_ms, prof_pb_calls_, stats_.pushbuffer_words,
                      static_cast<double>(prof_macro_ns_) / 1e6, stats_.macro_calls,
                      static_cast<double>(prof_emit_draw_ns_) / 1e6,
                      static_cast<double>(prof_emit_cbuf_ns_) / 1e6,
                      static_cast<double>(prof_snap_ns_) / 1e6, prof_snap_cnt_,
                      static_cast<double>(prof_snap_bytes_) / 1024.0,
                      static_cast<double>(prof_cbuf_match_ns_) / 1e6,
                      static_cast<double>(prof_emit_draw_ns_ - prof_emit_cbuf_ns_) / 1e6,
                      static_cast<double>(prof_cb_inline_ns_) / 1e6, stats_.cb_inline_words, prof_cb_noop_,
                      prof_cbuf_cache_bumps_,
                      static_cast<double>(prof_qmd_ns_) / 1e6, prof_qmd_cnt_,
                      static_cast<double>(prof_wm_ns_) / 1e6, prof_wm_calls_,
                      stats_.draws_built, prof_mesh_draws_, prof_hint_hits_, prof_hint_misses_, prof_linear_calls_,
                      shadow_dirty_cnt_, prof_shadow_macro_calls_, prof_fast_polls_, prof_polls_);
        platform::Log("PROF_LIVE_PARSE_TOP: 0x%03x(%u:%.2fms) 0x%03x(%u:%.2fms) 0x%03x(%u:%.2fms) 0x%03x(%u:%.2fms) 0x%03x(%u:%.2fms) 0x%03x(%u:%.2fms)",
                      kM3dMacroBase + top_sl[0] * 2u, prof_macro_slot_cnt_[top_sl[0]], static_cast<double>(top_ns[0]) / 1e6,
                      kM3dMacroBase + top_sl[1] * 2u, prof_macro_slot_cnt_[top_sl[1]], static_cast<double>(top_ns[1]) / 1e6,
                      kM3dMacroBase + top_sl[2] * 2u, prof_macro_slot_cnt_[top_sl[2]], static_cast<double>(top_ns[2]) / 1e6,
                      kM3dMacroBase + top_sl[3] * 2u, prof_macro_slot_cnt_[top_sl[3]], static_cast<double>(top_ns[3]) / 1e6,
                      kM3dMacroBase + top_sl[4] * 2u, prof_macro_slot_cnt_[top_sl[4]], static_cast<double>(top_ns[4]) / 1e6,
                      kM3dMacroBase + top_sl[5] * 2u, prof_macro_slot_cnt_[top_sl[5]], static_cast<double>(top_ns[5]) / 1e6);
        platform::Log("PROF_LIVE_CSBAR: elided=%u | frm=%u wfi=%u inv_sh=%u inv_tex=%u sem=%u puller=%u draw=%u copy=%u qmd_dep=%u",
                      prof_csbar_cnt_[9], prof_csbar_cnt_[0], prof_csbar_cnt_[1], prof_csbar_cnt_[2],
                      prof_csbar_cnt_[3], prof_csbar_cnt_[4], prof_csbar_cnt_[5], prof_csbar_cnt_[6],
                      prof_csbar_cnt_[7], prof_csbar_cnt_[8]);
        prof_frame_ = false;
    }
    if (dbg_state_ && dbg_state_->flag_profile_once.load(std::memory_order_acquire) != 0u) {
        prof_next_frame_ = true;
    }
    static uint32_t end_frames = 0;
    ++end_frames;
    if (end_frames == 5u) {
        for (const auto& p : passes_) {
            platform::Log("stage1: pass[%u] draws=%u clear=%d rgba=(%.2f,%.2f,%.2f,%.2f) vp=%ux%u",
                          p.pass_index, p.draw_count, p.clear_on_load ? 1 : 0,
                          p.clear_color[0], p.clear_color[1], p.clear_color[2], p.clear_color[3],
                          p.width, p.height);
        }
    }
}

} // namespace mariachii::gpu
