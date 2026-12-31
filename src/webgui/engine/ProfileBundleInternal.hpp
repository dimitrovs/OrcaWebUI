#pragma once

#include "ProfileCatalog.hpp"
#include "model/NativeSettings.hpp"
#include "model/PlateSettings.hpp"

#include <libslic3r/PrintConfig.hpp>

#include <optional>
#include <string>
#include <vector>

namespace orca::web::detail {

ProfileCatalog read_profile_catalog(const std::string& vendor);
std::vector<std::string> available_profile_vendors();

// Resolves a printer, process and filament against the same bundled Custom
// family used to produce the catalog. Returns nullptr on a stale selection.
Slic3r::DynamicPrintConfig profile_config(const ProfileSelection& selection, std::string& error);
std::vector<double> vfa_candidate_layer_heights_for_selection(const ProfileSelection& selection,
                                                              int extruder_id);
void apply_plate_settings(Slic3r::DynamicPrintConfig& config, const PlateSettings& settings);
std::vector<NativeSettingDefinition> read_native_setting_definitions(const ProfileSelection& selection);
std::vector<NativeSettingDefinition> read_model_setting_definitions(const ProfileSelection& selection,
                                                                    NativeSettingScope scope);
std::optional<std::string> parse_native_setting_value(const ProfileSelection& selection,
                                                      const std::string& key, const std::string& value,
                                                      std::string& error);
std::optional<NativeOverrideMap> parse_native_overrides(const ProfileSelection& selection,
                                                        const NativeOverrideMap& overrides,
                                                        std::string& error);
std::optional<NativeOverrideMap> parse_model_overrides(const ProfileSelection& selection,
                                                       NativeSettingScope scope,
                                                       const NativeOverrideMap& overrides,
                                                       std::string& error);

} // namespace orca::web::detail
