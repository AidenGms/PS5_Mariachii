#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mariachii::loader {

// Keep the control-data slot order. Use tags on disk so new slots never
// reinterpret the language saved in an existing configuration.
struct TitleLanguage {
    const char* control;
    const char* tag;
    uint8_t related;
};
inline constexpr TitleLanguage kTitleLanguages[] = {
    {"AmericanEnglish", "en", 1},
    {"BritishEnglish", "en-gb", 0},
    {"Japanese", "ja", 2},
    {"French", "fr", 9},
    {"German", "de", 4},
    {"LatinAmericanSpanish", "es-419", 6},
    {"Spanish", "es", 5},
    {"Italian", "it", 7},
    {"Dutch", "nl", 8},
    {"CanadianFrench", "fr-ca", 3},
    {"Portuguese", "pt", 15},
    {"Russian", "ru", 11},
    {"Korean", "ko", 12},
    {"TraditionalChinese", "zh-hant", 13},
    {"SimplifiedChinese", "zh-hans", 14},
    {"BrazilianPortuguese", "pt-br", 10},
    {"Polish", "pl", 16},
    {"Thai", "th", 17},
    // The remaining tags are for named records, not numbered control slots.
    {"Turkish", "tr", 18},
    {"Ukrainian", "uk", 19},
    {"Czech", "cs", 20},
    {"Hungarian", "hu", 21},
    {"Swedish", "sv", 22},
};
inline constexpr unsigned kControlSlots = 18;
inline constexpr unsigned kLanguageCount = std::size(kTitleLanguages);
inline constexpr unsigned kNeutralLanguage = kLanguageCount;
inline constexpr unsigned kUnknownLanguage = 255;
inline constexpr unsigned SafeLanguage(unsigned index) { return index < kLanguageCount ? index : 0; }

inline unsigned LanguageTag(std::string_view tag) {
    for (unsigned i = 0; i < kLanguageCount; ++i)
        if (tag == kTitleLanguages[i].tag) return i;
    return tag == "mul" ? kNeutralLanguage : kUnknownLanguage;
}

inline unsigned ControlLanguage(std::string_view name) {
    for (unsigned i = 0; i < kLanguageCount; ++i)
        if (name == kTitleLanguages[i].control) return i;
    return kUnknownLanguage;
}

struct LocalizedTitle {
    unsigned language;
    std::string name;
};
using LocalizedTitles = std::vector<LocalizedTitle>;

inline const std::string* NameIn(const LocalizedTitles& names, unsigned lang) {
    for (const auto& item : names)
        if (item.language == lang && !item.name.empty()) return &item.name;
    return nullptr;
}

} // namespace mariachii::loader
