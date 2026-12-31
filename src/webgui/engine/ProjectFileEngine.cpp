#include "ProjectFileInternal.hpp"

#include "ProfileBundleInternal.hpp"

#include "ProjectManifest.hpp"
#include "model/PrintOverrides.hpp"
#include "ModelTransformEngine.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <miniz.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <filesystem>
#include <memory>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace orca::web {

bool ProjectFileJob::projects_available()
{
    return true;
}

namespace detail {
namespace {

std::atomic<std::uint64_t> next_restore_directory{1};

bool append_zip_entry(const std::filesystem::path& archive, const std::string& entry, const void* data,
                      std::size_t size)
{
    return mz_zip_add_mem_to_archive_file_in_place(archive.string().c_str(), entry.c_str(), data, size, nullptr, 0,
                                                   MZ_DEFAULT_COMPRESSION) != MZ_FALSE;
}

std::filesystem::path add_web_project_metadata(const std::filesystem::path& native_path,
                                               const std::filesystem::path& final_path,
                                               const std::vector<ModelFile>& inputs,
                                               const std::vector<ModelPlate>& plates,
                                               std::uint64_t active_plate_id)
{
    if (plates.empty() || plates.size() > SessionStore::max_plates)
        return {};
    WebProjectManifest manifest;
    std::vector<std::uint64_t> plate_ids;
    plate_ids.reserve(plates.size());
    manifest.plates.reserve(plates.size());
    for (const ModelPlate& plate : plates) {
        if (plate.id == 0 || plate.name.empty() || plate.name.size() > SessionStore::max_plate_name_bytes ||
            std::find(plate_ids.begin(), plate_ids.end(), plate.id) != plate_ids.end())
            return {};
        plate_ids.push_back(plate.id);
        manifest.plates.push_back({plate.name, plate.settings});
    }
    const auto active = std::find(plate_ids.begin(), plate_ids.end(), active_plate_id);
    manifest.active_plate_index = active == plate_ids.end()
                                      ? 0
                                      : static_cast<std::uint32_t>(active - plate_ids.begin());
    std::uint64_t total_bytes = 0;
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        const ModelFile& input = inputs[index];
        const auto plate = std::find(plate_ids.begin(), plate_ids.end(), input.plate_id);
        if (input.size_bytes == 0 || input.size_bytes > max_web_project_source_bytes ||
            plate == plate_ids.end() ||
            total_bytes > max_web_project_source_bytes - input.size_bytes)
            return {};
        total_bytes += input.size_bytes;
        const std::string extension = input.stored_path.extension().string();
        manifest.models.push_back({input.client_name, input.media_type,
                                   std::string(web_project_source_prefix) + std::to_string(index) + extension,
                                   input.size_bytes, input.transform,
                                   static_cast<std::uint32_t>(plate - plate_ids.begin()), input.objects});
    }
    const std::string encoded_manifest = serialize_web_project_manifest(manifest);
    if (encoded_manifest.empty())
        return {};

    const std::filesystem::path metadata_path = final_path.string() + ".webmeta";
    std::error_code error;
    std::filesystem::remove(metadata_path, error);
    std::filesystem::copy_file(native_path, metadata_path, std::filesystem::copy_options::overwrite_existing, error);
    if (error)
        return {};

    for (std::size_t index = 0; index < manifest.models.size(); ++index) {
        const WebProjectModelRecord& model = manifest.models[index];
        std::ifstream input(inputs[index].stored_path, std::ios::binary);
        std::vector<char> bytes(static_cast<std::size_t>(model.bytes));
        if (!input || !input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) ||
            input.gcount() != static_cast<std::streamsize>(bytes.size()) ||
            !append_zip_entry(metadata_path, model.source_entry, bytes.data(), bytes.size())) {
            std::filesystem::remove(metadata_path, error);
            return {};
        }
    }
    if (!append_zip_entry(metadata_path, web_project_manifest_entry, encoded_manifest.data(), encoded_manifest.size())) {
        std::filesystem::remove(metadata_path, error);
        return {};
    }

    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!mz_zip_reader_init_file(&archive, metadata_path.string().c_str(), 0)) {
        std::filesystem::remove(metadata_path, error);
        return {};
    }
    mz_zip_reader_end(&archive);
    return metadata_path;
}

bool restore_web_project_models(const std::filesystem::path& project_path, ProjectFileResult& result)
{
    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!mz_zip_reader_init_file(&archive, project_path.string().c_str(), 0))
        return false;
    struct ArchiveGuard
    {
        mz_zip_archive& archive;
        ~ArchiveGuard() { mz_zip_reader_end(&archive); }
    } guard{archive};

    const int manifest_index = mz_zip_reader_locate_file(&archive, web_project_manifest_entry, nullptr, 0);
    if (manifest_index < 0)
        return false;
    mz_zip_archive_file_stat manifest_stat;
    if (!mz_zip_reader_file_stat(&archive, static_cast<mz_uint>(manifest_index), &manifest_stat) ||
        manifest_stat.m_uncomp_size == 0 || manifest_stat.m_uncomp_size > 512 * 1024)
        return false;
    std::string manifest_bytes(static_cast<std::size_t>(manifest_stat.m_uncomp_size), '\0');
    if (!mz_zip_reader_extract_to_mem(&archive, static_cast<mz_uint>(manifest_index), manifest_bytes.data(),
                                      manifest_bytes.size(), 0))
        return false;

    WebProjectManifest manifest;
    std::string manifest_error;
    if (!parse_web_project_manifest(manifest_bytes, manifest, manifest_error))
        return false;

    std::filesystem::path restore_dir;
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        restore_dir = project_path.parent_path() /
                      ("web-restore-" + std::to_string(next_restore_directory.fetch_add(1, std::memory_order_relaxed)));
        std::error_code error;
        if (std::filesystem::create_directory(restore_dir, error) && !error)
            break;
        restore_dir.clear();
    }
    if (restore_dir.empty())
        return false;

    const std::string prefix = web_project_source_prefix;
    for (std::size_t index = 0; index < manifest.models.size(); ++index) {
        const WebProjectModelRecord& model = manifest.models[index];
        if (model.source_entry.compare(0, prefix.size(), prefix) != 0)
            goto cleanup;
        const int source_index = mz_zip_reader_locate_file(&archive, model.source_entry.c_str(), nullptr, 0);
        mz_zip_archive_file_stat source_stat;
        if (source_index < 0 ||
            !mz_zip_reader_file_stat(&archive, static_cast<mz_uint>(source_index), &source_stat) ||
            source_stat.m_uncomp_size != model.bytes)
            goto cleanup;
        const std::string extension = std::filesystem::path(model.source_entry).extension().string();
        const auto restored_path = restore_dir / ("source-" + std::to_string(index) + extension);
        if (!mz_zip_reader_extract_to_file(&archive, static_cast<mz_uint>(source_index), restored_path.string().c_str(),
                                           0))
            goto cleanup;
        result.restored_models.push_back({restored_path, model.client_name, model.media_type, model.bytes,
                                          model.transform, model.plate_index, model.objects});
    }
    result.restored_plates.reserve(manifest.plates.size());
    for (const WebProjectPlateRecord& plate : manifest.plates)
        result.restored_plates.push_back({0, plate.name, plate.settings});
    result.restored_active_plate_index = manifest.active_plate_index;
    result.restored_directory = restore_dir;
    return true;

cleanup:
    result.restored_models.clear();
    result.restored_plates.clear();
    result.restored_active_plate_index = 0;
    std::error_code remove_error;
    std::filesystem::remove_all(restore_dir, remove_error);
    return false;
}

} // namespace

ProjectFileResult save_project_file(const std::vector<ModelFile>& inputs,
                                    const std::vector<ModelPlate>& plates,
                                    std::uint64_t                 active_plate_id,
                                    const ProfileSelection&                     profiles,
                                    const std::filesystem::path&                project_path)
{
    ProjectFileResult result;
    if (inputs.empty()) {
        result.error = "Add at least one model before saving the project.";
        return result;
    }
    if (plates.empty() || plates.size() > SessionStore::max_plates) {
        result.error = "The project has an invalid build plate list.";
        return result;
    }

    try {
        std::vector<std::uint64_t> plate_ids;
        plate_ids.reserve(plates.size());
        for (const ModelPlate& plate : plates) {
            if (plate.id == 0 || plate.name.empty() || plate.name.size() > SessionStore::max_plate_name_bytes ||
                std::find(plate_ids.begin(), plate_ids.end(), plate.id) != plate_ids.end()) {
                result.error = "The project has an invalid build plate.";
                return result;
            }
            for (const unsigned char c : plate.name) {
                if (c < 0x20 || c == 0x7f) {
                    result.error = "The project has an invalid build plate name.";
                    return result;
                }
            }
            plate_ids.push_back(plate.id);
        }
        if (std::find(plate_ids.begin(), plate_ids.end(), active_plate_id) == plate_ids.end())
            active_plate_id = plate_ids.front();

        Slic3r::Model model;
        std::vector<std::vector<std::pair<int, int>>> plate_instances(plates.size());
        for (std::size_t index = 0; index < inputs.size(); ++index) {
            const auto plate = std::find(plate_ids.begin(), plate_ids.end(), inputs[index].plate_id);
            if (plate == plate_ids.end()) {
                result.error = "A model references a build plate that is not part of the project.";
                return result;
            }
            Slic3r::Model imported = read_model_file(inputs[index].stored_path.string());
            apply_model_primitives(imported, inputs[index]);
            apply_model_transform(imported, inputs[index].transform);
            apply_model_structure(imported, inputs[index]);
            const int object_offset = static_cast<int>(model.objects.size());
            std::vector<int> instance_counts;
            instance_counts.reserve(imported.objects.size());
            for (const Slic3r::ModelObject* object : imported.objects)
                instance_counts.push_back(static_cast<int>(object->instances.size()));
            if (index == 0)
                model = std::move(imported);
            else {
                // Model::load_from only transfers project metadata; clone each object to merge files.
                for (Slic3r::ModelObject* object : imported.objects)
                    model.add_object(*object);
            }
            for (std::size_t object_index = 0; object_index < instance_counts.size(); ++object_index) {
                for (int instance_index = 0; instance_index < instance_counts[object_index]; ++instance_index) {
                    plate_instances[static_cast<std::size_t>(plate - plate_ids.begin())].emplace_back(
                        object_offset + static_cast<int>(object_index), instance_index);
                }
            }
        }
        if (model.objects.empty()) {
            result.error = "The project does not contain a model.";
            return result;
        }

        std::string profile_error;
        Slic3r::DynamicPrintConfig config = profile_config(profiles, profile_error);
        if (!profile_error.empty()) {
            result.error = profile_error;
            return result;
        }

        std::error_code remove_error;
        const std::filesystem::path native_path = project_path.string() + ".native";
        std::filesystem::remove(native_path, remove_error);
        Slic3r::PlateDataPtrs plate_data;
        try {
            plate_data.reserve(plates.size());
            for (std::size_t index = 0; index < plates.size(); ++index) {
                auto data = std::make_unique<Slic3r::PlateData>();
                data->plate_index = static_cast<int>(index);
                data->plate_name = plates[index].name;
                data->locked = plates[index].settings.locked;
                data->objects_and_instances = plate_instances[index];
                data->config.apply(config);
                apply_plate_settings(data->config, plates[index].settings);
                plate_data.push_back(data.release());
            }

            Slic3r::StoreParams store_params;
            store_params.path = native_path.string();
            store_params.model = &model;
            store_params.plate_data_list = plate_data;
            store_params.export_plate_idx = -1;
            store_params.config = &config;
            store_params.strategy = Slic3r::SaveStrategy::Zip64 | Slic3r::SaveStrategy::Silence;
            store_params.machine = Slic3r::Machine::from_bambu_flag(false);
            const bool stored = Slic3r::store_bbs_3mf(store_params);
            Slic3r::release_PlateData_list(plate_data);
            if (!stored) {
                result.error = "OrcaSlicer could not write the project archive.";
                return result;
            }
        } catch (...) {
            Slic3r::release_PlateData_list(plate_data);
            throw;
        }

        std::filesystem::remove(project_path, remove_error);

        const std::filesystem::path metadata_path =
            add_web_project_metadata(native_path, project_path, inputs, plates, active_plate_id);
        const std::filesystem::path complete_path = metadata_path.empty() ? native_path : metadata_path;
        std::filesystem::remove(project_path, remove_error);
        std::filesystem::rename(complete_path, project_path, remove_error);
        if (remove_error) {
            std::error_code cleanup_error;
            std::filesystem::remove(native_path, cleanup_error);
            std::filesystem::remove(metadata_path, cleanup_error);
            result.error = "The project archive could not be finalized.";
            return result;
        }
        std::filesystem::remove(native_path, remove_error);

        std::error_code size_error;
        result.bytes = std::filesystem::file_size(project_path, size_error);
        if (size_error || result.bytes == 0) {
            result.error = "The project archive was written but could not be read back.";
            return result;
        }
        result.success      = true;
        result.project_path = project_path;
        result.profiles     = profiles;
    } catch (const std::exception& error) {
        result.error = error.what();
    }
    return result;
}

std::vector<std::string> vector_option_values(const Slic3r::ConfigOption* option)
{
    if (option == nullptr || !option->is_vector())
        return {};
    return static_cast<const Slic3r::ConfigOptionVectorBase*>(option)->vserialize();
}

bool valid_portable_filament_override(const char* key, const std::string& value)
{
    return parse_print_overrides(PrintOverrides{{key, value}}).ok;
}

std::vector<std::vector<std::string>> filament_slot_groups(const Slic3r::DynamicPrintConfig& config,
                                                           const Slic3r::ConfigOption* option,
                                                           std::size_t filament_count)
{
    const std::vector<std::string> values = vector_option_values(option);
    if (values.empty() || filament_count == 0)
        return {};
    const auto* self_index = config.option<Slic3r::ConfigOptionInts>("filament_self_index");
    if (self_index != nullptr && self_index->values.size() == values.size()) {
        std::vector<std::vector<std::string>> groups(filament_count);
        for (std::size_t column = 0; column < values.size(); ++column) {
            const int slot = self_index->values[column];
            if (slot < 1 || static_cast<std::size_t>(slot) > filament_count)
                return {};
            groups[static_cast<std::size_t>(slot - 1)].push_back(values[column]);
        }
        if (std::any_of(groups.begin(), groups.end(), [](const std::vector<std::string>& group) {
                return group.empty();
            }))
            return {};
        return groups;
    }
    if (values.size() == filament_count) {
        std::vector<std::vector<std::string>> groups;
        groups.reserve(filament_count);
        for (const std::string& value : values)
            groups.push_back({value});
        return groups;
    }
    if (values.size() == 1)
        return std::vector<std::vector<std::string>>(filament_count, {values.front()});
    return {};
}

ProjectFileResult inspect_project_file(const std::filesystem::path& project_path)
{
    ProjectFileResult result;
    result.inspecting = true;
    result.project_path = project_path;
    try {
        Slic3r::DynamicPrintConfig config;
        Slic3r::ConfigSubstitutionContext substitutions{Slic3r::ForwardCompatibilitySubstitutionRule::Enable};
        Slic3r::PlateDataPtrs native_plates;
        struct PlateDataGuard
        {
            Slic3r::PlateDataPtrs& plates;
            ~PlateDataGuard() { Slic3r::release_PlateData_list(plates); }
        } plate_data_guard{native_plates};
        Slic3r::En3mfType file_type = Slic3r::En3mfType::From_Other;
        Slic3r::Model model = Slic3r::Model::read_from_archive(
            project_path.string(), &config, &substitutions, file_type,
            Slic3r::LoadStrategy::AddDefaultInstances | Slic3r::LoadStrategy::LoadModel |
                Slic3r::LoadStrategy::LoadConfig,
            &native_plates);

        if (const auto* printer = config.option<Slic3r::ConfigOptionString>("printer_settings_id"))
            result.profiles.printer = printer->value;
        if (const auto* process = config.option<Slic3r::ConfigOptionString>("print_settings_id"))
            result.profiles.process = process->value;
        if (const auto* filaments = config.option<Slic3r::ConfigOptionStrings>("filament_settings_id");
            filaments && !filaments->values.empty()) {
            std::size_t filament_count = filaments->values.size();
            while (filament_count > 0 && filaments->values[filament_count - 1].empty())
                --filament_count;
            if (filament_count > 0) {
                result.profiles.filament = filaments->values.front();
                result.profiles.additional_filaments.assign(filaments->values.begin() + 1,
                                                            filaments->values.begin() + filament_count);
                if (const auto* map = config.option<Slic3r::ConfigOptionInts>("filament_map");
                    map != nullptr && map->values.size() == filament_count) {
                    const auto* mode =
                        config.option<Slic3r::ConfigOptionEnum<Slic3r::FilamentMapMode>>("filament_map_mode");
                    if (mode != nullptr && mode->value == Slic3r::FilamentMapMode::fmmManual) {
                        result.profiles.filament_map.reserve(map->values.size());
                        for (const int extruder : map->values) {
                            if (extruder <= 0 || extruder > 64) {
                                result.profiles.filament_map.clear();
                                break;
                            }
                            result.profiles.filament_map.push_back(static_cast<std::uint32_t>(extruder));
                        }
                    }
                }
            }
        }
        if (result.profiles.vendor.empty() && !result.profiles.printer.empty()) {
            std::string printer_model;
            if (const auto* model = config.option<Slic3r::ConfigOptionString>("printer_model"))
                printer_model = model->value;
            for (const std::string& vendor : profile_vendors()) {
                auto candidate = result.profiles;
                candidate.vendor = vendor;
                const ProfileCatalog& catalog = load_profile_catalog(vendor);
                const auto printer = std::find_if(catalog.printers.begin(), catalog.printers.end(), [&](const PrinterProfiles& profile) {
                    return profile.name == candidate.printer && (printer_model.empty() || profile.model == printer_model);
                });
                if (printer != catalog.printers.end() && profile_selection_valid(catalog, candidate)) {
                    result.profiles = std::move(candidate);
                    break;
                }
            }
        }
        std::string                     baseline_error;
        Slic3r::DynamicPrintConfig      baseline;
        if (!result.profiles.vendor.empty() && !result.profiles.printer.empty())
            baseline = profile_config(result.profiles, baseline_error);
        const bool have_baseline = baseline_error.empty() && !baseline.empty();
        result.profiles.overrides.clear();
        result.profiles.filament_overrides.clear();
        const std::size_t filament_count = selected_filaments(result.profiles).size();
        for (const char* key : supported_print_override_keys) {
            if (!config.has(key))
                continue;
            if (have_baseline && baseline.has(key) && config.opt_serialize(key) == baseline.opt_serialize(key))
                continue;
            const Slic3r::ConfigOption* current = config.option(key, false);
            const Slic3r::ConfigOption* baseline_option = have_baseline ? baseline.option(key, false) : nullptr;
            if (is_filament_slot_override_key(key) && filament_count > 0 && current != nullptr && current->is_vector()) {
                const auto current_groups = filament_slot_groups(config, current, filament_count);
                const auto baseline_groups =
                    have_baseline ? filament_slot_groups(baseline, baseline_option, filament_count)
                                  : std::vector<std::vector<std::string>>{};
                if (!current_groups.empty()) {
                    bool any_difference = false;
                    bool all_equal = true;
                    std::vector<std::string> slot_values(filament_count);
                    std::vector<bool> uniform(filament_count, false);
                    std::vector<bool> different(filament_count, false);
                    for (std::size_t slot = 0; slot < filament_count; ++slot) {
                        const auto& group = current_groups[slot];
                        uniform[slot] = std::all_of(group.begin(), group.end(), [&](const std::string& value) {
                            return value == group.front();
                        });
                        if (uniform[slot])
                            slot_values[slot] = group.front();
                        else
                            all_equal = false;
                        if (slot != 0 && (!uniform[slot] || slot_values[slot] != slot_values.front()))
                            all_equal = false;
                        different[slot] =
                            !have_baseline || baseline_groups.size() != filament_count ||
                            baseline_groups[slot] != group;
                        any_difference = any_difference || different[slot];
                    }
                    if (!any_difference)
                        continue;
                    if (all_equal && valid_portable_filament_override(key, slot_values.front())) {
                        result.profiles.overrides[key] = slot_values.front();
                        continue;
                    }
                    const bool had_overrides = !result.profiles.filament_overrides.empty();
                    if (!had_overrides)
                        result.profiles.filament_overrides.resize(filament_count);
                    bool restored_any = false;
                    for (std::size_t slot = 0; slot < filament_count; ++slot) {
                        if (uniform[slot] && different[slot] &&
                            valid_portable_filament_override(key, slot_values[slot])) {
                            result.profiles.filament_overrides[slot][key] = slot_values[slot];
                            restored_any = true;
                        }
                    }
                    if (restored_any || had_overrides)
                        continue;
                    result.profiles.filament_overrides.clear();
                }
                continue;
            }
            result.profiles.overrides[key] = config.opt_serialize(key);
        }
        result.profiles.native_overrides.clear();
        std::string resolved_baseline_error;
        const Slic3r::DynamicPrintConfig resolved_baseline =
            profile_config(result.profiles, resolved_baseline_error);
        const bool have_resolved_baseline = resolved_baseline_error.empty() && !resolved_baseline.empty();
        for (const NativeSettingDefinition& definition : native_setting_definitions(result.profiles)) {
            if (result.profiles.native_overrides.size() >= 512 || !config.has(definition.key))
                continue;
            const std::string value = config.opt_serialize(definition.key);
            const std::string baseline_value = have_resolved_baseline && resolved_baseline.has(definition.key)
                                                   ? resolved_baseline.opt_serialize(definition.key)
                                                   : definition.default_value;
            if (value != baseline_value && value.size() <= 16 * 1024)
                result.profiles.native_overrides[definition.key] = value;
        }
        // Web metadata is optional: an unreadable sidecar must not make a valid native project unopenable.
        restore_web_project_models(project_path, result);
        result.success = true;
    } catch (const std::exception& error) {
        result.error = error.what();
    }
    return result;
}

} // namespace detail

} // namespace orca::web
