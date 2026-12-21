#pragma once

#include <cstdint>

namespace mariachii::memory {

// The renderer can identify interactive 3D workloads before the conservative
// boot window expires. Loading, fragmented and pressure paths keep their reserve.
struct SceneResidency {
    static constexpr bool Steady(uint32_t streak, uint32_t video_cooldown, bool transition) {
        return streak >= 20u && !video_cooldown && !transition;
    }
    static constexpr bool Early(bool steady, uint64_t free, uint64_t largest, uint32_t policy) {
        return (policy & 1u) && steady && free != UINT64_MAX && largest != UINT64_MAX &&
               ((free >= (5376ull << 20) && largest >= (128ull << 20)) ||
                ((policy & 4u) && free >= (5120ull << 20) && largest >= (192ull << 20)));
    }
    static constexpr uint32_t ParkReserve(bool steady, uint64_t largest, uint32_t policy,
                                          uint32_t reserve) {
        // When large contiguous allocations remain possible, give streaming
        // textures and their backing pages a slight reuse margin while keeping
        // the ~5.0 GiB Direct Memory reserve needed for heavy scenes and Fat/Slim PS5.
        return (policy & 4u) && steady && reserve == 5120u && largest != UINT64_MAX &&
               largest >= (192ull << 20) ? 4992u : reserve;
    }
    struct Watermarks { uint64_t low, high; };
    static constexpr Watermarks TextureLimits(bool steady, bool playing, uint64_t largest,
                                               uint64_t vram, uint64_t soft_budget,
                                               uint32_t low, uint32_t high, uint32_t policy) {
        if ((policy & 2u) && steady && playing && largest >= (128ull << 20) &&
            vram < soft_budget && low == 1024u && high == 1280u) {
            low = 800u;
            high = 928u;
        }
        return {uint64_t{low} << 20, uint64_t{high < low ? low : high} << 20};
    }
};

} // namespace mariachii::memory
