#pragma once

#include "PrinterConnection.hpp"
#include "ProjectSettings.hpp"

#include <filesystem>

namespace orca::web {

// Shared server-wide defaults persisted under ORCA_WEB_DATA_DIR (mode 0600).
// Once a printer and default profile are configured, every browser session and
// the MCP server start with those defaults while keeping models and projects
// isolated per session.
struct SharedServerConfig
{
    bool              setup_completed{false};
    bool              has_profile{false};
    ProfileSelection  default_profile;
    bool              has_printer_connection{false};
    PrinterConnection printer_connection;
};

std::filesystem::path shared_server_config_path();

SharedServerConfig load_shared_server_config(
    const std::filesystem::path& path = shared_server_config_path());

bool save_shared_server_config(
    const SharedServerConfig& config,
    const std::filesystem::path& path = shared_server_config_path());

void save_shared_setup_completed(
    bool completed,
    const std::filesystem::path& path = shared_server_config_path());

void save_shared_default_profile(
    const ProfileSelection& profile,
    bool mark_setup_complete = true,
    const std::filesystem::path& path = shared_server_config_path());

void save_shared_printer_connection(
    const PrinterConnection& connection,
    const std::filesystem::path& path = shared_server_config_path());

} // namespace orca::web
