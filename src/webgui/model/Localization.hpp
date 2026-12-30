#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace orca::web {

struct UiLanguage
{
    std::string code;
    std::string label;
};

std::vector<UiLanguage> available_ui_languages();
std::string normalize_ui_language(std::string_view requested);
std::string ui_language_label(std::string_view code);
std::filesystem::path ui_language_po_path(std::string_view code);

} // namespace orca::web
