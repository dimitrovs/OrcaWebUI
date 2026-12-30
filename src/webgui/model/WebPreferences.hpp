#pragma once

#include <mutex>
#include <string>

namespace orca::web {

enum class ColorTheme
{
    system,
    dark,
    light,
};

struct WebPreferencesState
{
    ColorTheme color_theme{ColorTheme::system};
    bool       reduce_motion{false};
    bool       show_viewport_help{true};
    std::string language{"en"};
};

class WebPreferenceSettings
{
public:
    WebPreferencesState snapshot() const
    {
        std::lock_guard lock(m_mutex);
        return m_preferences;
    }

    void set(WebPreferencesState preferences)
    {
        std::lock_guard lock(m_mutex);
        m_preferences = preferences;
    }

private:
    mutable std::mutex m_mutex;
    WebPreferencesState m_preferences;
};

} // namespace orca::web
