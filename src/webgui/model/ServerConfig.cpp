#include "ServerConfig.hpp"

#include "CookieCodec.hpp"

#include <charconv>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace orca::web {
namespace {

std::mutex& server_config_mutex()
{
    static std::mutex mutex;
    return mutex;
}

bool parse_int(std::string_view text, int& out)
{
    const auto res = std::from_chars(text.data(), text.data() + text.size(), out);
    return res.ec == std::errc{} && res.ptr == text.data() + text.size();
}

bool parse_u32(std::string_view text, std::uint32_t& out)
{
    const auto res = std::from_chars(text.data(), text.data() + text.size(), out);
    return res.ec == std::errc{} && res.ptr == text.data() + text.size();
}

SharedServerConfig load_unlocked(const std::filesystem::path& path)
{
    SharedServerConfig cfg;
    std::ifstream input(path);
    if (!input)
        return cfg;

    int filament_count = 0;
    std::vector<std::string> extra_filaments;
    std::vector<std::uint32_t> filament_map;
    std::vector<PrintOverrides> filament_overrides;

    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line.front() == '#')
            continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = line.substr(0, eq);
        const std::string raw_val = line.substr(eq + 1);
        std::string val;
        if (!decode_cookie_component(raw_val, val))
            continue;

        if (key == "setup_completed") {
            cfg.setup_completed = (val == "1");
        } else if (key == "profile.vendor") {
            cfg.default_profile.vendor = val;
        } else if (key == "profile.printer") {
            cfg.default_profile.printer = val;
        } else if (key == "profile.process") {
            cfg.default_profile.process = val;
        } else if (key == "profile.filament") {
            cfg.default_profile.filament = val;
        } else if (key == "profile.filament_count") {
            int parsed = 0;
            if (parse_int(val, parsed) && parsed >= 1 && parsed <= static_cast<int>(max_filament_slots)) {
                filament_count = parsed;
                extra_filaments.resize(static_cast<std::size_t>(parsed - 1));
                filament_overrides.resize(static_cast<std::size_t>(parsed));
            }
        } else if (key.rfind("profile.filament.", 0) == 0) {
            int idx = 0;
            if (parse_int(std::string_view(key).substr(17), idx) && idx >= 1 && idx < filament_count)
                extra_filaments[static_cast<std::size_t>(idx - 1)] = val;
        } else if (key.rfind("profile.filament_color.", 0) == 0) {
            int idx = 0;
            if (parse_int(std::string_view(key).substr(23), idx) && idx >= 0 &&
                idx < static_cast<int>(filament_overrides.size()) && !val.empty())
                filament_overrides[static_cast<std::size_t>(idx)]["filament_colour"] = val;
        } else if (key == "profile.filament_map") {
            filament_map.clear();
            bool valid = !val.empty();
            for (std::size_t pos = 0; valid && pos <= val.size();) {
                const std::size_t comma = val.find(',', pos);
                const std::string_view tok(val.data() + pos,
                                           (comma == std::string::npos ? val.size() : comma) - pos);
                std::uint32_t ext = 0;
                if (tok.empty() || !parse_u32(tok, ext) || ext == 0 || ext > max_filament_slots) {
                    valid = false;
                    break;
                }
                filament_map.push_back(ext);
                if (comma == std::string::npos)
                    break;
                pos = comma + 1;
            }
            if (!valid)
                filament_map.clear();
        } else if (key == "printer.host") {
            PrinterHostType host = PrinterHostType::moonraker;
            if (parse_printer_host_cookie(val, host)) {
                cfg.printer_connection.host = host;
                cfg.has_printer_connection = true;
            }
        } else if (key == "printer.endpoint") {
            cfg.printer_connection.endpoint = val;
            if (!val.empty())
                cfg.has_printer_connection = true;
        } else if (key == "printer.api_key") {
            cfg.printer_connection.api_key = val;
        } else if (key == "printer.serial_number") {
            cfg.printer_connection.serial_number = val;
        } else if (key == "printer.status_auto_refresh") {
            cfg.printer_connection.status_auto_refresh = (val == "1");
        } else if (key == "printer.status_refresh_seconds") {
            int sec = 3;
            if (parse_int(val, sec) && sec >= 1 && sec <= 60)
                cfg.printer_connection.status_refresh_seconds = sec;
        } else if (key == "printer.webcam_auto_refresh") {
            cfg.printer_connection.webcam_auto_refresh = (val == "1");
        } else if (key == "printer.webcam_refresh_seconds") {
            int sec = 3;
            if (parse_int(val, sec) && sec >= 1 && sec <= 60)
                cfg.printer_connection.webcam_refresh_seconds = sec;
        } else if (key == "printer.flashforge_leveling") {
            cfg.printer_connection.flashforge_leveling_before_print = (val == "1");
        } else if (key == "printer.flashforge_timelapse") {
            cfg.printer_connection.flashforge_time_lapse_video = (val == "1");
        } else if (key == "printer.flashforge_ifs") {
            cfg.printer_connection.flashforge_use_material_station = (val == "1");
        } else if (key == "printer.flashforge_flow") {
            cfg.printer_connection.flashforge_flow_calibration = (val == "1");
        }
    }

    if (!cfg.default_profile.vendor.empty() && !cfg.default_profile.printer.empty() &&
        !cfg.default_profile.process.empty() && !cfg.default_profile.filament.empty()) {
        cfg.has_profile = true;
        for (const std::string& f : extra_filaments) {
            if (!f.empty())
                cfg.default_profile.additional_filaments.push_back(f);
        }
        if (filament_map.size() == 1 + cfg.default_profile.additional_filaments.size())
            cfg.default_profile.filament_map = std::move(filament_map);
        bool any_ov = false;
        for (const auto& ov : filament_overrides) {
            if (!ov.empty()) {
                any_ov = true;
                break;
            }
        }
        if (any_ov) {
            filament_overrides.resize(1 + cfg.default_profile.additional_filaments.size());
            cfg.default_profile.filament_overrides = std::move(filament_overrides);
        }
    }
    return cfg;
}

bool save_unlocked(const SharedServerConfig& cfg, const std::filesystem::path& path)
{
    std::error_code ec;
    if (path.has_parent_path())
        std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
        return false;

    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        auto write_kv = [&](const std::string& k, const std::string& v) {
            out << k << '=' << encode_cookie_component(v) << '\n';
        };
        write_kv("setup_completed", cfg.setup_completed ? "1" : "0");
        if (cfg.has_profile) {
            write_kv("profile.vendor", cfg.default_profile.vendor);
            write_kv("profile.printer", cfg.default_profile.printer);
            write_kv("profile.process", cfg.default_profile.process);
            write_kv("profile.filament", cfg.default_profile.filament);
            const std::vector<std::string> filaments = selected_filaments(cfg.default_profile);
            write_kv("profile.filament_count", std::to_string(filaments.size()));
            for (std::size_t i = 1; i < filaments.size(); ++i)
                write_kv("profile.filament." + std::to_string(i), filaments[i]);
            if (cfg.default_profile.filament_map.size() == filaments.size()) {
                std::string map_str;
                for (std::size_t i = 0; i < cfg.default_profile.filament_map.size(); ++i) {
                    if (i != 0)
                        map_str.push_back(',');
                    map_str += std::to_string(cfg.default_profile.filament_map[i]);
                }
                write_kv("profile.filament_map", map_str);
            }
            for (std::size_t i = 0; i < cfg.default_profile.filament_overrides.size() && i < filaments.size(); ++i) {
                const auto it = cfg.default_profile.filament_overrides[i].find("filament_colour");
                if (it != cfg.default_profile.filament_overrides[i].end() && !it->second.empty())
                    write_kv("profile.filament_color." + std::to_string(i), it->second);
            }
        }
        if (cfg.has_printer_connection) {
            write_kv("printer.host", printer_host_cookie_value(cfg.printer_connection.host));
            write_kv("printer.endpoint", cfg.printer_connection.endpoint);
            write_kv("printer.api_key", cfg.printer_connection.api_key);
            write_kv("printer.serial_number", cfg.printer_connection.serial_number);
            write_kv("printer.status_auto_refresh", cfg.printer_connection.status_auto_refresh ? "1" : "0");
            write_kv("printer.status_refresh_seconds", std::to_string(cfg.printer_connection.status_refresh_seconds));
            write_kv("printer.webcam_auto_refresh", cfg.printer_connection.webcam_auto_refresh ? "1" : "0");
            write_kv("printer.webcam_refresh_seconds", std::to_string(cfg.printer_connection.webcam_refresh_seconds));
            write_kv("printer.flashforge_leveling", cfg.printer_connection.flashforge_leveling_before_print ? "1" : "0");
            write_kv("printer.flashforge_timelapse", cfg.printer_connection.flashforge_time_lapse_video ? "1" : "0");
            write_kv("printer.flashforge_ifs", cfg.printer_connection.flashforge_use_material_station ? "1" : "0");
            write_kv("printer.flashforge_flow", cfg.printer_connection.flashforge_flow_calibration ? "1" : "0");
        }
        out.flush();
        if (!out)
            return false;
    }
#ifndef _WIN32
    ::chmod(tmp.c_str(), 0600);
#endif
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::error_code rm_ec;
        std::filesystem::remove(tmp, rm_ec);
        return false;
    }
    return true;
}

} // namespace

std::filesystem::path shared_server_config_path()
{
    if (const char* data_dir = std::getenv("ORCA_WEB_DATA_DIR"); data_dir && *data_dir)
        return std::filesystem::path(data_dir) / "server-config.conf";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".config" / "orcaslicer-web" / "server-config.conf";
    return std::filesystem::temp_directory_path() / "orcaslicer-web" / "server-config.conf";
}

SharedServerConfig load_shared_server_config(const std::filesystem::path& path)
{
    std::lock_guard lock(server_config_mutex());
    return load_unlocked(path);
}

bool save_shared_server_config(const SharedServerConfig& config, const std::filesystem::path& path)
{
    std::lock_guard lock(server_config_mutex());
    return save_unlocked(config, path);
}

void save_shared_setup_completed(bool completed, const std::filesystem::path& path)
{
    std::lock_guard lock(server_config_mutex());
    SharedServerConfig cfg = load_unlocked(path);
    cfg.setup_completed = completed;
    save_unlocked(cfg, path);
}

void save_shared_default_profile(const ProfileSelection& profile, bool mark_setup_complete,
                                 const std::filesystem::path& path)
{
    std::lock_guard lock(server_config_mutex());
    SharedServerConfig cfg = load_unlocked(path);
    cfg.default_profile = profile;
    cfg.has_profile = !profile.vendor.empty() && !profile.printer.empty() &&
                      !profile.process.empty() && !profile.filament.empty();
    if (mark_setup_complete && cfg.has_profile)
        cfg.setup_completed = true;
    save_unlocked(cfg, path);
}

void save_shared_printer_connection(const PrinterConnection& connection, const std::filesystem::path& path)
{
    std::lock_guard lock(server_config_mutex());
    SharedServerConfig cfg = load_unlocked(path);
    cfg.printer_connection = connection;
    cfg.has_printer_connection = true;
    save_unlocked(cfg, path);
}

} // namespace orca::web
