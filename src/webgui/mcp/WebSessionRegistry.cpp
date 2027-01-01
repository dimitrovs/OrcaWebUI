#include "WebSessionRegistry.hpp"

#include <utility>

namespace orca::web {

WebSessionRegistry& WebSessionRegistry::instance()
{
    static WebSessionRegistry registry;
    return registry;
}

void WebSessionRegistry::register_session(const std::string& session_id, WebSessionCallbacks callbacks)
{
    if (session_id.empty())
        return;
    std::lock_guard lock(m_mutex);
    m_sessions[session_id] = std::move(callbacks);
}

void WebSessionRegistry::unregister_session(const std::string& session_id)
{
    std::lock_guard lock(m_mutex);
    m_sessions.erase(session_id);
}

std::vector<WebSessionSummary> WebSessionRegistry::list_sessions() const
{
    std::vector<std::function<WebSessionSummary()>> getters;
    {
        std::lock_guard lock(m_mutex);
        getters.reserve(m_sessions.size());
        for (const auto& [id, cb] : m_sessions) {
            if (cb.get_summary)
                getters.push_back(cb.get_summary);
        }
    }
    std::vector<WebSessionSummary> result;
    result.reserve(getters.size());
    for (const auto& get : getters) {
        try {
            result.push_back(get());
        } catch (...) {
        }
    }
    return result;
}

std::optional<WebSessionSnapshot> WebSessionRegistry::pull_session(const std::string& session_id) const
{
    std::function<WebSessionSnapshot()> pull;
    {
        std::lock_guard lock(m_mutex);
        const auto it = m_sessions.find(session_id);
        if (it == m_sessions.end() || !it->second.pull_snapshot)
            return std::nullopt;
        pull = it->second.pull_snapshot;
    }
    try {
        return pull();
    } catch (...) {
        return std::nullopt;
    }
}

bool WebSessionRegistry::push_profiles_to_session(const std::string& session_id,
                                                  const ProfileSelection& profiles,
                                                  std::string& error) const
{
    std::function<bool(const ProfileSelection&, std::string&)> push;
    {
        std::lock_guard lock(m_mutex);
        const auto it = m_sessions.find(session_id);
        if (it == m_sessions.end() || !it->second.push_profiles) {
            error = "Session not found: " + session_id;
            return false;
        }
        push = it->second.push_profiles;
    }
    try {
        return push(profiles, error);
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    } catch (...) {
        error = "Failed to push profiles to session.";
        return false;
    }
}

} // namespace orca::web
