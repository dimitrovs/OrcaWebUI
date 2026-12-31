#pragma once

#include "../model/PrinterConnection.hpp"
#include "../model/ProjectSettings.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

struct PrinterHostRequest
{
    PrinterHostType host{PrinterHostType::moonraker};
    std::string     endpoint;
    std::string     api_key;
    std::string     serial_number;
    std::map<std::string, std::string> extended_info;
};

struct PrinterHostResult
{
    bool        ok{false};
    std::string message;
};

using PrinterHostProgressCallback = std::function<void(std::size_t sent, std::size_t total)>;

struct FlashforgeSlotInfo
{
    int         slot_id{0};
    bool        has_filament{false};
    std::string material_name;
    std::string material_color;
};

struct FlashforgeFilamentInfo
{
    int         tool_id{-1};
    std::string label;
    std::string type;
    std::string color;
};

struct FlashforgePrepareResult
{
    bool        ok{false};
    std::string message;
    bool        supports_material_station{false};
    bool        flow_calibration_supported{false};
    bool        manual_filament_change{false};
    std::vector<FlashforgeSlotInfo>     slots;
    std::vector<FlashforgeFilamentInfo> filaments;
};

struct FlashforgeDiscoveredHost
{
    std::string name;
    std::string serial_number;
    std::string endpoint;
};

struct FlashforgeDiscoveryResult
{
    bool        ok{false};
    std::string message;
    std::vector<FlashforgeDiscoveredHost> printers;
};

struct FlashforgeStatusInfo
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

struct FlashforgeOperationResult
{
    bool                   ok{false};
    std::string            message;
    std::optional<FlashforgeStatusInfo> status;
};

struct FlashforgeUploadOptions
{
    bool             leveling_before_print{true};
    bool             time_lapse_video{false};
    bool             use_material_station{false};
    bool             flow_calibration{false};
    std::vector<int> slot_mapping;
};

// Runs OrcaSlicer's upstream PrintHost clients. The synchronous curl calls
// belong on a worker thread; DevicePanel marshals their results back to its Wt
// session with WServer::post.
PrinterHostResult test_printer_host(const PrinterHostRequest& request);

PrinterHostResult upload_printer_file(const PrinterHostRequest& request,
                                      const std::filesystem::path& source_path,
                                      const std::string& upload_name,
                                      PrinterHostProgressCallback progress = {},
                                      std::atomic_bool* canceled = nullptr);

FlashforgePrepareResult prepare_flashforge_host(const PrinterHostRequest& request,
                                                const ProfileSelection& profiles,
                                                const std::vector<std::uint32_t>& used_filaments = {});
FlashforgeDiscoveryResult discover_flashforge_hosts(int timeout_ms = 3000,
                                                    int idle_timeout_ms = 1000,
                                                    int max_retries = 2);
bool parse_flashforge_discovery_response(const std::vector<unsigned char>& response,
                                         const std::string& ip_address,
                                         FlashforgeDiscoveredHost& host);
FlashforgeOperationResult fetch_flashforge_status(const PrinterHostRequest& request);
FlashforgeOperationResult control_flashforge_job(const PrinterHostRequest& request,
                                                 const std::string& action);
FlashforgeOperationResult set_flashforge_temperatures(const PrinterHostRequest& request,
                                                      int nozzle_temperature, int bed_temperature);
FlashforgeOperationResult set_flashforge_fan(const PrinterHostRequest& request, int percent);
bool flashforge_slot_matches_filament(const FlashforgeSlotInfo& slot,
                                      const FlashforgeFilamentInfo& filament);
std::vector<int> auto_assign_flashforge_slots(const std::vector<FlashforgeFilamentInfo>& filaments,
                                              const std::vector<FlashforgeSlotInfo>& slots);
std::optional<std::string> validate_flashforge_upload(const FlashforgeUploadOptions& options,
                                                      const FlashforgePrepareResult& prepared);
std::map<std::string, std::string> make_flashforge_extended_info(
    const FlashforgeUploadOptions& options,
    const FlashforgePrepareResult& prepared);

class PrinterHostJob
{
public:
    using CompleteCallback = std::function<void(PrinterHostResult)>;

    PrinterHostJob();
    ~PrinterHostJob();

    PrinterHostJob(const PrinterHostJob&) = delete;
    PrinterHostJob& operator=(const PrinterHostJob&) = delete;

    static bool available();

    bool start_test(const PrinterHostRequest& request, CompleteCallback complete);
    bool start_upload(const PrinterHostRequest& request,
                      const std::filesystem::path& source_path,
                      const std::string& upload_name,
                      PrinterHostProgressCallback progress,
                      CompleteCallback complete);

    void cancel();
    void cancel_and_wait();
    bool running() const;

private:
    using Work = std::function<PrinterHostResult(std::atomic_bool&)>;

    bool start(Work work, CompleteCallback complete);

    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_canceled{false};
};

class FlashforgePrepareJob
{
public:
    using CompleteCallback = std::function<void(FlashforgePrepareResult)>;

    FlashforgePrepareJob();
    ~FlashforgePrepareJob();

    FlashforgePrepareJob(const FlashforgePrepareJob&) = delete;
    FlashforgePrepareJob& operator=(const FlashforgePrepareJob&) = delete;

    bool start(const PrinterHostRequest& request, ProfileSelection profiles,
               std::vector<std::uint32_t> used_filaments, CompleteCallback complete);

    void cancel();
    void cancel_and_wait();
    bool running() const;

private:
    std::thread        m_worker;
    std::mutex         m_worker_mutex;
    std::atomic<bool>  m_running{false};
    std::atomic<bool>  m_canceled{false};
};

class FlashforgeDiscoveryJob
{
public:
    using CompleteCallback = std::function<void(FlashforgeDiscoveryResult)>;

    FlashforgeDiscoveryJob();
    ~FlashforgeDiscoveryJob();

    FlashforgeDiscoveryJob(const FlashforgeDiscoveryJob&) = delete;
    FlashforgeDiscoveryJob& operator=(const FlashforgeDiscoveryJob&) = delete;

    bool start(CompleteCallback complete);
    void cancel();
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_canceled{false};
};

class FlashforgeControlJob
{
public:
    using CompleteCallback = std::function<void(FlashforgeOperationResult)>;

    FlashforgeControlJob();
    ~FlashforgeControlJob();

    FlashforgeControlJob(const FlashforgeControlJob&) = delete;
    FlashforgeControlJob& operator=(const FlashforgeControlJob&) = delete;

    bool start_status(const PrinterHostRequest& request, CompleteCallback complete);
    bool start_job_action(const PrinterHostRequest& request, std::string action,
                          CompleteCallback complete);
    bool start_temperatures(const PrinterHostRequest& request, int nozzle_temperature,
                            int bed_temperature, CompleteCallback complete);
    bool start_fan(const PrinterHostRequest& request, int percent, CompleteCallback complete);

    void cancel();
    void cancel_and_wait();
    bool running() const;

private:
    using Work = std::function<FlashforgeOperationResult()>;
    bool start(Work work, CompleteCallback complete);

    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_canceled{false};
};

} // namespace orca::web
