#pragma once

#include "wx/string.h"

#include <string>

namespace Slic3r {
class AppConfig;

namespace GUI {

AppConfig* get_app_config();
wxString from_u8(const std::string& value);
std::string into_u8(const wxString& value);

} // namespace GUI
} // namespace Slic3r
