#pragma once

#include "slic3r/GUI/GUI.hpp"

#include <string>

namespace Slic3r::GUI {

class WebPrintHostApplication
{
public:
    std::string current_language_code() const { return "en"; }
};

WebPrintHostApplication& wxGetApp();

} // namespace Slic3r::GUI
