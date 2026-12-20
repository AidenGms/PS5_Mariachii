#pragma once

#include <cstdint>

namespace mariachii::gpu {

// A view that straddles two allocations connects both owners, including
// any views crossing the far end. Only combine fully shadowed byte ranges.
// Guest GPU addresses are 40-bit. Work in offsets to avoid end wrap.
struct StorageSpan {
    static constexpr uint32_t kMaxShadow = 512u * 1024u;
    uint64_t base;
    uint32_t bytes;

    template<class Indices, class Entries>
    bool Expand(const Indices& indices, const Entries& entries) {
        if (!bytes || bytes > kMaxShadow) return false;
        uint32_t end = bytes;
        uint32_t previous;
        do {
            previous = end;
            for (const auto index : indices) {
                if (index >= entries.size()) continue;
                const auto& other = entries[index];
                if (!other.gpu_written || !other.host_va[0] || !other.size) continue;
                if (other.guest_va < base) {
                    // A different allocation already covers the proposed start.
                    if (base - other.guest_va < other.size) return false;
                    continue;
                }
                const auto off = other.guest_va - base;
                if (off >= end) continue;
                if (other.size > kMaxShadow - off) return false;
                const auto next = static_cast<uint32_t>(off) + other.size;
                if (end < next) end = next;
            }
        } while (previous != end);
        bytes = end;
        return true;
    }
};

} // namespace mariachii::gpu
