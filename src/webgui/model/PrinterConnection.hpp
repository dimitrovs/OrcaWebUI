#pragma once

#include <mutex>
#include <string>
#include <utility>

namespace orca::web {

enum class PrinterHostType
{
    moonraker,
    octoprint,
    prusalink,
    prusaconnect,
    duet,
    astrobox,
    esp3d,
    flashair,
    flashforge,
};

struct PrinterConnection
{
    PrinterHostType host{PrinterHostType::moonraker};
    std::string endpoint;
    std::string api_key;
    std::string serial_number;
    bool        ready{false};
    bool        status_auto_refresh{true};
    int         status_refresh_seconds{3};
    bool        webcam_auto_refresh{false};
    int         webcam_refresh_seconds{3};
    bool        flashforge_leveling_before_print{true};
    bool        flashforge_time_lapse_video{false};
    bool        flashforge_use_material_station{true};
    bool        flashforge_flow_calibration{false};
};

struct NormalizedEndpoint
{
    bool        valid{false};
    std::string endpoint;
    std::string error;
};

NormalizedEndpoint normalize_moonraker_endpoint(const std::string& input);
NormalizedEndpoint normalize_octoprint_endpoint(const std::string& input);
NormalizedEndpoint normalize_printer_endpoint(const std::string& input, PrinterHostType host);
std::string resolve_endpoint_url(const std::string& endpoint, const std::string& reference);
const char* printer_host_name(PrinterHostType host);
const char* printer_host_cookie_value(PrinterHostType host);
bool parse_printer_host_cookie(const std::string& value, PrinterHostType& host);
bool printer_host_starts_print(PrinterHostType host);

class PrinterConnectionSettings
{
public:
    PrinterConnection snapshot() const
    {
        std::lock_guard lock(m_mutex);
        return m_connection;
    }

    void set(PrinterConnection connection)
    {
        std::lock_guard lock(m_mutex);
        m_connection = std::move(connection);
    }

private:
    mutable std::mutex m_mutex;
    PrinterConnection  m_connection;
};

} // namespace orca::web
