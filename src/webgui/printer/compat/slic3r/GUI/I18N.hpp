#pragma once

#include "wx/string.h"

#include <string>

namespace Slic3r::GUI::I18N {

inline wxString translate(const char* value)
{
    return wxString::FromUTF8(value == nullptr ? "" : value);
}

inline wxString translate(const std::string& value)
{
    return wxString::FromUTF8(value);
}

inline wxString translate(const wxString& value)
{
    return value;
}

inline std::string translate_utf8(const char* value)
{
    return value == nullptr ? std::string{} : std::string(value);
}

inline std::string translate_utf8(const std::string& value)
{
    return value;
}

inline std::string translate_utf8(const wxString& value)
{
    return value.utf8();
}

} // namespace Slic3r::GUI::I18N

#ifndef L
#define L(value) value
#endif

#ifndef _
#define _(value) Slic3r::GUI::I18N::translate(value)
#endif

#ifndef _L
#define _L(value) Slic3r::GUI::I18N::translate(value)
#endif

#ifndef _u8L
#define _u8L(value) Slic3r::GUI::I18N::translate_utf8(value)
#endif

#ifndef _utf8
#define _utf8(value) Slic3r::GUI::I18N::translate_utf8(value)
#endif
