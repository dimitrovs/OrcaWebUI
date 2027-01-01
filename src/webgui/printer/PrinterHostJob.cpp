#include "PrinterHostJob.hpp"

#include "../engine/ProfileBundleInternal.hpp"

#include "slic3r/Utils/PrintHost.hpp"
#include "slic3r/Utils/Flashforge.hpp"

#include <libslic3r/PrintConfig.hpp>

#include <boost/filesystem/path.hpp>
#include <wx/string.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace orca::web {
namespace {

std::string upstream_endpoint(const PrinterHostRequest& request)
{
    if (request.host == PrinterHostType::flashforge &&
        (request.serial_number.empty() || request.api_key.empty())) {
        std::string endpoint = request.endpoint;
        const auto scheme = endpoint.find("://");
        if (scheme != std::string::npos)
            endpoint.erase(0, scheme + 3);
        const auto path = endpoint.find('/');
        if (path != std::string::npos)
            endpoint.erase(path);
        if (endpoint.size() > 2 && endpoint.front() == '[') {
            const auto bracket = endpoint.find(']');
            if (bracket != std::string::npos)
                endpoint.erase(bracket + 1);
        } else {
            const auto port = endpoint.rfind(':');
            if (port != std::string::npos && endpoint.find(':') == port)
                endpoint.erase(port);
        }
        return endpoint;
    }
    // ESP3D's client always prepends http:// to print_host. The Wt connection
    // model stores canonical HTTP(S) URLs, so pass it only the authority here.
    if (request.host == PrinterHostType::esp3d) {
        if (request.endpoint.rfind("http://", 0) == 0)
            return request.endpoint.substr(7);
        if (request.endpoint.rfind("https://", 0) == 0)
            return request.endpoint.substr(8);
    }
    return request.endpoint;
}

std::unique_ptr<Slic3r::PrintHost> make_print_host(const PrinterHostRequest& request)
{
    Slic3r::DynamicPrintConfig config;
    Slic3r::PrintHostType host_type = Slic3r::htMoonraker;
    switch (request.host) {
    case PrinterHostType::moonraker: host_type = Slic3r::htMoonraker; break;
    case PrinterHostType::octoprint: host_type = Slic3r::htOctoPrint; break;
    case PrinterHostType::prusalink: host_type = Slic3r::htPrusaLink; break;
    case PrinterHostType::prusaconnect: host_type = Slic3r::htPrusaConnect; break;
    case PrinterHostType::duet: host_type = Slic3r::htDuet; break;
    case PrinterHostType::astrobox: host_type = Slic3r::htAstroBox; break;
    case PrinterHostType::esp3d: host_type = Slic3r::htESP3D; break;
    case PrinterHostType::flashair: host_type = Slic3r::htFlashAir; break;
    case PrinterHostType::flashforge: host_type = Slic3r::htFlashforge; break;
    }
    config.set_key_value("host_type", new Slic3r::ConfigOptionEnum<Slic3r::PrintHostType>(host_type));
    config.set_key_value("print_host", new Slic3r::ConfigOptionString(upstream_endpoint(request)));
    config.set_key_value("printhost_apikey", new Slic3r::ConfigOptionString(request.api_key));
    config.set_key_value("flashforge_serial_number", new Slic3r::ConfigOptionString(request.serial_number));
    config.set_key_value("printhost_cafile", new Slic3r::ConfigOptionString());
    config.set_key_value("printhost_authorization_type",
                         new Slic3r::ConfigOptionEnum<Slic3r::AuthorizationType>(Slic3r::atKeyPassword));
    config.set_key_value("printhost_user", new Slic3r::ConfigOptionString());
    config.set_key_value("printhost_password", new Slic3r::ConfigOptionString());
    config.set_key_value("printhost_ssl_ignore_revoke", new Slic3r::ConfigOptionBool(false));
    return std::unique_ptr<Slic3r::PrintHost>(Slic3r::PrintHost::get_print_host(&config));
}

std::string host_label(PrinterHostType host)
{
    return printer_host_name(host);
}

std::array<int, 3> flashforge_color_rgb(std::string color)
{
    const auto not_space = [](unsigned char c) { return !std::isspace(c); };
    const auto first = std::find_if(color.begin(), color.end(), not_space);
    const auto last  = std::find_if(color.rbegin(), color.rend(), not_space).base();
    color = first < last ? std::string(first, last) : std::string{};
    if (color.rfind("0x", 0) == 0 || color.rfind("0X", 0) == 0)
        color.erase(0, 2);
    else if (!color.empty() && color.front() == '#')
        color.erase(color.begin());
    if (color.size() == 8)
        color.resize(6);
    if (color.size() != 6)
        return {153, 153, 153};
    try {
        return {
            std::stoi(color.substr(0, 2), nullptr, 16),
            std::stoi(color.substr(2, 2), nullptr, 16),
            std::stoi(color.substr(4, 2), nullptr, 16),
        };
    } catch (...) {
        return {153, 153, 153};
    }
}

long long flashforge_color_distance_sq(const std::string& left, const std::string& right)
{
    const auto lhs = flashforge_color_rgb(left);
    const auto rhs = flashforge_color_rgb(right);
    const long long dr = lhs[0] - rhs[0];
    const long long dg = lhs[1] - rhs[1];
    const long long db = lhs[2] - rhs[2];
    return dr * dr + dg * dg + db * db;
}

const FlashforgeSlotInfo* find_flashforge_slot(const std::vector<FlashforgeSlotInfo>& slots, int slot_id)
{
    const auto found = std::find_if(slots.begin(), slots.end(), [slot_id](const FlashforgeSlotInfo& slot) {
        return slot.slot_id == slot_id;
    });
    return found == slots.end() ? nullptr : &*found;
}

bool flashforge_slot_matches(const FlashforgeSlotInfo& slot, const FlashforgeFilamentInfo& filament)
{
    Slic3r::FlashforgeMaterialSlot upstream;
    upstream.slot_id        = slot.slot_id;
    upstream.has_filament   = slot.has_filament;
    upstream.material_name  = slot.material_name;
    upstream.material_color = slot.material_color;
    return Slic3r::flashforge_slot_matches_filament(upstream, filament.type);
}

} // namespace

PrinterHostResult test_printer_host(const PrinterHostRequest& request)
{
    PrinterHostResult result;
    try {
        const auto host = make_print_host(request);
        if (!host) {
            result.message = "The " + host_label(request.host) + " print host is unavailable in this build.";
            return result;
        }
        wxString message;
        result.ok = host->test(message);
        if (result.ok) {
            result.message = host->get_test_ok_msg().utf8();
            if (result.message.empty())
                result.message = "Connection to " + host_label(request.host) + " is working correctly.";
        } else {
            wxString failed = host->get_test_failed_msg(message);
            result.message = failed.utf8();
            if (result.message.empty())
                result.message = message.utf8();
            if (result.message.empty())
                result.message = "Could not connect to " + host_label(request.host) + ".";
        }
    } catch (const std::exception& error) {
        result.ok = false;
        result.message = error.what();
    } catch (...) {
        result.ok = false;
        result.message = "The printer host request failed.";
    }
    return result;
}

PrinterHostResult upload_printer_file(const PrinterHostRequest& request,
                                      const std::filesystem::path& source_path,
                                      const std::string& upload_name,
                                      PrinterHostProgressCallback progress,
                                      std::atomic_bool* canceled)
{
    PrinterHostResult result;
    try {
        if (source_path.empty() || upload_name.empty()) {
            result.message = "No G-code file is available to upload.";
            return result;
        }
        std::error_code error;
        if (!std::filesystem::is_regular_file(source_path, error) || error) {
            result.message = "The G-code file is missing or unreadable.";
            return result;
        }

        const auto host = make_print_host(request);
        if (!host) {
            result.message = "The " + host_label(request.host) + " print host is unavailable in this build.";
            return result;
        }

        Slic3r::PrintHostUpload upload;
        upload.source_path = boost::filesystem::path(source_path.string());
        upload.upload_path = boost::filesystem::path(upload_name);
        upload.storage = request.host == PrinterHostType::moonraker ? "gcodes" : std::string();
        const bool starts_print = host->get_post_upload_actions().has(Slic3r::PrintHostPostUploadAction::StartPrint);
        upload.post_action = starts_print ? Slic3r::PrintHostPostUploadAction::StartPrint
                                          : Slic3r::PrintHostPostUploadAction::None;
        upload.extended_info = request.extended_info;
        if (request.host == PrinterHostType::flashair)
            upload.upload_path = boost::filesystem::path("/") / upload_name;

        std::string host_error;
        std::string host_info;
        Slic3r::PrintHost::ProgressFn progress_fn =
            [&progress, canceled](Slic3r::Http::Progress update, bool& stop) {
                if (canceled && canceled->load(std::memory_order_acquire)) {
                    stop = true;
                    return;
                }
                if (progress)
                    progress(update.ulnow, update.ultotal);
            };
        Slic3r::PrintHost::ErrorFn error_fn = [&host_error](wxString error) {
            host_error = error.utf8();
        };
        Slic3r::PrintHost::InfoFn info_fn = [&host_info](wxString, wxString info) {
            if (host_info.empty())
                host_info = info.utf8();
        };

        if (!host->upload(std::move(upload), std::move(progress_fn), std::move(error_fn), std::move(info_fn))) {
            result.ok = false;
            result.message = host_error.empty()
                                 ? (canceled && canceled->load(std::memory_order_acquire)
                                        ? "The G-code upload was canceled."
                                        : "The G-code upload failed.")
                                 : host_error;
            return result;
        }
        result.ok = true;
        result.message = !host_info.empty()
                             ? host_info
                             : (starts_print ? "The G-code was uploaded and the print was started."
                                             : "The G-code was uploaded.");
    } catch (const std::exception& error) {
        result.ok = false;
        result.message = error.what();
    } catch (...) {
        result.ok = false;
        result.message = "The G-code upload failed.";
    }
    return result;
}

FlashforgePrepareResult prepare_flashforge_host(const PrinterHostRequest& request,
                                                const ProfileSelection& profiles,
                                                const std::vector<std::uint32_t>& used_filaments)
{
    FlashforgePrepareResult result;
    try {
        if (request.host != PrinterHostType::flashforge) {
            result.message = "The selected host is not a Flashforge printer.";
            return result;
        }

        std::string profile_error;
        Slic3r::DynamicPrintConfig config = detail::profile_config(profiles, profile_error);
        if (!profile_error.empty() || config.empty()) {
            result.message = profile_error.empty() ? "The selected project profiles could not be resolved."
                                                   : profile_error;
            return result;
        }

        const std::string printer_model = config.opt_string("printer_model");
        result.flow_calibration_supported =
            printer_model == "Flashforge Creator 5" || printer_model == "Flashforge Creator 5 Pro";
        result.manual_filament_change = config.opt_bool("manual_filament_change");

        const std::vector<std::string> selected = selected_filaments(profiles);
        const auto* colors = config.option<Slic3r::ConfigOptionStrings>("filament_colour");
        for (std::size_t index = 0; index < selected.size(); ++index) {
            FlashforgeFilamentInfo filament;
            filament.tool_id = static_cast<int>(index);
            filament.label   = selected[index];
            std::string display_type;
            try {
                filament.type = config.get_filament_type(display_type, static_cast<int>(index));
            } catch (...) {
            }
            if (filament.type.empty())
                filament.type = display_type.empty() ? std::string("Unknown") : display_type;
            filament.color = colors != nullptr && index < colors->values.size() ? colors->values[index] : "#FFFFFF";
            if (filament.color.empty())
                filament.color = "#FFFFFF";
            result.filaments.emplace_back(std::move(filament));
        }
        if (!used_filaments.empty()) {
            const std::unordered_set<std::uint32_t> used(used_filaments.begin(), used_filaments.end());
            std::vector<FlashforgeFilamentInfo> filtered;
            filtered.reserve(result.filaments.size());
            for (FlashforgeFilamentInfo& filament : result.filaments) {
                if (used.find(static_cast<std::uint32_t>(filament.tool_id)) != used.end())
                    filtered.push_back(std::move(filament));
            }
            if (!filtered.empty())
                result.filaments = std::move(filtered);
        }

        if (request.serial_number.empty() || request.api_key.empty()) {
            result.ok = true;
            result.message = "Flashforge serial uploads do not expose a material station. Configure a serial number and access code to use the local HTTP API.";
            return result;
        }

        const auto host = make_print_host(request);
        const auto* flashforge = dynamic_cast<const Slic3r::Flashforge*>(host.get());
        if (flashforge == nullptr) {
            result.message = "The Flashforge local API client is unavailable in this build.";
            return result;
        }

        std::vector<Slic3r::FlashforgeMaterialSlot> upstream_slots;
        bool supports_material_station = false;
        wxString error;
        if (!flashforge->fetch_material_slots(upstream_slots, &supports_material_station, error)) {
            result.message = error.empty() ? "Unable to read IFS slots from the Flashforge printer." : error.utf8();
            return result;
        }
        result.supports_material_station = supports_material_station;
        result.slots.reserve(upstream_slots.size());
        for (const Slic3r::FlashforgeMaterialSlot& slot : upstream_slots) {
            result.slots.push_back({slot.slot_id, slot.has_filament, slot.material_name, slot.material_color});
        }
        result.ok = true;
        result.message = supports_material_station
                             ? (result.slots.size() == 1
                                    ? "Detected 1 IFS slot on the printer."
                                    : "Detected " + std::to_string(result.slots.size()) + " IFS slots on the printer.")
                             : "This printer does not report a material station.";
    } catch (const std::exception& error) {
        result.ok = false;
        result.message = error.what();
    } catch (...) {
        result.ok = false;
        result.message = "Unable to read the Flashforge material configuration.";
    }
    return result;
}

FlashforgeDiscoveryResult discover_flashforge_hosts(int timeout_ms, int idle_timeout_ms,
                                                    int max_retries)
{
    FlashforgeDiscoveryResult result;
    try {
        std::vector<Slic3r::FlashforgeDiscoveredPrinter> discovered;
        wxString message;
        result.ok = Slic3r::Flashforge::discover_printers(
            discovered, message, timeout_ms, idle_timeout_ms, max_retries);
        if (!result.ok) {
            result.message = message.utf8();
            if (result.message.empty())
                result.message = "No Flashforge printers were discovered on the server's local network.";
            return result;
        }
        result.printers.reserve(discovered.size());
        for (auto& printer : discovered) {
            FlashforgeDiscoveredHost host;
            host.name = std::move(printer.name);
            host.serial_number = std::move(printer.serial_number);
            host.endpoint = "http://" + printer.ip_address;
            result.printers.push_back(std::move(host));
        }
        if (result.printers.empty()) {
            result.ok = false;
            result.message = "No Flashforge printers were discovered on the server's local network.";
            return result;
        }
        result.message = result.printers.size() == 1
                             ? "One Flashforge printer was discovered."
                             : std::to_string(result.printers.size()) + " Flashforge printers were discovered.";
    } catch (const std::exception& error) {
        result.ok = false;
        result.message = error.what();
    } catch (...) {
        result.ok = false;
        result.message = "Flashforge discovery failed.";
    }
    return result;
}

bool parse_flashforge_discovery_response(const std::vector<unsigned char>& response,
                                         const std::string& ip_address,
                                         FlashforgeDiscoveredHost& host)
{
    Slic3r::FlashforgeDiscoveredPrinter parsed;
    if (!Slic3r::Flashforge::parse_discovery_response(response, ip_address, parsed))
        return false;
    host.name = std::move(parsed.name);
    host.serial_number = std::move(parsed.serial_number);
    host.endpoint = "http://" + parsed.ip_address;
    return true;
}

namespace {

std::unique_ptr<Slic3r::Flashforge> make_flashforge_host(const PrinterHostRequest& request,
                                                        FlashforgeOperationResult& result)
{
    auto host = make_print_host(request);
    auto* flashforge = dynamic_cast<Slic3r::Flashforge*>(host.get());
    if (flashforge == nullptr) {
        result.message = "The Flashforge local API client is unavailable in this build.";
        return nullptr;
    }
    host.release();
    return std::unique_ptr<Slic3r::Flashforge>(flashforge);
}

} // namespace

FlashforgeOperationResult fetch_flashforge_status(const PrinterHostRequest& request)
{
    FlashforgeOperationResult result;
    const auto host = make_flashforge_host(request, result);
    if (!host)
        return result;
    Slic3r::FlashforgeStatus status;
    wxString error;
    if (!host->fetch_status(status, error)) {
        result.message = error.empty() ? "Unable to read Flashforge printer status." : error.utf8();
        return result;
    }
    FlashforgeStatusInfo info;
    info.state = std::move(status.state);
    info.printer_name = std::move(status.printer_name);
    info.filename = std::move(status.filename);
    info.firmware_version = std::move(status.firmware_version);
    info.error_code = std::move(status.error_code);
    info.progress = status.progress;
    info.nozzle_temperature = status.nozzle_temperature;
    info.nozzle_target_temperature = status.nozzle_target_temperature;
    info.bed_temperature = status.bed_temperature;
    info.bed_target_temperature = status.bed_target_temperature;
    info.elapsed_seconds = status.elapsed_seconds;
    info.remaining_seconds = status.remaining_seconds;
    info.current_layer = status.current_layer;
    info.total_layers = status.total_layers;
    info.cooling_fan_speed = status.cooling_fan_speed;
    info.chamber_fan_speed = status.chamber_fan_speed;
    info.speed_adjust = status.speed_adjust;
    result.ok = true;
    result.status = std::move(info);
    result.message = "Flashforge printer status updated.";
    return result;
}

FlashforgeOperationResult control_flashforge_job(const PrinterHostRequest& request,
                                                 const std::string& action)
{
    FlashforgeOperationResult result;
    const auto host = make_flashforge_host(request, result);
    if (!host)
        return result;
    wxString error;
    result.ok = host->set_job_control(action, error);
    result.message = result.ok ? "The Flashforge printer accepted the " + action + " command."
                               : (error.empty() ? "The Flashforge printer rejected the job command." : error.utf8());
    return result;
}

FlashforgeOperationResult set_flashforge_temperatures(const PrinterHostRequest& request,
                                                      int nozzle_temperature, int bed_temperature)
{
    FlashforgeOperationResult result;
    const auto host = make_flashforge_host(request, result);
    if (!host)
        return result;
    wxString error;
    result.ok = host->set_temperatures(nozzle_temperature, bed_temperature, error);
    result.message = result.ok ? "The Flashforge printer accepted the target temperatures."
                               : (error.empty() ? "The Flashforge printer rejected the target temperatures." : error.utf8());
    return result;
}

FlashforgeOperationResult set_flashforge_fan(const PrinterHostRequest& request, int percent)
{
    FlashforgeOperationResult result;
    const auto host = make_flashforge_host(request, result);
    if (!host)
        return result;
    wxString error;
    result.ok = host->set_fan(percent, error);
    result.message = result.ok ? "The Flashforge printer accepted the fan speed."
                               : (error.empty() ? "The Flashforge printer rejected the fan speed." : error.utf8());
    return result;
}

bool flashforge_slot_matches_filament(const FlashforgeSlotInfo& slot, const FlashforgeFilamentInfo& filament)
{
    return flashforge_slot_matches(slot, filament);
}

std::vector<int> auto_assign_flashforge_slots(const std::vector<FlashforgeFilamentInfo>& filaments,
                                              const std::vector<FlashforgeSlotInfo>& slots)
{
    std::vector<int> assignments(filaments.size(), 0);
    for (std::size_t index = 0; index < filaments.size(); ++index) {
        const FlashforgeSlotInfo* best = nullptr;
        long long best_distance = 0;
        for (const FlashforgeSlotInfo& slot : slots) {
            if (!slot.has_filament || !flashforge_slot_matches(slot, filaments[index]))
                continue;
            const long long distance = flashforge_color_distance_sq(filaments[index].color, slot.material_color);
            if (best == nullptr || distance < best_distance) {
                best          = &slot;
                best_distance = distance;
            }
        }
        if (best != nullptr)
            assignments[index] = best->slot_id;
    }
    return assignments;
}

std::optional<std::string> validate_flashforge_upload(const FlashforgeUploadOptions& options,
                                                      const FlashforgePrepareResult& prepared)
{
    if (options.flow_calibration && !prepared.flow_calibration_supported)
        return "Flow calibration is available only for the Flashforge Creator 5 and Creator 5 Pro.";
    if (options.use_material_station && !prepared.supports_material_station)
        return "This printer does not report a material station.";
    if (!options.use_material_station) {
        if (prepared.filaments.size() > 1 && !prepared.manual_filament_change)
            return "This plate uses multiple materials. Enable IFS and assign each tool to a printer slot.";
        return std::nullopt;
    }
    if (options.slot_mapping.size() != prepared.filaments.size())
        return "Each project material must be assigned to an IFS slot before printing.";
    for (std::size_t index = 0; index < prepared.filaments.size(); ++index) {
        const int slot_id = options.slot_mapping[index];
        const FlashforgeSlotInfo* slot = find_flashforge_slot(prepared.slots, slot_id);
        if (slot == nullptr)
            return "Each project material must be assigned to an IFS slot before printing.";
        if (!slot->has_filament)
            return "Each project material must be assigned to a loaded IFS slot before printing.";
        if (!flashforge_slot_matches(*slot, prepared.filaments[index]))
            return "Each project material must match the material loaded in the selected IFS slot.";
    }
    return std::nullopt;
}

std::map<std::string, std::string> make_flashforge_extended_info(
    const FlashforgeUploadOptions& options,
    const FlashforgePrepareResult& prepared)
{
    nlohmann::json mappings = nlohmann::json::array();
    int mapped_count = 0;
    if (options.use_material_station) {
        for (std::size_t index = 0; index < prepared.filaments.size() && index < options.slot_mapping.size(); ++index) {
            const FlashforgeSlotInfo* slot = find_flashforge_slot(prepared.slots, options.slot_mapping[index]);
            if (slot == nullptr)
                continue;
            mappings.push_back({
                {"toolId", prepared.filaments[index].tool_id},
                {"slotId", slot->slot_id},
                {"materialName", slot->material_name},
                {"toolMaterialColor", prepared.filaments[index].color},
                {"slotMaterialColor", slot->material_color},
            });
            ++mapped_count;
        }
    }
    return {
        {"levelingBeforePrint", options.leveling_before_print ? "1" : "0"},
        {"timeLapseVideo", options.time_lapse_video ? "1" : "0"},
        {"useMatlStation", options.use_material_station ? "1" : "0"},
        {"flowCalibration", options.flow_calibration ? "1" : "0"},
        {"gcodeToolCnt", std::to_string(mapped_count)},
        {"materialMappings", mappings.dump()},
    };
}

PrinterHostJob::PrinterHostJob() = default;

PrinterHostJob::~PrinterHostJob()
{
    cancel_and_wait();
}

bool PrinterHostJob::available()
{
    return true;
}

bool PrinterHostJob::start_test(const PrinterHostRequest& request, CompleteCallback complete)
{
    return start([request](std::atomic_bool&) {
        return test_printer_host(request);
    }, std::move(complete));
}

bool PrinterHostJob::start_upload(const PrinterHostRequest& request,
                                  const std::filesystem::path& source_path,
                                  const std::string& upload_name,
                                  PrinterHostProgressCallback progress,
                                  CompleteCallback complete)
{
    return start([request, source_path, upload_name, progress = std::move(progress)](
                     std::atomic_bool& canceled) {
        return upload_printer_file(request, source_path, upload_name, progress, &canceled);
    }, std::move(complete));
}

bool PrinterHostJob::start(Work work, CompleteCallback complete)
{
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, work = std::move(work), complete = std::move(complete)]() mutable {
        PrinterHostResult result;
        try {
            result = work(m_canceled);
        } catch (const std::exception& error) {
            result.message = error.what();
        } catch (...) {
            result.message = "The printer host request failed.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void PrinterHostJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void PrinterHostJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool PrinterHostJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

FlashforgePrepareJob::FlashforgePrepareJob() = default;

FlashforgePrepareJob::~FlashforgePrepareJob()
{
    cancel_and_wait();
}

bool FlashforgePrepareJob::start(const PrinterHostRequest& request, ProfileSelection profiles,
                                 std::vector<std::uint32_t> used_filaments, CompleteCallback complete)
{
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, request, profiles = std::move(profiles),
                            used_filaments = std::move(used_filaments),
                            complete = std::move(complete)]() mutable {
        FlashforgePrepareResult result;
        if (m_canceled.load(std::memory_order_acquire)) {
            result.message = "The Flashforge material request was canceled.";
        } else {
            result = prepare_flashforge_host(request, profiles, used_filaments);
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void FlashforgePrepareJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void FlashforgePrepareJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool FlashforgePrepareJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

FlashforgeDiscoveryJob::FlashforgeDiscoveryJob() = default;

FlashforgeDiscoveryJob::~FlashforgeDiscoveryJob()
{
    cancel_and_wait();
}

bool FlashforgeDiscoveryJob::start(CompleteCallback complete)
{
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, complete = std::move(complete)]() mutable {
        FlashforgeDiscoveryResult result;
        if (m_canceled.load(std::memory_order_acquire)) {
            result.message = "Flashforge printer discovery was canceled.";
        } else {
            result = discover_flashforge_hosts();
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void FlashforgeDiscoveryJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void FlashforgeDiscoveryJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool FlashforgeDiscoveryJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

FlashforgeControlJob::FlashforgeControlJob() = default;

FlashforgeControlJob::~FlashforgeControlJob()
{
    cancel_and_wait();
}

bool FlashforgeControlJob::start_status(const PrinterHostRequest& request, CompleteCallback complete)
{
    return start([request]() { return fetch_flashforge_status(request); }, std::move(complete));
}

bool FlashforgeControlJob::start_job_action(const PrinterHostRequest& request,
                                            std::string action, CompleteCallback complete)
{
    return start([request, action = std::move(action)]() {
        return control_flashforge_job(request, action);
    }, std::move(complete));
}

bool FlashforgeControlJob::start_temperatures(const PrinterHostRequest& request,
                                              int nozzle_temperature, int bed_temperature,
                                              CompleteCallback complete)
{
    return start([request, nozzle_temperature, bed_temperature]() {
        return set_flashforge_temperatures(request, nozzle_temperature, bed_temperature);
    }, std::move(complete));
}

bool FlashforgeControlJob::start_fan(const PrinterHostRequest& request, int percent,
                                     CompleteCallback complete)
{
    return start([request, percent]() { return set_flashforge_fan(request, percent); },
                 std::move(complete));
}

bool FlashforgeControlJob::start(Work work, CompleteCallback complete)
{
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, work = std::move(work), complete = std::move(complete)]() mutable {
        FlashforgeOperationResult result;
        if (m_canceled.load(std::memory_order_acquire)) {
            result.message = "The Flashforge printer request was canceled.";
        } else {
            try {
                result = work();
            } catch (const std::exception& error) {
                result.message = error.what();
            } catch (...) {
                result.message = "The Flashforge printer request failed.";
            }
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void FlashforgeControlJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void FlashforgeControlJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool FlashforgeControlJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
