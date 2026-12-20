#pragma once

#include "loader/title_language.h"

#include <cstdint>
#include <iterator>
#include <string_view>

namespace mariachii::ui {

// Display order follows the November 2026 Steam language survey. The tags
// remain stable across changes to the grid or the regional illustrations.
struct InterfaceLanguage {
    const char* tag;
    const char* region;
    const char* native;
    const char* english;
};
inline constexpr InterfaceLanguage kInterfaceLanguages[]{
    {"en", "us", "English", "English"},
    {"zh-hans", "cn", "简体中文", "Simplified Chinese"},
    {"ru", "ru", "Русский", "Russian"},
    {"es", "es", "Español (España)", "Spanish (Spain)"},
    {"pt-br", "br", "Português (Brasil)", "Portuguese (Brazil)"},
    {"de", "de", "Deutsch", "German"},
    {"fr", "fr", "Français", "French"},
    {"ja", "jp", "日本語", "Japanese"},
    {"pl", "pl", "Polski", "Polish"},
    {"ko", "kr", "한국어", "Korean"},
    {"tr", "tr", "Türkçe", "Turkish"},
    {"zh-hant", "tw", "繁體中文", "Traditional Chinese"},
    {"es-419", "mx", "Español (Latinoamérica)", "Spanish (Latin America)"},
    {"th", "th", "ไทย", "Thai"},
    {"uk", "ua", "Українська", "Ukrainian"},
    {"it", "it", "Italiano", "Italian"},
    {"cs", "cz", "Čeština", "Czech"},
    {"hu", "hu", "Magyar", "Hungarian"},
    {"pt", "pt", "Português (Portugal)", "Portuguese (Portugal)"},
    {"sv", "se", "Svenska", "Swedish"},
};
inline constexpr unsigned kInterfaceCount = std::size(kInterfaceLanguages);
inline constexpr unsigned SafeInterface(unsigned index) { return index < kInterfaceCount ? index : 0; }
inline constexpr unsigned InterfaceIndex(std::string_view tag) {
    for (unsigned i = 0; i < kInterfaceCount; ++i)
        if (kInterfaceLanguages[i].tag == tag) return i;
    return 0;
}

struct LanguageChoice {
    unsigned flag;
    const char* native;
    const char* english;
};

inline constexpr LanguageChoice InterfaceChoice(unsigned index) {
    const auto& lang = kInterfaceLanguages[SafeInterface(index)];
    return {SafeInterface(index), lang.native, index ? lang.english : "United States"};
}

// Keep regional pairs together. Only the control slot is stored in a profile.
inline constexpr unsigned kGameGrid[] = {
    0,  1,  2,  // English (US and UK), Japanese
    3,  9,  4,  // French (France and Canada), German
    6,  5,  7,  // Spanish (Spain and Latin America), Italian
    10, 15, 8,  // Portuguese (Portugal and Brazil), Dutch
    14, 13, 12, // Chinese (Simplified and Traditional), Korean
    11, 16, 17, // Russian, Polish, Thai
};
inline constexpr unsigned kGameColumns = 3;
static_assert(std::size(kGameGrid) == loader::kControlSlots);

inline constexpr unsigned GameLanguageCell(unsigned slot) {
    for (unsigned i = 0; i < std::size(kGameGrid); ++i)
        if (kGameGrid[i] == slot) return i;
    return 0;
}

// The three additional regions follow the interface flags in flags.png.
inline constexpr LanguageChoice GameChoice(unsigned slot) {
    const std::string_view tag(loader::kTitleLanguages[loader::SafeGameLanguage(slot)].tag);
    if (tag == "en-gb") return {kInterfaceCount, "English (UK)", "United Kingdom"};
    if (tag == "nl") return {kInterfaceCount + 1, "Nederlands", "Dutch"};
    if (tag == "fr-ca") return {kInterfaceCount + 2, "Français (Canada)", "French (Canada)"};
    auto choice = InterfaceChoice(InterfaceIndex(tag));
    if (tag == "en") choice.native = "English (US)";
    if (tag == "fr") return {choice.flag, "Français (France)", "French (France)"};
    return choice;
}

struct InterfaceText {
#define LABEL(id, value) const char* id;
#include "ui/locales/en.inc"
#undef LABEL
};

const InterfaceText& Words(unsigned index);
// Used for fixed button names, notices and loading stages only. User content
// and the game catalog never go through this lookup.
const char* Translate(unsigned index, const char* label);

template<class Visit>
void EachLabel(unsigned index, Visit visit) {
    const auto& text = Words(index);
#define LABEL(id, value) visit(text.id);
#include "ui/locales/en.inc"
#undef LABEL
}
} // namespace mariachii::ui
