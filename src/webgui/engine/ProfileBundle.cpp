#include "ProfileBundleInternal.hpp"

#include "NativeEnvironment.hpp"
#include "model/PrintOverrides.hpp"

#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/calib.hpp>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iterator>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace orca::web::detail {
namespace {

constexpr std::size_t max_native_overrides = 512;
constexpr std::size_t max_native_key_bytes = 128;
constexpr std::size_t max_native_value_bytes = 16 * 1024;

std::filesystem::path profiles_directory()
{
    ensure_native_environment();
    return configured_profile_directory();
}

bool valid_vendor_name(const std::string& vendor)
{
    return !vendor.empty() && vendor.find('/') == std::string::npos && vendor.find('\\') == std::string::npos &&
           vendor.find("..") == std::string::npos;
}

bool manual_override_key(const std::string& key)
{
    return std::find(std::begin(supported_print_override_keys), std::end(supported_print_override_keys), key) !=
           std::end(supported_print_override_keys);
}

bool valid_native_key(std::string_view key)
{
    return !key.empty() && key.size() <= max_native_key_bytes &&
           std::all_of(key.begin(), key.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
           });
}

bool excluded_native_setting(const Slic3r::ConfigOptionDef& def)
{
    const std::string& key = def.opt_key;
    // These are derived state, modifier-only values, or filament-slot selections.
    // The web profile model currently has one filament slot and manages plate
    // sequence and bed-type state explicitly.
    return key == "printer_technology" || key == "curr_bed_type" || key == "first_layer_sequence_choice" ||
           key == "other_layers_sequence_choice" || key == "other_layers_print_sequence_nums" ||
           key == "thumbnails" ||
           key == "extruder" || key == "support_filament" || key == "support_interface_filament" ||
           key == "wipe_tower_filament" || key.compare(0, 6, "range_") == 0 ||
           (key.size() >= 12 && key.compare(key.size() - 12, 12, "_filament_id") == 0);
}

const std::set<std::string, std::less<>>& model_setting_keys(NativeSettingScope scope)
{
    static const std::set<std::string, std::less<>> object_keys = []() {
        std::set<std::string, std::less<>> keys;
        for (const std::string& key : Slic3r::PrintObjectConfig::defaults().keys())
            keys.insert(key);
        for (const std::string& key : Slic3r::PrintRegionConfig::defaults().keys())
            keys.insert(key);
        return keys;
    }();
    static const std::set<std::string, std::less<>> part_keys = []() {
        std::set<std::string, std::less<>> keys;
        for (const std::string& key : Slic3r::PrintRegionConfig::defaults().keys())
            keys.insert(key);
        return keys;
    }();
    return scope == NativeSettingScope::part ? part_keys : object_keys;
}

bool excluded_model_slot_setting(const Slic3r::ConfigOptionDef& def, const Slic3r::DynamicPrintConfig& config)
{
    const std::string& key = def.opt_key;
    if (key.compare(0, 6, "range_") == 0)
        return true;
    const auto* filament_ids = config.option<Slic3r::ConfigOptionStrings>("filament_settings_id");
    if (filament_ids != nullptr && filament_ids->values.size() > 1)
        return false;
    return key == "extruder" || key == "support_filament" || key == "support_interface_filament" ||
           key == "wipe_tower_filament" ||
           (key.size() >= 12 && key.compare(key.size() - 12, 12, "_filament_id") == 0);
}

bool filament_selector_setting(const std::string& key)
{
    return key == "support_filament" || key == "support_interface_filament" || key == "wipe_tower_filament" ||
           (key.size() >= 12 && key.compare(key.size() - 12, 12, "_filament_id") == 0);
}

bool common_scalar_setting(const Slic3r::ConfigOptionDef& def, const Slic3r::DynamicPrintConfig& config)
{
    if (!valid_native_key(def.opt_key) || !config.has(def.opt_key) ||
        (def.label.empty() && def.full_label.empty()) || def.cli == Slic3r::ConfigOptionDef::nocli ||
        def.printer_technology == Slic3r::ptSLA || def.readonly || def.multiline || def.is_plugin_backed() ||
        def.gui_type == Slic3r::ConfigOptionDef::GUIType::curve ||
        def.gui_type == Slic3r::ConfigOptionDef::GUIType::plugin_picker ||
        def.gui_type == Slic3r::ConfigOptionDef::GUIType::plugin_config ||
        def.gui_type == Slic3r::ConfigOptionDef::GUIType::legend ||
        def.gui_type == Slic3r::ConfigOptionDef::GUIType::select_open ||
        def.gui_type == Slic3r::ConfigOptionDef::GUIType::printer_agent_select ||
        def.mode == Slic3r::comDevelop)
        return false;
    switch (def.type) {
    case Slic3r::coBool:
    case Slic3r::coInt:
    case Slic3r::coFloat:
    case Slic3r::coPercent:
    case Slic3r::coFloatOrPercent:
    case Slic3r::coString: return true;
    case Slic3r::coEnum: return !def.enum_values.empty();
    default: return false;
    }
}

bool native_scalar_setting(const Slic3r::ConfigOptionDef& def, const Slic3r::DynamicPrintConfig& config,
                           NativeSettingScope scope)
{
    if (!common_scalar_setting(def, config))
        return false;
    if (scope == NativeSettingScope::profile)
        return !manual_override_key(def.opt_key) && !excluded_native_setting(def);
    if (scope != NativeSettingScope::object && scope != NativeSettingScope::part)
        return false;
    const std::set<std::string, std::less<>>& keys = model_setting_keys(scope);
    return !excluded_model_slot_setting(def, config) && keys.find(def.opt_key) != keys.end();
}

bool apply_native_overrides(Slic3r::DynamicPrintConfig& config, const NativeOverrideMap& overrides,
                            NativeSettingScope scope, std::string& error)
{
    if (overrides.size() > max_native_overrides) {
        error = "The project has too many additional native overrides.";
        return false;
    }
    for (const auto& [key, value] : overrides) {
        if (!valid_native_key(key) || value.size() > max_native_value_bytes ||
            value.find('\0') != std::string::npos) {
            error = "An additional native override is empty, invalid or oversized.";
            return false;
        }
        const Slic3r::ConfigOptionDef* def = Slic3r::print_config_def.get(key);
        if (def == nullptr) {
            error = "Unknown native setting: " + key;
            return false;
        }
        if (!native_scalar_setting(*def, config, scope)) {
            error = "This setting is not editable through the additional native setting editor: " + key;
            return false;
        }
        try {
            config.set_deserialize_strict(key, value);
        } catch (const std::exception& exception) {
            error = "Invalid value for native setting " + key + ": " + exception.what();
            return false;
        }
        const Slic3r::ConfigOption* option = config.option(key);
        if (option == nullptr) {
            error = "The value did not produce a native setting: " + key;
            return false;
        }
        if (scope != NativeSettingScope::profile && key == "layer_height" && option->getFloat() > 10.0) {
            error = "The value for native setting layer_height is outside its supported range.";
            return false;
        }
        if ((def->type == Slic3r::coInt && !def->is_value_valid(option->getInt())) ||
            ((def->type == Slic3r::coFloat || def->type == Slic3r::coPercent ||
              def->type == Slic3r::coFloatOrPercent) && !def->is_value_valid(option->getFloat()))) {
            error = "The value for native setting " + key + " is outside its supported range.";
            return false;
        }
        if (scope != NativeSettingScope::profile && filament_selector_setting(key)) {
            const auto* filament_ids = config.option<Slic3r::ConfigOptionStrings>("filament_settings_id");
            const int filament_count = filament_ids == nullptr ? 0 : static_cast<int>(filament_ids->values.size());
            if (option->getInt() < 0 || option->getInt() > filament_count) {
                error = "The value for " + key + " does not name a selected filament slot.";
                return false;
            }
        }
    }
    return true;
}

std::vector<NativeSettingDefinition> build_native_setting_definitions(const Slic3r::DynamicPrintConfig& config,
                                                                      NativeSettingScope scope)
{
    std::vector<NativeSettingDefinition> definitions;
    definitions.reserve(Slic3r::print_config_def.options.size());
    for (const auto& [key, config_def] : Slic3r::print_config_def.options) {
        if (!native_scalar_setting(config_def, config, scope))
            continue;
        std::string default_value = config.opt_serialize(key);
        if (default_value.size() > max_native_value_bytes)
            continue;
        NativeSettingDefinition definition;
        definition.key = key;
        definition.label = !config_def.full_label.empty() ? config_def.full_label : config_def.label;
        definition.category = config_def.category.empty() ? "Other" : config_def.category;
        definition.tooltip = config_def.tooltip;
        definition.unit = config_def.sidetext;
        definition.default_value = std::move(default_value);
        switch (config_def.type) {
        case Slic3r::coBool: definition.kind = NativeSettingKind::boolean; break;
        case Slic3r::coInt:
            definition.kind = NativeSettingKind::integer;
            definition.has_range = config_def.min > -std::numeric_limits<float>::max() / 2 ||
                                   config_def.max < std::numeric_limits<float>::max() / 2;
            definition.min = config_def.min;
            definition.max = config_def.max;
            break;
        case Slic3r::coFloat:
        case Slic3r::coPercent:
        case Slic3r::coFloatOrPercent:
            definition.kind = NativeSettingKind::number;
            definition.has_range = config_def.min > -std::numeric_limits<float>::max() / 2 ||
                                   config_def.max < std::numeric_limits<float>::max() / 2;
            definition.min = config_def.min;
            definition.max = config_def.max;
            break;
        case Slic3r::coEnum:
            definition.kind = NativeSettingKind::choice;
            definition.choices.reserve(config_def.enum_values.size());
            for (std::size_t index = 0; index < config_def.enum_values.size(); ++index) {
                NativeSettingChoice choice;
                choice.value = config_def.enum_values[index];
                choice.label = index < config_def.enum_labels.size() && !config_def.enum_labels[index].empty()
                                   ? config_def.enum_labels[index]
                                   : choice.value;
                definition.choices.push_back(std::move(choice));
            }
            break;
        case Slic3r::coString: definition.kind = NativeSettingKind::text; break;
        default: continue;
        }
        definitions.push_back(std::move(definition));
    }
    std::sort(definitions.begin(), definitions.end(), [](const NativeSettingDefinition& left,
                                                         const NativeSettingDefinition& right) {
        if (left.category != right.category)
            return left.category < right.category;
        if (left.label != right.label)
            return left.label < right.label;
        return left.key < right.key;
    });
    return definitions;
}

bool apply_print_override(Slic3r::DynamicPrintConfig& config, const std::string& key, const std::string& value,
                          const std::set<std::string, std::less<>>& filament_keys, std::size_t filament_count,
                          std::string& error)
{
    try {
        Slic3r::ConfigOption* target = config.option(key, false);
        if (target != nullptr && target->is_vector() && filament_keys.find(key) != filament_keys.end()) {
            Slic3r::DynamicPrintConfig parsed;
            parsed.set_deserialize_strict(key, value);
            const Slic3r::ConfigOption* source = parsed.option(key);
            if (source == nullptr || !source->is_vector() ||
                static_cast<const Slic3r::ConfigOptionVectorBase*>(source)->empty()) {
                error = "The filament override did not produce any values: " + key;
                return false;
            }
            auto* vector = static_cast<Slic3r::ConfigOptionVectorBase*>(target);
            const std::size_t value_count = vector->empty() ? filament_count : vector->size();
            if (vector->size() != value_count)
                vector->resize(value_count);
            for (std::size_t index = 0; index < value_count; ++index)
                vector->set_at(source, index, 0);
            return true;
        }
        config.set_deserialize_strict(key, value);
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool apply_filament_slot_override(Slic3r::DynamicPrintConfig& config, const std::string& key,
                                  const std::string& value, std::size_t slot,
                                  std::size_t filament_count, std::string& error)
{
    if (slot >= filament_count) {
        error = "A per-filament override names a slot that is not selected.";
        return false;
    }
    if (!is_filament_slot_override_key(key)) {
        error = "This setting cannot be overridden per filament slot: " + key;
        return false;
    }
    try {
        Slic3r::ConfigOption* target = config.option(key, false);
        if (target == nullptr || !target->is_vector()) {
            error = "The selected profiles do not expose this filament setting as a per-slot vector: " + key;
            return false;
        }
        Slic3r::DynamicPrintConfig parsed;
        parsed.set_deserialize_strict(key, value);
        const Slic3r::ConfigOption* source = parsed.option(key);
        if (source == nullptr || !source->is_vector() ||
            static_cast<const Slic3r::ConfigOptionVectorBase*>(source)->empty()) {
            error = "The per-filament override did not produce any values: " + key;
            return false;
        }
        auto* vector = static_cast<Slic3r::ConfigOptionVectorBase*>(target);
        const auto* self_index = config.option<Slic3r::ConfigOptionInts>("filament_self_index");
        if (self_index != nullptr && self_index->values.size() == vector->size()) {
            bool found = false;
            for (std::size_t column = 0; column < self_index->values.size(); ++column) {
                if (self_index->values[column] == static_cast<int>(slot + 1)) {
                    vector->set_at(source, column, 0);
                    found = true;
                }
            }
            if (!found) {
                error = "The selected printer has no filament columns for this slot.";
                return false;
            }
        } else {
            if (vector->size() != filament_count)
                vector->resize(filament_count);
            vector->set_at(source, slot, 0);
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

void load_vendor_family(const std::filesystem::path& directory, const std::string& vendor,
                        Slic3r::PresetBundle& bundle)
{
    if (directory.empty() || !valid_vendor_name(vendor) || !std::filesystem::is_regular_file(directory / (vendor + ".json")))
        throw std::runtime_error("The OrcaSlicer system preset directory is not configured.");

    constexpr auto rule = Slic3r::ForwardCompatibilitySubstitutionRule::Disable;
    Slic3r::PresetBundle filament_library;
    filament_library.load_vendor_configs_from_json(directory.string(), Slic3r::PresetBundle::ORCA_FILAMENT_LIBRARY,
                                                    Slic3r::PresetBundle::LoadSystem, rule, nullptr, false);
    bundle.load_vendor_configs_from_json(directory.string(), vendor, Slic3r::PresetBundle::LoadSystem,
                                         rule, &filament_library, false);
    bundle.set_default_suppressed(true);
}

bool selectable_fff_printer(const Slic3r::Preset& preset)
{
    return preset.is_visible && !preset.is_default && preset.printer_technology() == Slic3r::ptFFF;
}

bool selectable_profile(const Slic3r::Preset& preset)
{
    return preset.is_visible && preset.is_compatible && !preset.is_default;
}

template<typename Collection>
std::vector<std::string> compatible_names(const Collection& collection)
{
    std::vector<std::string> names;
    for (const Slic3r::Preset& preset : collection.get_presets()) {
        if (selectable_profile(preset))
            names.push_back(preset.name);
    }
    return names;
}

void move_to_front(std::vector<std::string>& names, const std::string& preferred)
{
    const auto found = std::find(names.begin(), names.end(), preferred);
    if (found != names.end() && found != names.begin())
        std::rotate(names.begin(), found, found + 1);
}

} // namespace

std::vector<std::string> available_profile_vendors()
{
    std::vector<std::string> vendors;
    const auto directory = profiles_directory();
    if (directory.empty())
        return vendors;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (error || !entry.is_regular_file() || entry.path().extension() != ".json")
            continue;
        const std::string vendor = entry.path().stem().string();
        if (vendor == Slic3r::PresetBundle::ORCA_FILAMENT_LIBRARY || vendor == "blacklist" || !valid_vendor_name(vendor))
            continue;
        vendors.push_back(vendor);
    }
    std::sort(vendors.begin(), vendors.end());
    return vendors;
}

ProfileCatalog read_profile_catalog(const std::string& vendor)
{
    ProfileCatalog catalog;
    catalog.vendor = vendor;
    try {
        Slic3r::PresetBundle bundle;
        load_vendor_family(profiles_directory(), vendor, bundle);

        const auto& printers = bundle.printers.get_presets();
        for (std::size_t index = 0; index < printers.size(); ++index) {
            const Slic3r::Preset& printer = printers[index];
            if (!selectable_fff_printer(printer))
                continue;

            bundle.printers.select_preset(index);
            bundle.update_compatible(Slic3r::PresetSelectCompatibleType::Never);

            PrinterProfiles entry;
            entry.name      = printer.name;
            entry.model     = printer.config.opt_string("printer_model");
            if (const auto* nozzles = printer.config.option<Slic3r::ConfigOptionFloats>("nozzle_diameter");
                nozzles != nullptr && !nozzles->values.empty())
                entry.extruder_count = static_cast<std::uint32_t>(std::min<std::size_t>(nozzles->values.size(), 64));
            if (const auto* area = printer.config.option<Slic3r::ConfigOptionPoints>("printable_area")) {
                entry.printable_area.reserve(area->values.size());
                for (const Slic3r::Vec2d& point : area->values)
                    entry.printable_area.push_back({point.x(), point.y()});
            }
            auto            processes = compatible_names(bundle.prints);
            move_to_front(processes, printer.config.opt_string("default_print_profile"));
            for (const std::string& process_name : processes) {
                bundle.prints.select_preset_by_name(process_name, true);
                bundle.update_compatible(Slic3r::PresetSelectCompatibleType::Never);

                ProcessProfiles process;
                process.name      = process_name;
                process.filaments = compatible_names(bundle.filaments);
                if (const auto* defaults = printer.config.option<Slic3r::ConfigOptionStrings>("default_filament_profile");
                    defaults && !defaults->values.empty())
                    move_to_front(process.filaments, defaults->values.front());
                if (!process.filaments.empty())
                    entry.processes.push_back(std::move(process));
            }
            if (!entry.processes.empty())
                catalog.printers.push_back(std::move(entry));
        }
        if (catalog.printers.empty())
            catalog.error = "The selected vendor does not contain a complete FFF preset combination.";
    } catch (const std::exception& error) {
        catalog.error = error.what();
    }
    return catalog;
}

Slic3r::DynamicPrintConfig profile_config(const ProfileSelection& selection, std::string& error)
{
    try {
        Slic3r::PresetBundle bundle;
        load_vendor_family(profiles_directory(), selection.vendor, bundle);

        bundle.printers.select_preset_by_name(selection.printer, true);
        const Slic3r::Preset& printer = bundle.printers.get_edited_preset();
        if (!selectable_fff_printer(printer) || printer.name != selection.printer) {
            error = "The selected printer profile is no longer available.";
            return {};
        }

        bundle.update_compatible(Slic3r::PresetSelectCompatibleType::Never);
        const Slic3r::Preset* process = bundle.prints.find_preset(selection.process, false);
        if (!process || !selectable_profile(*process)) {
            error = "The selected process profile is not compatible with this printer.";
            return {};
        }
        bundle.prints.select_preset_by_name(selection.process, true);
        bundle.update_compatible(Slic3r::PresetSelectCompatibleType::Never);

        const std::vector<std::string> filaments = selected_filaments(selection);
        if (filaments.empty() || filaments.size() > max_filament_slots ||
            selection.additional_filaments.size() > max_filament_slots - 1) {
            error = "The project has an invalid filament slot list.";
            return {};
        }
        for (const std::string& filament_name : filaments) {
            const Slic3r::Preset* filament = bundle.filaments.find_preset(filament_name, false);
            if (!filament || !selectable_profile(*filament)) {
                error = "A selected filament profile is not compatible with this printer and process.";
                return {};
            }
        }
        bundle.filaments.select_preset_by_name(filaments.front(), true);
        std::set<std::string, std::less<>> filament_keys;
        for (const std::string& filament_name : filaments) {
            if (const Slic3r::Preset* preset = bundle.filaments.find_preset(filament_name, true); preset != nullptr)
                for (const std::string& key : preset->config.keys())
                    filament_keys.insert(key);
        }

        bundle.filament_presets = filaments;
        bundle.update_filament_count();
        bundle.set_num_filaments(static_cast<unsigned>(filaments.size()));
        for (std::size_t index = 0; index < filaments.size(); ++index)
            bundle.set_filament_preset(index, filaments[index]);

        const auto* nozzle_diameters = printer.config.option<Slic3r::ConfigOptionFloats>("nozzle_diameter");
        const std::size_t extruder_count =
            nozzle_diameters == nullptr ? 1 : std::max<std::size_t>(nozzle_diameters->values.size(), 1);
        if (!selection.filament_map.empty()) {
            if (selection.filament_map.size() != filaments.size()) {
                error = "The filament-to-extruder map does not match the selected filament slots.";
                return {};
            }
            std::vector<int> filament_map;
            filament_map.reserve(selection.filament_map.size());
            for (const std::uint32_t extruder : selection.filament_map) {
                if (extruder == 0 || extruder > extruder_count) {
                    error = "A filament is mapped to an extruder that the selected printer does not have.";
                    return {};
                }
                filament_map.push_back(static_cast<int>(extruder));
            }
            bundle.project_config.option<Slic3r::ConfigOptionInts>("filament_map", true)->values =
                std::move(filament_map);
            bundle.project_config.set_key_value(
                "filament_map_mode",
                new Slic3r::ConfigOptionEnum<Slic3r::FilamentMapMode>(Slic3r::FilamentMapMode::fmmManual));
        }
        bundle.update_multi_material_filament_presets();
        Slic3r::DynamicPrintConfig config = bundle.full_config_secure();
        if (!apply_native_overrides(config, selection.native_overrides, NativeSettingScope::profile, error))
            return {};
        for (const char* key : supported_print_override_keys) {
            const auto found = selection.overrides.find(key);
            if (found != selection.overrides.end() &&
                !apply_print_override(config, key, found->second, filament_keys, filaments.size(), error))
                return {};
        }
        if (!selection.filament_overrides.empty()) {
            if (selection.filament_overrides.size() != filaments.size()) {
                error = "The per-filament override list does not match the selected filament slots.";
                return {};
            }
            for (std::size_t slot = 0; slot < selection.filament_overrides.size(); ++slot) {
                for (const auto& [key, value] : selection.filament_overrides[slot]) {
                    if (!apply_filament_slot_override(config, key, value, slot, filaments.size(), error))
                        return {};
                }
            }
        }
        return config;
    } catch (const std::exception& exception) {
        error = exception.what();
        return {};
    }
}

std::vector<double> vfa_candidate_layer_heights_for_selection(const ProfileSelection& selection,
                                                              int extruder_id)
{
    try {
        Slic3r::PresetBundle bundle;
        load_vendor_family(profiles_directory(), selection.vendor, bundle);
        bundle.printers.select_preset_by_name(selection.printer, true);
        const Slic3r::Preset& printer = bundle.printers.get_edited_preset();
        if (!selectable_fff_printer(printer) || printer.name != selection.printer)
            return {};
        bundle.update_compatible(Slic3r::PresetSelectCompatibleType::Never);
        return Slic3r::vfa_candidate_layer_heights(bundle.prints, printer.config, extruder_id);
    } catch (const std::exception&) {
        return {};
    }
}

std::vector<NativeSettingDefinition> read_native_setting_definitions(const ProfileSelection& selection)
{
    ProfileSelection baseline = selection;
    baseline.overrides.clear();
    baseline.native_overrides.clear();
    std::string error;
    Slic3r::DynamicPrintConfig config = profile_config(baseline, error);
    if (!error.empty() || config.empty())
        return {};
    return build_native_setting_definitions(config, NativeSettingScope::profile);
}

std::vector<NativeSettingDefinition> read_model_setting_definitions(const ProfileSelection& selection,
                                                                    NativeSettingScope scope)
{
    if (scope != NativeSettingScope::object && scope != NativeSettingScope::part)
        return {};
    std::string error;
    Slic3r::DynamicPrintConfig config = profile_config(selection, error);
    if (!error.empty() || config.empty())
        return {};
    return build_native_setting_definitions(config, scope);
}

std::optional<std::string> parse_native_setting_value(const ProfileSelection& selection,
                                                      const std::string& key, const std::string& value,
                                                      std::string& error)
{
    const auto canonical = parse_native_overrides(selection, NativeOverrideMap{{key, value}}, error);
    if (!canonical)
        return std::nullopt;
    const auto found = canonical->find(key);
    return found == canonical->end() ? std::nullopt : std::optional<std::string>(found->second);
}

std::optional<NativeOverrideMap> parse_native_overrides(const ProfileSelection& selection,
                                                        const NativeOverrideMap& overrides,
                                                        std::string& error)
{
    error.clear();
    if (overrides.size() > max_native_overrides) {
        error = "The project has too many additional native overrides.";
        return std::nullopt;
    }
    ProfileSelection candidate = selection;
    candidate.overrides.clear();
    candidate.native_overrides = overrides;
    Slic3r::DynamicPrintConfig config = profile_config(candidate, error);
    if (!error.empty() || config.empty())
        return std::nullopt;

    NativeOverrideMap canonical;
    for (const auto& entry : overrides)
        canonical.emplace(entry.first, config.opt_serialize(entry.first));
    return canonical;
}

std::optional<NativeOverrideMap> parse_model_overrides(const ProfileSelection& selection,
                                                       NativeSettingScope scope,
                                                       const NativeOverrideMap& overrides,
                                                       std::string& error)
{
    error.clear();
    if (scope != NativeSettingScope::object && scope != NativeSettingScope::part) {
        error = "The model setting scope is invalid.";
        return std::nullopt;
    }
    Slic3r::DynamicPrintConfig config = profile_config(selection, error);
    if (!error.empty() || config.empty())
        return std::nullopt;
    if (!apply_native_overrides(config, overrides, scope, error))
        return std::nullopt;

    NativeOverrideMap canonical;
    for (const auto& entry : overrides)
        canonical.emplace(entry.first, config.opt_serialize(entry.first));
    return canonical;
}

void apply_plate_settings(Slic3r::DynamicPrintConfig& config, const PlateSettings& settings)
{
    switch (settings.bed_type) {
    case PlateBedType::inherit: break;
    case PlateBedType::cool:
        config.set_key_value("curr_bed_type", new Slic3r::ConfigOptionEnum<Slic3r::BedType>(Slic3r::btPC));
        break;
    case PlateBedType::engineering:
        config.set_key_value("curr_bed_type", new Slic3r::ConfigOptionEnum<Slic3r::BedType>(Slic3r::btEP));
        break;
    case PlateBedType::high_temp:
        config.set_key_value("curr_bed_type", new Slic3r::ConfigOptionEnum<Slic3r::BedType>(Slic3r::btPEI));
        break;
    case PlateBedType::textured_pei:
        config.set_key_value("curr_bed_type", new Slic3r::ConfigOptionEnum<Slic3r::BedType>(Slic3r::btPTE));
        break;
    case PlateBedType::textured_cool:
        config.set_key_value("curr_bed_type", new Slic3r::ConfigOptionEnum<Slic3r::BedType>(Slic3r::btPCT));
        break;
    case PlateBedType::supertack:
        config.set_key_value("curr_bed_type", new Slic3r::ConfigOptionEnum<Slic3r::BedType>(Slic3r::btSuperTack));
        break;
    }

    if (settings.print_sequence != PlatePrintSequence::inherit) {
        const auto sequence = settings.print_sequence == PlatePrintSequence::by_object
                                  ? Slic3r::PrintSequence::ByObject
                                  : Slic3r::PrintSequence::ByLayer;
        config.set_key_value("print_sequence", new Slic3r::ConfigOptionEnum<Slic3r::PrintSequence>(sequence));
    }

    if (settings.spiral_mode != PlateSpiralMode::inherit) {
        config.set_key_value("spiral_mode", new Slic3r::ConfigOptionBool(settings.spiral_mode == PlateSpiralMode::on));
    }
    if (settings.skirt_start_angle)
        config.set_key_value("skirt_start_angle", new Slic3r::ConfigOptionFloat(*settings.skirt_start_angle));
    if (!settings.first_layer_print_sequence.empty()) {
        std::vector<int> sequence;
        sequence.reserve(settings.first_layer_print_sequence.size());
        for (const std::uint32_t filament : settings.first_layer_print_sequence)
            sequence.push_back(static_cast<int>(filament));
        config.set_key_value("first_layer_print_sequence", new Slic3r::ConfigOptionInts(std::move(sequence)));
    }
    if (!settings.other_layer_print_sequences.empty()) {
        std::vector<int> sequence;
        for (const PlateLayerSequence& range : settings.other_layer_print_sequences) {
            sequence.push_back(static_cast<int>(range.from_layer));
            sequence.push_back(static_cast<int>(range.to_layer.value_or(
                static_cast<std::uint32_t>(std::numeric_limits<int>::max() - 1))));
            for (const std::uint32_t filament : range.order)
                sequence.push_back(static_cast<int>(filament));
        }
        config.set_key_value("other_layers_print_sequence_nums",
                              new Slic3r::ConfigOptionInt(static_cast<int>(settings.other_layer_print_sequences.size())));
        config.set_key_value("other_layers_print_sequence", new Slic3r::ConfigOptionInts(std::move(sequence)));
    }
}

} // namespace orca::web::detail
