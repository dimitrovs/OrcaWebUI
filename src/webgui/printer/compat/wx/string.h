#pragma once

#include <boost/nowide/convert.hpp>

#include <algorithm>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>

class wxString
{
public:
    wxString() = default;
    wxString(const char* value) : m_value(value == nullptr ? "" : value) {}
    wxString(const std::string& value) : m_value(value) {}
    wxString(std::string&& value) : m_value(std::move(value)) {}
    wxString(const wchar_t* value)
        : m_value(value == nullptr ? std::string{} : boost::nowide::narrow(std::wstring(value))) {}
    wxString(const std::wstring& value) : m_value(boost::nowide::narrow(value)) {}

    static wxString FromUTF8(const char* value) { return wxString(value == nullptr ? "" : value); }
    static wxString FromUTF8(const std::string& value) { return wxString(value); }

    const std::string& utf8() const { return m_value; }
    const std::string& ToUTF8() const { return m_value; }
    std::string ToStdString() const { return m_value; }
    const char* data() const { return m_value.c_str(); }
    bool empty() const { return m_value.empty(); }
    bool IsEmpty() const { return m_value.empty(); }
    void Clear() { m_value.clear(); }

    wxString SubString(std::size_t first, std::size_t last) const
    {
        if (first >= m_value.size() || last < first)
            return {};
        last = std::min(last, m_value.size() - 1);
        return wxString(m_value.substr(first, last - first + 1));
    }

    operator const std::string&() const { return m_value; }

    wxString& operator+=(const wxString& other)
    {
        m_value += other.m_value;
        return *this;
    }

    wxString& operator+=(const char* other)
    {
        if (other != nullptr)
            m_value += other;
        return *this;
    }

    friend wxString operator+(const wchar_t* left, const wxString& right)
    {
        return wxString(left) + right;
    }

    friend wxString operator+(const wxString& left, const wchar_t* right)
    {
        wxString result(left);
        if (right != nullptr)
            result.m_value += boost::nowide::narrow(std::wstring(right));
        return result;
    }

    friend wxString operator+(const wxString& left, const wxString& right)
    {
        return wxString(left.m_value + right.m_value);
    }

    friend bool operator==(const wxString& left, const wxString& right)
    {
        return left.m_value == right.m_value;
    }

    friend bool operator!=(const wxString& left, const wxString& right)
    {
        return !(left == right);
    }

private:
    std::string m_value;
};

inline std::ostream& operator<<(std::ostream& stream, const wxString& value)
{
    return stream << value.utf8();
}
