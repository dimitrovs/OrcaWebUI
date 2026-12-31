#pragma once

#include "wx/string.h"

#include <boost/format.hpp>

#include <string>
#include <type_traits>
#include <utility>

namespace Slic3r::GUI {
namespace detail {

inline std::string finish_format(boost::format& message)
{
    return message.str();
}

template<typename Value, typename... Values>
std::string finish_format(boost::format& message, Value&& value, Values&&... values)
{
    if constexpr (std::is_same_v<std::decay_t<Value>, wxString>)
        message % value.utf8();
    else
        message % std::forward<Value>(value);
    return finish_format(message, std::forward<Values>(values)...);
}

inline std::string render_format(const char* format, boost::format& message)
{
    static_cast<void>(format);
    return message.str();
}

template<typename Value, typename... Values>
std::string render_format(const char* format, boost::format& message, Value&& value, Values&&... values)
{
    static_cast<void>(format);
    return finish_format(message, std::forward<Value>(value), std::forward<Values>(values)...);
}

} // namespace detail

template<typename... Values>
std::string format(const char* fmt, Values&&... values)
{
    boost::format message(fmt == nullptr ? "" : fmt);
    return detail::render_format(fmt, message, std::forward<Values>(values)...);
}

template<typename... Values>
std::string format(const std::string& fmt, Values&&... values)
{
    return format(fmt.c_str(), std::forward<Values>(values)...);
}

template<typename... Values>
std::string format(const wxString& fmt, Values&&... values)
{
    return format(fmt.utf8().c_str(), std::forward<Values>(values)...);
}

template<typename... Values>
wxString format_wxstr(const char* fmt, Values&&... values)
{
    return wxString::FromUTF8(format(fmt, std::forward<Values>(values)...));
}

template<typename... Values>
wxString format_wxstr(const std::string& fmt, Values&&... values)
{
    return wxString::FromUTF8(format(fmt.c_str(), std::forward<Values>(values)...));
}

template<typename... Values>
wxString format_wxstr(const wxString& fmt, Values&&... values)
{
    return wxString::FromUTF8(format(fmt.utf8().c_str(), std::forward<Values>(values)...));
}

} // namespace Slic3r::GUI
