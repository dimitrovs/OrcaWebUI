#pragma once

#include "wx/string.h"

#include <cstddef>
#include <utility>
#include <vector>

class wxArrayString
{
public:
    void Add(const wxString& value) { m_values.push_back(value); }
    void push_back(const wxString& value) { m_values.push_back(value); }
    void push_back(wxString&& value) { m_values.push_back(std::move(value)); }
    bool empty() const { return m_values.empty(); }
    std::size_t size() const { return m_values.size(); }
    void clear() { m_values.clear(); }
    const wxString& operator[](std::size_t index) const { return m_values[index]; }
    wxString& operator[](std::size_t index) { return m_values[index]; }

private:
    std::vector<wxString> m_values;
};
