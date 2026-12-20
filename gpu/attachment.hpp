#pragma once
#include <vulkan/vulkan.h>

namespace mariachii::gpu {

// A load or blend consumes the previous color. Depth and stencil tests may
// read even when the shader does not write the corresponding attachment.
constexpr VkAccessFlags attachment_access(bool depth, bool read, bool write) {
    VkAccessFlags access = 0;
    if (read) access |= depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    if (write) access |= depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    return access;
}

// For imported barriers lacking a load declaration, conservatively include
// the matching read in the same dependency. Preserve unrelated access bits.
constexpr VkAccessFlags preserve_attachment(VkAccessFlags dst) {
    if (dst & VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT) dst |= VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
    if (dst & VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) dst |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    return dst;
}
} // namespace mariachii::gpu
