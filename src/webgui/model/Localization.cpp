#include "Localization.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>

namespace orca::web {
namespace {

struct KnownLanguage
{
    const char* code;
    const char* label;
};

constexpr std::array<KnownLanguage, 24> known_languages{{
    {"en", "English"},
    {"ca", "Català"},
    {"cs", "Čeština"},
    {"de", "Deutsch"},
    {"es", "Español"},
    {"eu", "Euskara"},
    {"fr", "Français"},
    {"gl", "Galego"},
    {"hu", "Magyar"},
    {"it", "Italiano"},
    {"ja", "日本語"},
    {"ko", "한국어"},
    {"lt", "Lietuvių"},
    {"nl", "Nederlands"},
    {"pl", "Polski"},
    {"pt_BR", "Português (Brasil)"},
    {"ru", "Русский"},
    {"sv", "Svenska"},
    {"th", "ไทย"},
    {"tr", "Türkçe"},
    {"uk", "Українська"},
    {"vi", "Tiếng Việt"},
    {"zh_CN", "简体中文"},
    {"zh_TW", "繁體中文"},
}};

std::filesystem::path translation_root()
{
    if (const char* override_path = std::getenv("ORCA_WEB_I18N_DIR"); override_path && *override_path)
        return std::filesystem::path(override_path);
#ifdef ORCA_WEBGUI_I18N_DIR
    return std::filesystem::path(ORCA_WEBGUI_I18N_DIR);
#else
    return {};
#endif
}

std::filesystem::path translation_file(const std::string& code)
{
    const std::filesystem::path root = translation_root();
    if (root.empty() || code.empty() || code == "en")
        return {};
    for (const unsigned char c : code) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return {};
    }
    const std::filesystem::path path = root / code / ("OrcaSlicer_" + code + ".po");
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error ? path : std::filesystem::path{};
}

std::string canonical_code(std::string_view requested)
{
    std::string code;
    code.reserve(requested.size());
    for (const unsigned char c : requested) {
        if (c == '-' || c == ' ')
            code.push_back('_');
        else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            code.push_back(static_cast<char>(c));
    }
    if (code.empty())
        return {};
    auto lower = code;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const KnownLanguage& language : known_languages) {
        const std::string_view known = language.code;
        if (known.size() != lower.size())
            continue;
        bool equal = true;
        for (std::size_t index = 0; index < known.size(); ++index) {
            if (static_cast<char>(std::tolower(static_cast<unsigned char>(known[index]))) != lower[index]) {
                equal = false;
                break;
            }
        }
        if (equal)
            return language.code;
    }
    const std::size_t separator = lower.find('_');
    const std::string base = separator == std::string::npos ? lower : lower.substr(0, separator);
    if (base == "pt")
        return "pt_BR";
    if (base == "zh")
        return "zh_CN";
    for (const KnownLanguage& language : known_languages) {
        const std::string_view known = language.code;
        const std::size_t known_separator = known.find('_');
        const std::string_view known_base = known_separator == std::string_view::npos
                                                ? known
                                                : known.substr(0, known_separator);
        if (known_base.size() == base.size() &&
            std::equal(base.begin(), base.end(), known_base.begin(), [](char left, char right) {
                return left == static_cast<char>(std::tolower(static_cast<unsigned char>(right)));
            }))
            return language.code;
    }
    return {};
}

} // namespace

std::vector<UiLanguage> available_ui_languages()
{
    std::vector<UiLanguage> languages;
    for (const KnownLanguage& language : known_languages) {
        if (std::string_view(language.code) == "en" || !translation_file(language.code).empty())
            languages.push_back({language.code, language.label});
    }
    return languages;
}

std::string normalize_ui_language(std::string_view requested)
{
    const std::string code = canonical_code(requested);
    if (code.empty())
        return "en";
    if (code == "en")
        return code;
    return translation_file(code).empty() ? "en" : code;
}

std::string ui_language_label(std::string_view code)
{
    for (const KnownLanguage& language : known_languages) {
        if (code == language.code)
            return language.label;
    }
    return std::string(code);
}

std::filesystem::path ui_language_po_path(std::string_view code)
{
    const std::string normalized = normalize_ui_language(code);
    return normalized == "en" ? std::filesystem::path{} : translation_file(normalized);
}

} // namespace orca::web
