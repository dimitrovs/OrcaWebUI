#pragma once

#include "ModelTransform.hpp"
#include "ModelStructure.hpp"
#include "PlateSettings.hpp"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace orca::web {

struct ModelPlate
{
    std::uint64_t id{0};
    std::string   name;
    PlateSettings settings;

    bool operator==(const ModelPlate& other) const
    {
        return id == other.id && name == other.name && settings == other.settings;
    }
};

struct ModelFile
{
    std::uint64_t id;
    std::string   client_name;
    std::string   media_type;
    std::filesystem::path stored_path;
    std::uint64_t size_bytes;
    ModelTransform transform;
    std::uint64_t plate_id{1};
    bool          visible{true};
    bool          printable{true};
    std::vector<ModelObjectState> objects;
    bool          structure_resolved{false};
};

enum class ImportError
{
    none,
    unsupported_format,
    empty_file,
    file_too_large,
    unreadable_file,
    storage_unavailable,
};

struct ImportResult
{
    ImportError             error{ImportError::none};
    std::optional<ModelFile> model;

    bool ok() const { return error == ImportError::none && model.has_value(); }
};

struct ModelTransformUpdate
{
    std::uint64_t id;
    ModelTransform transform;
};

struct ModelDuplicateRequest
{
    std::uint64_t id;
    ModelTransform transform;
};

struct ModelInstanceArrangementUpdate
{
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    std::size_t   instance_index{0};
    double        offset_x_mm{0.0};
    double        offset_y_mm{0.0};
    double        rotation_z_degrees{0.0};
};

struct RestoredModelSource
{
    std::filesystem::path path;
    std::string           client_name;
    std::string           media_type;
    std::uint64_t         bytes{0};
    ModelTransform        transform;
    std::size_t           plate_index{0};
    std::vector<ModelObjectState> objects;
};

struct DerivedModelSource
{
    std::filesystem::path path;
    std::string           client_name;
    std::string           media_type;
    std::uint64_t         bytes{0};
};

enum class ImportTransfer
{
    copy,
    move,
};

// Owns files uploaded to one Wt session. The spool file supplied by Wt is
// temporary, so imported bytes are copied into a directory owned by this store.
class SessionStore
{
public:
    static constexpr std::uint64_t max_file_size = 1024ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t default_plate_id = 1;
    static constexpr std::size_t   max_plates = 64;
    static constexpr std::size_t   max_plate_name_bytes = 80;

    explicit SessionStore(std::filesystem::path root = make_session_directory());
    ~SessionStore();

    SessionStore(const SessionStore&)            = delete;
    SessionStore& operator=(const SessionStore&) = delete;

    ImportResult import_file(const std::filesystem::path& spool_file,
                             const std::string&           client_name,
                             ImportTransfer               transfer = ImportTransfer::copy);
    std::vector<ModelFile> models() const;
    std::vector<ModelFile> models_for_plate(std::uint64_t plate_id) const;
    std::vector<ModelPlate> plates() const;
    std::uint64_t active_plate_id() const;
    std::uint64_t slice_fingerprint(std::uint64_t plate_id) const;
    bool set_active_plate(std::uint64_t plate_id);
    std::optional<ModelPlate> add_plate(std::string name = {});
    bool rename_plate(std::uint64_t plate_id, std::string name);
    bool set_plate_settings(std::uint64_t plate_id, PlateSettings settings);
    bool remove_plate(std::uint64_t plate_id);
    bool move_models_to_plate(const std::vector<std::uint64_t>& ids, std::uint64_t plate_id);
    bool adopt_model_structure(std::uint64_t id, std::vector<ModelObjectState> objects);
    bool set_model_visible(std::uint64_t id, bool visible);
    bool set_model_printable(std::uint64_t id, bool printable);
    bool set_model_object_visible(std::uint64_t id, std::size_t object_index, bool visible);
    bool set_model_object_printable(std::uint64_t id, std::size_t object_index, bool printable);
    bool set_model_instance_visible(std::uint64_t id, std::size_t object_index, std::size_t instance_index,
                                    bool visible);
    bool set_model_instance_printable(std::uint64_t id, std::size_t object_index, std::size_t instance_index,
                                      bool printable);
    bool set_model_instance_arrangements(const std::vector<ModelInstanceArrangementUpdate>& updates);
    bool add_model_object_instances(std::uint64_t id, std::size_t object_index,
                                    const std::vector<ModelInstanceState>& instances);
    bool rename_model_object(std::uint64_t id, std::size_t object_index, std::string name);
    std::optional<NativeOverrideMap> model_object_config(std::uint64_t id, std::size_t object_index) const;
    bool set_model_object_config(std::uint64_t id, std::size_t object_index, NativeOverrideMap config);
    std::optional<std::vector<double>> model_object_layer_profile(std::uint64_t id, std::size_t object_index) const;
    bool set_model_object_layer_profile(std::uint64_t id, std::size_t object_index, std::vector<double> profile);
    bool add_model_brim_ear(std::uint64_t id, std::size_t object_index, ModelBrimEarState ear);
    bool remove_model_brim_ear(std::uint64_t id, std::size_t object_index, std::size_t ear_index);
    bool clear_model_brim_ears(std::uint64_t id, std::size_t object_index);
    bool set_model_part_visible(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                                bool visible);
    bool rename_model_part(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                           std::string name);
    bool set_model_part_kind(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                             std::string kind);
    bool add_model_primitive(std::uint64_t id, std::size_t object_index, ModelPartState primitive);
    bool set_model_primitive_geometry(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                                      std::vector<double> dimensions,
                                      std::array<double, 3> offset,
                                      std::array<double, 3> rotation);
    bool remove_model_primitive(std::uint64_t id, std::size_t object_index, std::size_t part_index);
    std::optional<NativeOverrideMap> model_part_config(std::uint64_t id, std::size_t object_index,
                                                       std::size_t part_index) const;
    bool set_model_part_config(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                               NativeOverrideMap config);
    bool update_transform(std::uint64_t id, ModelTransform transform);
    bool update_transforms(const std::vector<ModelTransformUpdate>& updates);
    bool rename_model(std::uint64_t id, std::string client_name);
    bool copy_models(const std::vector<std::uint64_t>& ids);
    bool cut_models(const std::vector<std::uint64_t>& ids);
    std::vector<ModelFile> clipboard_models() const;
    bool clipboard_available() const;
    std::optional<std::vector<ModelFile>> paste_models(const std::vector<ModelTransform>& transforms);
    std::optional<ModelFile> duplicate_model(std::uint64_t id,
                                             std::optional<ModelTransform> transform = std::nullopt);
    std::optional<std::vector<ModelFile>> duplicate_models(const std::vector<ModelDuplicateRequest>& requests);
    bool remove_model(std::uint64_t id);
    bool remove_models(const std::vector<std::uint64_t>& ids);
    std::optional<std::vector<ModelFile>> replace_model_with_restored(
        std::uint64_t id, const std::vector<RestoredModelSource>& restored,
        const std::vector<ModelPlate>& restored_plates = {}, std::size_t active_plate_index = 0);
    std::optional<std::vector<ModelFile>> replace_model_with_derived_sources(
        std::uint64_t id, std::vector<DerivedModelSource> sources);
    std::optional<std::vector<ModelFile>> replace_models_with_derived_sources(
        const std::vector<std::uint64_t>& ids, std::vector<DerivedModelSource> sources);
    void reset_transforms();
    void reset_transforms_for_plate(std::uint64_t plate_id);
    bool undo();
    bool redo();
    bool can_undo() const;
    bool can_redo() const;
    void clear();

    const std::filesystem::path& root() const { return m_root; }

    static std::string error_message(ImportError error);

private:
    struct SessionState
    {
        std::vector<ModelFile>  models;
        std::vector<ModelPlate> plates;
        std::uint64_t           active_plate_id{default_plate_id};
    };

    static std::filesystem::path make_session_directory();
    static std::string           clean_client_name(const std::string& name);
    static std::string           clean_plate_name(const std::string& name);
    static std::string           clean_structure_name(const std::string& name);
    static std::string           extension_lowercase(const std::string& name);
    static bool                  is_supported_extension(const std::string& extension);
    void                         record_history();
    void                         normalize_active_plate_locked();

    std::filesystem::path  m_root;
    mutable std::mutex     m_mutex;
    std::vector<ModelFile> m_models;
    std::vector<ModelPlate> m_plates;
    std::uint64_t          m_active_plate_id{default_plate_id};
    std::uint64_t          m_next_id{1};
    std::uint64_t          m_next_plate_id{default_plate_id + 1};
    std::vector<SessionState> m_undo;
    std::vector<SessionState> m_redo;
    std::vector<ModelFile> m_clipboard;
    bool m_clipboard_cut{false};
};

} // namespace orca::web
