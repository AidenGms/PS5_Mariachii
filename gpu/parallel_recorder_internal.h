#pragma once

#include "gpu/parallel_recorder.h"
#include "gpu/tegra_regs.h"

namespace mariachii::gpu {

inline size_t AlignUp(size_t val, size_t align) {
    return align > 1 ? ((val + align - 1) & ~(align - 1)) : val;
}

inline VkFormat MapImgFormatToVk(uint8_t img_fmt) {
    switch (img_fmt) {
    case 1u: return VK_FORMAT_R8_UINT;
    case 2u: return VK_FORMAT_R8_SINT;
    case 3u: return VK_FORMAT_R16_UINT;
    case 4u: return VK_FORMAT_R16_SINT;
    case 5u: return VK_FORMAT_R32_UINT;
    case 6u: return VK_FORMAT_R32G32_UINT;
    case 7u: return VK_FORMAT_R32G32B32A32_UINT;
    default: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

inline VkFormat TicFormatToRtVk(uint32_t tic_fmt, uint32_t comp_type, bool srgb) {
    const bool is_uint = (comp_type == 4u);
    const bool is_sint = (comp_type == 3u);
    const bool is_snorm = (comp_type == 1u || comp_type == 5u);
    const bool is_unorm = (comp_type == 2u || comp_type == 6u);
    switch (tic_fmt) {
    case 0x01u: return is_uint ? VK_FORMAT_R32G32B32A32_UINT : (is_sint ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_SFLOAT);
    case 0x03u: return is_unorm ? VK_FORMAT_R16G16B16A16_UNORM : (is_snorm ? VK_FORMAT_R16G16B16A16_SNORM : (is_uint ? VK_FORMAT_R16G16B16A16_UINT : (is_sint ? VK_FORMAT_R16G16B16A16_SINT : VK_FORMAT_R16G16B16A16_SFLOAT)));
    case 0x04u: return is_uint ? VK_FORMAT_R32G32_UINT : (is_sint ? VK_FORMAT_R32G32_SINT : VK_FORMAT_R32G32_SFLOAT);
    case 0x08u: case 0x07u:
        if (srgb) return VK_FORMAT_R8G8B8A8_SRGB;
        if (is_snorm) return VK_FORMAT_R8G8B8A8_SNORM;
        if (is_uint) return VK_FORMAT_R8G8B8A8_UINT;
        if (is_sint) return VK_FORMAT_R8G8B8A8_SINT;
        return VK_FORMAT_R8G8B8A8_UNORM;
    case 0x09u: return is_uint ? VK_FORMAT_A2B10G10R10_UINT_PACK32 : VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 0x0Cu: return is_unorm ? VK_FORMAT_R16G16_UNORM : (is_snorm ? VK_FORMAT_R16G16_SNORM : (is_uint ? VK_FORMAT_R16G16_UINT : (is_sint ? VK_FORMAT_R16G16_SINT : VK_FORMAT_R16G16_SFLOAT)));
    case 0x0Fu: return is_uint ? VK_FORMAT_R32_UINT : (is_sint ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_SFLOAT);
    case 0x18u: return is_snorm ? VK_FORMAT_R8G8_SNORM : (is_uint ? VK_FORMAT_R8G8_UINT : (is_sint ? VK_FORMAT_R8G8_SINT : VK_FORMAT_R8G8_UNORM));
    case 0x1Bu: return is_unorm ? VK_FORMAT_R16_UNORM : (is_snorm ? VK_FORMAT_R16_SNORM : (is_uint ? VK_FORMAT_R16_UINT : (is_sint ? VK_FORMAT_R16_SINT : VK_FORMAT_R16_SFLOAT)));
    case 0x1Du: return is_snorm ? VK_FORMAT_R8_SNORM : (is_uint ? VK_FORMAT_R8_UINT : (is_sint ? VK_FORMAT_R8_SINT : VK_FORMAT_R8_UNORM));
    case 0x21u: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    default: return VK_FORMAT_UNDEFINED;
    }
}

inline bool RtVkFmtCompatible(VkFormat slot_fmt, bool slot_is_srgb, VkFormat want_fmt) {
    if (want_fmt == VK_FORMAT_UNDEFINED) return true;
    if (slot_fmt == want_fmt) return true;
    if (slot_is_srgb && tegra::SrgbToUnormAlias(slot_fmt) == want_fmt) return true;
    if (tegra::IsVkFormatSrgb(want_fmt) && tegra::SrgbToUnormAlias(want_fmt) == slot_fmt) return true;
    return false;
}

inline uint32_t VkFormatTexelBpp(VkFormat fmt) {
    switch (fmt) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: return 1u;
    case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_A1R5G5B5_UNORM_PACK16: return 2u;
    case VK_FORMAT_R16G16B16A16_UNORM: case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: return 8u;
    case VK_FORMAT_R32G32B32A32_SFLOAT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: return 16u;
    default: return 4u;
    }
}

struct TexelBufferInfo {
    uint64_t gva = 0;
    uint32_t elems = 1u;
    uint32_t byte_size = 256u;
    uint32_t want_sz = 256u;
    uint32_t bpp = 16u;
    VkFormat vk_fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
};

inline TexelBufferInfo DecodeTexelBufferTic(const uint32_t tic[8], uint8_t img_format, bool is_storage) {
    TexelBufferInfo out{};
    const uint32_t hdr_ver = (tic[2] >> 21) & 7u;
    const uint32_t tic_fmt = tic[0] & 0x7Fu;
    const uint32_t comp_type = (tic[0] >> 7) & 7u;
    VkFormat vk_fmt = VK_FORMAT_UNDEFINED;
    if (is_storage && img_format != 0u) {
        vk_fmt = MapImgFormatToVk(img_format);
    }
    if (vk_fmt == VK_FORMAT_UNDEFINED) {
        vk_fmt = TicFormatToRtVk(tic_fmt, comp_type, false);
    }
    if (vk_fmt == VK_FORMAT_UNDEFINED) {
        vk_fmt = MapImgFormatToVk(img_format);
    }
    // Lichii SPIR-V always declares non-storage TextureBuffers (OpTypeImage Buffer Sampled=1)
    // with Sampled Type = F32 and bitcasts integer loads to U32. Binding an integer VkFormat
    // (e.g. R32_UINT) to an F32 OpTypeImage is Vulkan UB and corrupts loads on NVIDIA/strict GPUs.
    if (!is_storage) {
        switch (vk_fmt) {
        case VK_FORMAT_R32_UINT:
        case VK_FORMAT_R32_SINT: vk_fmt = VK_FORMAT_R32_SFLOAT; break;
        case VK_FORMAT_R32G32_UINT:
        case VK_FORMAT_R32G32_SINT: vk_fmt = VK_FORMAT_R32G32_SFLOAT; break;
        case VK_FORMAT_R32G32B32A32_UINT:
        case VK_FORMAT_R32G32B32A32_SINT: vk_fmt = VK_FORMAT_R32G32B32A32_SFLOAT; break;
        default: break;
        }
    }
    const uint32_t bpp = VkFormatTexelBpp(vk_fmt);
    const uint64_t elems = (hdr_ver == 0u)
                               ? (static_cast<uint64_t>(((tic[3] & 0xFFFFu) << 16) | (tic[4] & 0xFFFFu)) + 1ull)
                               : (static_cast<uint64_t>(tic[4] & 0xFFFFu) + 1ull);
    uint64_t raw_bytes = elems * static_cast<uint64_t>(bpp);
    constexpr uint64_t kMaxTbufBytes = 32ull * 1024ull * 1024ull;
    if (raw_bytes > kMaxTbufBytes) raw_bytes = kMaxTbufBytes;
    const uint32_t byte_size = static_cast<uint32_t>(raw_bytes > 0ull ? raw_bytes : static_cast<uint64_t>(bpp));
    const uint64_t align_mask = (bpp > 1u) ? ~static_cast<uint64_t>(bpp - 1u) : ~0ull;
    out.gva = ((static_cast<uint64_t>(tic[2] & 0xFFFFu) << 32) | tic[1]) & align_mask;
    out.elems = static_cast<uint32_t>(elems > 0xFFFFFFFFull ? 0xFFFFFFFFull : elems);
    out.byte_size = byte_size;
    out.want_sz = byte_size < 256u ? 256u : byte_size;
    out.bpp = bpp;
    out.vk_fmt = vk_fmt;
    return out;
}

inline uint32_t ClampTexelBufferRange(uint32_t avail_sz, uint32_t byte_size, uint32_t bpp) {
    uint32_t eff = (avail_sz < byte_size) ? avail_sz : byte_size;
    if (bpp > 1u) eff -= (eff % bpp);
    return (eff > 0u) ? eff : (bpp > 0u ? bpp : 16u);
}

} // namespace mariachii::gpu
