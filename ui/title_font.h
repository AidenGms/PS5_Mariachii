#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace mariachii::ui {

// Supplement the built-in Latin atlas with glyphs used by the current library.
// All measurements below are in em units, independent of the UI text size.
struct TitleFont {
    struct Glyph {
        float x, y, width, height, advance;
        float u0, v0, u1, v1;
    };
    std::unordered_map<uint32_t, Glyph> glyphs;
    std::vector<uint32_t> codes;
    unsigned language = 0;
    uint32_t width = 0, height = 0;
    bool Bake(std::vector<uint8_t>& pixels);
};

} // namespace mariachii::ui
