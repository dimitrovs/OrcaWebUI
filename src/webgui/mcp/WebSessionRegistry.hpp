#pragma once

#include "model/ProjectSettings.hpp"
#include "model/SessionStore.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace orca::web {

struct WebSessionSummary
{
    std::string   session_id;
    std::string   workspace;
    std::uint64_t active_plate_id{1};
    std::size_t   plate_count{1};
    std::size_t   model_count{0};
    std::string   vendor;
    std::string   printer;
    std::string   process;
    std::string   filament;
    bool          slicing{false};
};

struct WebSessionSnapshot
{
    WebSessionSummary       summary;
    ProfileSelection        profiles;
    std::vector<ModelPlate> plates;
    std::vector<ModelFile>  models;
};

struct WebSessionCallbacks
{
    std::function<WebSessionSummary()>                      get_summary;
    std::function<WebSessionSnapshot()>                     pull_snapshot;
    std::function<bool(const ProfileSelection&, std::string& error)> push_profiles;
};

// Thread-safe registry of live Wt ApplicationFrame browser sessions.
// Kept free of Wt headers so the MCP server library can be unit-tested without Wt.
class WebSessionRegistry
{
public:
    static WebSessionRegistry& instance();

    void register_session(const std::string& session_id, WebSessionCallbacks callbacks);
    void unregister_session(const std::string& session_id);

    std::vector<WebSessionSummary> list_sessions() const;
    std::optional<WebSessionSnapshot> pull_session(const std::string& session_id) const;
    bool push_profiles_to_session(const std::string& session_id, const ProfileSelection& profiles,
                                  std::string& error) const;

private:
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, WebSessionCallbacks> m_sessions;
};

} // namespace orca::web
