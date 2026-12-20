#pragma once

#include "gpu/capture_reads.h"
#include "gpu/tegra_swizzle.h"
#include "platform/ps5/log.h"

#include <algorithm>
#include <cstring>

namespace mariachii::gpu {

struct TextureMapping {
    const uint8_t* fastmem = nullptr;
    uint64_t (*translate)(uint64_t, uint64_t*, void*) = nullptr;
    void* user = nullptr;
    CaptureReads* capture = nullptr;
};

// Read one bounded window before allowing the workers to untile it. A GPU
// mapping may end in the middle of a GOB, even when the image itself is dense.
struct VolumeSource {
    TextureMapping map;
    uint64_t gpu_va;
    const uint8_t* first;
    size_t contiguous;
    platform::GuestParallelForFn parallel;
    void* context;

    const uint8_t* Read(size_t off, size_t bytes, uint8_t* scratch) const {
        if (!map.translate) {
            if (!first || (contiguous && (off > contiguous || bytes > contiguous - off))) return nullptr;
            return platform::ReadGuestRangeNoUnpack(first + off, bytes, scratch, bytes, parallel, context);
        }
        if (!map.fastmem) return nullptr;
        size_t done = 0;
        while (done < bytes) {
            uint64_t span = 0;
            const uint64_t cpu = map.translate(gpu_va + off + done, &span, map.user);
            const size_t n = std::min<size_t>(bytes - done, span);
            if (!n || cpu < 0x100000 || cpu >= (1ull << 38) || n > (1ull << 38) - cpu) return nullptr;
            if (map.capture) map.capture->Observe(cpu, static_cast<uint32_t>(n));
            const auto* part = platform::ReadGuestRangeNoUnpack(map.fastmem + cpu, n, scratch + done, n,
                                                               parallel, context);
            if (!part) return nullptr;
            if (n == bytes) return part;
            if (part != scratch + done) std::memcpy(scratch + done, part, n);
            done += n;
        }
        return scratch;
    }

    bool Stage(uint8_t* dst, const TegraMipLevelInfo& level, uint32_t bpb, bool maxwell,
               uint8_t* scratch, size_t capacity) const {
        const size_t block = size_t(level.bh_gobs) * level.bd_gobs * 512;
        if (!block || !level.gobs_x || !level.blocks_h || !level.src_bytes ||
            level.src_bytes % block || capacity < block || !scratch || !dst) return false;
        struct Window {
            uint8_t* dst;
            const uint8_t* src;
            const TegraMipLevelInfo* level;
            size_t block;
            uint32_t bpb, first;
            bool maxwell;
        };
        const auto untile = [](uint32_t begin, uint32_t end, uint32_t, void* user) {
            auto& w = *static_cast<Window*>(user);
            DeswizzleVolumeTiles(w.dst, w.src + begin * w.block, *w.level, w.bpb,
                                 w.first + begin, end - begin, w.maxwell);
        };
        const size_t window = capacity / block * block;
        for (size_t pos = 0; pos < level.src_bytes; pos += window) {
            const size_t bytes = std::min(window, level.src_bytes - pos);
            const auto* src = Read(level.src_offset + pos, bytes, scratch);
            if (!src) return false;
            Window work{dst, src, &level, block, bpb, static_cast<uint32_t>(pos / block), maxwell};
            const auto count = static_cast<uint32_t>(bytes / block);
            if (parallel && bytes >= 256u * 1024u) parallel(count, untile, &work, context);
            else untile(0, count, 0, &work);
        }
        return true;
    }
};

} // namespace mariachii::gpu
