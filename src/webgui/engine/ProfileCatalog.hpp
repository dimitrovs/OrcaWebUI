#pragma once

#include "model/ProjectSettings.hpp"
#include "model/NativeSettings.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace orca::web {

struct ProcessProfiles
{
    std::string              name;
    std::vector<std::string> filaments;
};

struct PrinterProfiles
{
    std::string                  name;
    std::string                  model;
    std::uint32_t                extruder_count{1};
    std::vector<std::array<double, 2>> printable_area;
    std::vector<ProcessProfiles> processes;
};

struct ProfileCatalog
{
    std::string                  vendor;
    std::vector<PrinterProfiles> printers;
    std::string                  error;

    bool available() const { return !printers.empty(); }
};

std::vector<std::string> profile_vendors();
const ProfileCatalog& load_profile_catalog(const std::string& vendor = "Custom");

ProfileSelection default_profile_selection(const ProfileCatalog& catalog);
bool profile_selection_valid(const ProfileCatalog& catalog, const ProfileSelection& selection);
std::vector<NativeSettingDefinition> native_setting_definitions(const ProfileSelection& selection);
std::vector<NativeSettingDefinition> model_setting_definitions(const ProfileSelection& selection,
                                                               NativeSettingScope scope);
std::optional<std::string> validate_native_override(const ProfileSelection& selection,
                                                    const std::string& key, const std::string& value,
                                                    std::string& error);
std::optional<NativeOverrideMap> validate_native_overrides(const ProfileSelection& selection,
                                                           const NativeOverrideMap& overrides,
                                                           std::string& error);
std::optional<NativeOverrideMap> validate_model_overrides(const ProfileSelection& selection,
                                                          NativeSettingScope scope,
                                                          const NativeOverrideMap& overrides,
                                                          std::string& error);

} // namespace orca::web
