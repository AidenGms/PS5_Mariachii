#include "ui/title_font.h"
#include "ui/assets.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <zstd.h>
#include <algorithm>
#include <cstring>

namespace mariachii::ui {
namespace {
constexpr unsigned kCell = 64;
constexpr unsigned kEm = 52;

enum class Script { Latin, Cjk, Thai };
Script Classify(uint32_t cp) {
    if (cp >= 0x0e00 && cp <= 0x0e7f) return Script::Thai;
    if (cp >= 0x2e80 || (cp >= 0x1100 && cp < 0x1200) || (cp >= 0x25a0 && cp < 0x2600))
        return Script::Cjk;
    return Script::Latin;
}

bool FontBytes(const char* file, std::vector<uint8_t>& bytes) {
    std::vector<uint8_t> packed;
    if (!ReadAsset(file, packed)) return false;
    const auto size = ZSTD_getFrameContentSize(packed.data(), packed.size());
    if (!size || size > 24u << 20) return false;
    bytes.resize(size);
    return ZSTD_decompress(bytes.data(), bytes.size(), packed.data(), packed.size()) == size;
}
} // namespace

bool TitleFont::Bake(std::vector<uint8_t>& pixels) {
    if (codes.empty() || codes.size() > 4096) return false;
    FT_Library library = nullptr;
    if (FT_Init_FreeType(&library)) return false;
    const unsigned columns = codes.size() <= 256 ? 16 : codes.size() <= 1024 ? 32 : 64;
    width = columns * kCell;
    height = static_cast<uint32_t>((codes.size() + columns - 1) / columns) * kCell;
    pixels.assign(size_t(width) * height, 0);
    glyphs.clear();
    for (auto script : {Script::Latin, Script::Thai, Script::Cjk}) {
        if (std::none_of(codes.begin(), codes.end(), [=](auto cp) { return Classify(cp) == script; })) continue;
        const char* file = script == Script::Cjk ? "titles-cjk.zst" :
                           script == Script::Thai ? "titles-thai.zst" : "titles-latin.zst";
        // The collection has separate Japanese, Korean and Chinese glyph forms.
        const long face_index = script != Script::Cjk ? 0 : language == 12 ? 1 :
                                language == 14 ? 2 : language == 13 ? 3 : 0;
        std::vector<uint8_t> font;
        FT_Face face = nullptr;
        if (!FontBytes(file, font) ||
            FT_New_Memory_Face(library, font.data(), static_cast<FT_Long>(font.size()), face_index, &face))
            continue;
        if (!FT_Set_Pixel_Sizes(face, 0, kEm)) {
            for (const auto code : codes) {
                if (Classify(code) != script) continue;
                const auto index = FT_Get_Char_Index(face, code);
                if (!index || FT_Load_Glyph(face, index, FT_LOAD_RENDER | FT_LOAD_NO_HINTING)) continue;
                const auto& g = *face->glyph;
                const auto& b = g.bitmap;
                if (b.width > kCell - 2 || b.rows > kCell - 2 || b.pitch < 0 || b.pixel_mode != FT_PIXEL_MODE_GRAY)
                    continue;
                const auto pos = static_cast<unsigned>(glyphs.size());
                const unsigned x = pos % columns * kCell + 1, y = pos / columns * kCell + 1;
                for (unsigned j = 0; j < b.rows && b.width; ++j)
                    std::memcpy(pixels.data() + (y + j) * width + x, b.buffer + j * b.pitch, b.width);
                constexpr float em = 1.f / kEm;
                const float w = 1.f / width, h = 1.f / height;
                glyphs.emplace(code, Glyph{
                    g.bitmap_left * em, -g.bitmap_top * em, b.width * em, b.rows * em, g.advance.x / 64.f * em,
                    x * w, y * h, (x + b.width) * w, (y + b.rows) * h});
            }
        }
        FT_Done_Face(face);
    }
    FT_Done_FreeType(library);
    return !glyphs.empty();
}
} // namespace mariachii::ui
