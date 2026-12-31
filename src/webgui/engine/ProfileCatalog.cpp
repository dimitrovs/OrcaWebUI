#include "ProfileCatalog.hpp"

#include "ProfileBundleInternal.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>

namespace orca::web {

std::vector<std::string> profile_vendors()
{
    return detail::available_profile_vendors();
}

const ProfileCatalog& load_profile_catalog(const std::string& vendor)
{
    static std::mutex mutex;
    static std::map<std::string, std::unique_ptr<ProfileCatalog>> catalogs;
    std::lock_guard lock(mutex);
    auto& catalog = catalogs[vendor];
    if (!catalog)
        catalog = std::make_unique<ProfileCatalog>(detail::read_profile_catalog(vendor));
    return *catalog;
}

ProfileSelection default_profile_selection(const ProfileCatalog& catalog)
{
    if (!catalog.available())
        return {};
    const PrinterProfiles* printer = &catalog.printers.front();
    for (const PrinterProfiles& candidate : catalog.printers) {
        if (candidate.name.find("0.4 nozzle") != std::string::npos) {
            printer = &candidate;
            break;
        }
    }
    const ProcessProfiles* process = &printer->processes.front();
    for (const ProcessProfiles& candidate : printer->processes) {
        if (candidate.name.find("0.20mm Standard") != std::string::npos) {
            process = &candidate;
            break;
        }
    }
    return {
        printer->name,
        process->name,
        process->filaments.front(),
        catalog.vendor,
        {},
        {},
        {},
        {},
        {},
    };
}

bool profile_selection_valid(const ProfileCatalog& catalog, const ProfileSelection& selection)
{
    if (selection.vendor != catalog.vendor)
        return false;
    const auto printer = std::find_if(catalog.printers.begin(), catalog.printers.end(), [&](const PrinterProfiles& candidate) {
        return candidate.name == selection.printer;
    });
    if (printer == catalog.printers.end())
        return false;
    const auto process = std::find_if(printer->processes.begin(), printer->processes.end(), [&](const ProcessProfiles& candidate) {
        return candidate.name == selection.process;
    });
    if (process == printer->processes.end() ||
        std::find(process->filaments.begin(), process->filaments.end(), selection.filament) == process->filaments.end() ||
        selection.additional_filaments.size() > max_filament_slots - 1)
        return false;
    for (const std::string& filament : selection.additional_filaments) {
        if (filament.empty() ||
            std::find(process->filaments.begin(), process->filaments.end(), filament) == process->filaments.end())
            return false;
    }
    if (!selection.filament_overrides.empty() &&
        selection.filament_overrides.size() != 1 + selection.additional_filaments.size())
        return false;
    if (!selection.filament_map.empty()) {
        if (selection.filament_map.size() != 1 + selection.additional_filaments.size())
            return false;
        for (const std::uint32_t extruder : selection.filament_map) {
            if (extruder == 0 || extruder > printer->extruder_count)
                return false;
        }
    }
    return true;
}

std::vector<NativeSettingDefinition> native_setting_definitions(const ProfileSelection& selection)
{
    return detail::read_native_setting_definitions(selection);
}

std::vector<NativeSettingDefinition> model_setting_definitions(const ProfileSelection& selection,
                                                               NativeSettingScope scope)
{
    return detail::read_model_setting_definitions(selection, scope);
}

std::optional<std::string> validate_native_override(const ProfileSelection& selection,
                                                    const std::string& key, const std::string& value,
                                                    std::string& error)
{
    return detail::parse_native_setting_value(selection, key, value, error);
}

std::optional<NativeOverrideMap> validate_native_overrides(const ProfileSelection& selection,
                                                           const NativeOverrideMap& overrides,
                                                           std::string& error)
{
    return detail::parse_native_overrides(selection, overrides, error);
}

std::optional<NativeOverrideMap> validate_model_overrides(const ProfileSelection& selection,
                                                          NativeSettingScope scope,
                                                          const NativeOverrideMap& overrides,
                                                          std::string& error)
{
    return detail::parse_model_overrides(selection, scope, overrides, error);
}

} // namespace orca::web
