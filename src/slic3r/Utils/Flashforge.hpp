#ifndef slic3r_FlashForge_hpp_
#define slic3r_FlashForge_hpp_

#include <vector>
#include <string>
#include <wx/string.h>
#include "PrintHost.hpp"
#include "SerialMessage.hpp"
#include "SerialMessageType.hpp"

namespace Slic3r { enum GCodeFlavor : unsigned char; }

namespace Slic3r {
class DynamicPrintConfig;
class Http;

struct FlashforgeMaterialSlot
{
    int         slot_id {0}; // API is 1-based.
    bool        has_filament {false};
    std::string material_name;
    std::string material_color;
};

struct FlashforgeDiscoveredPrinter
{
    std::string name;
    std::string serial_number;
    std::string ip_address;
};

struct FlashforgeStatus
{
    std::string state;
    std::string printer_name;
    std::string filename;
    std::string firmware_version;
    std::string error_code;
    double      progress{0.0};
    double      nozzle_temperature{0.0};
    double      nozzle_target_temperature{0.0};
    double      bed_temperature{0.0};
    double      bed_target_temperature{0.0};
    double      elapsed_seconds{0.0};
    double      remaining_seconds{0.0};
    int         current_layer{0};
    int         total_layers{0};
    int         cooling_fan_speed{0};
    int         chamber_fan_speed{0};
    int         speed_adjust{100};
};

// Shared Flashforge material matching used by the desktop send dialog and the
// web upload planner. Filament names differ between printer firmware and
// OrcaSlicer profiles, so both views reduce them to the same material family.
std::string flashforge_normalize_material(const std::string& material_name);
bool        flashforge_slot_matches_filament(const FlashforgeMaterialSlot& slot, const std::string& filament_type);

class Flashforge : public PrintHost
{
public:
    explicit Flashforge(DynamicPrintConfig *config);
    ~Flashforge() override = default;

    const char *get_name() const override;

    bool                       test(wxString &curl_msg) const override;
    wxString                   get_test_ok_msg() const override;
    wxString                   get_test_failed_msg(wxString &msg) const override;
    bool                       upload(PrintHostUpload upload_data, ProgressFn prorgess_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool                       has_auto_discovery() const override { return true; }
    bool                       can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string                get_host() const override { return m_host; }
    bool                       fetch_material_slots(std::vector<FlashforgeMaterialSlot>& slots, bool* supports_material_station, wxString& msg) const;
    bool                       fetch_status(FlashforgeStatus& status, wxString& msg) const;
    bool                       set_job_control(const std::string& action, wxString& msg) const;
    bool                       set_temperatures(int nozzle_temperature, int bed_temperature, wxString& msg) const;
    bool                       set_fan(int percent, wxString& msg) const;
    // Parses a local API "detail" reply. Returns false when the body is not valid JSON.
    static bool                parse_material_slots(const std::string& body, std::vector<FlashforgeMaterialSlot>& slots, bool* supports_material_station);
    static bool                parse_status(const std::string& body, FlashforgeStatus& status);
    static bool                parse_discovery_response(const std::vector<unsigned char>& response, const std::string& ip_address,
                                                        FlashforgeDiscoveredPrinter& printer);
    static bool                discover_printers(std::vector<FlashforgeDiscoveredPrinter>& printers, wxString& msg, int timeout_ms = 10000, int idle_timeout_ms = 1500, int max_retries = 3);

private:
    std::string m_host;
    std::string m_serial_number;
    std::string m_check_code;
    std::string m_console_port;
    const int m_bufferSize;
    GCodeFlavor m_gcFlavor;
    Slic3r::Utils::SerialMessage controlCommand          = {"~M601 S1\r\n",Slic3r::Utils::Command};
    Slic3r::Utils::SerialMessage connectKlipperCommand   = {"~M640\r\n",Slic3r::Utils::Command};
    Slic3r::Utils::SerialMessage connectLegacyCommand    = {"~M650\r\n",Slic3r::Utils::Command};
    Slic3r::Utils::SerialMessage nozzlePosCommand        = {"~M114\r\n", Slic3r::Utils::Command};
    Slic3r::Utils::SerialMessage deviceInfoCommand       = {"~M115\r\n", Slic3r::Utils::Command};
    Slic3r::Utils::SerialMessage statusCommand           = {"~M119\r\n",Slic3r::Utils::Command};
    Slic3r::Utils::SerialMessage tempStatusCommand       = {"~M105\r\n", Slic3r::Utils::Command};
    Slic3r::Utils::SerialMessage printStatusCommand      = {"~M27\r\n", Slic3r::Utils::Command};
    Slic3r::Utils::SerialMessage saveFileCommand         = {"~M29\r\n",Slic3r::Utils::Command};
    bool upload_local_api(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn) const;
    bool test_local_api(wxString& msg) const;
    bool send_local_control(const std::string& command, const std::string& arguments,
                            wxString& msg) const;
    bool request_local_api_json(const std::string& path, const std::string& body, std::string& response_body, wxString& error_msg) const;
    std::string make_http_url(const std::string& path) const;
    std::string extract_host_name() const;
    bool connect(wxString& msg) const;
    bool start_print(wxString& msg, const std::string& filename) const;
};

} // namespace Slic3r

#endif
