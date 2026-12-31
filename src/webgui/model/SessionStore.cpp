#include "SessionStore.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <random>
#include <string_view>
#include <system_error>
#include <utility>

namespace orca::web {
namespace {

std::atomic<std::uint64_t> next_session{1};

bool valid_file_name_byte(unsigned char c)
{
    return c >= 0x20 && c != 0x7f && c != '/' && c != '\\';
}

std::size_t valid_utf8_length(std::string_view value)
{
    if (value.empty())
        return 0;
    const unsigned char lead = static_cast<unsigned char>(value.front());
    std::size_t length = 0;
    if (lead < 0x80)
        return 1;
    if (lead >= 0xc2 && lead <= 0xdf)
        length = 2;
    else if (lead >= 0xe0 && lead <= 0xef)
        length = 3;
    else if (lead >= 0xf0 && lead <= 0xf4)
        length = 4;
    else
        return 0;
    if (value.size() < length)
        return 0;
    for (std::size_t index = 1; index < length; ++index) {
        if ((static_cast<unsigned char>(value[index]) & 0xc0) != 0x80)
            return 0;
    }
    const unsigned char second = static_cast<unsigned char>(value[1]);
    if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
        (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90))
        return 0;
    return length;
}

std::string clean_display_name(std::string_view value, std::size_t maximum_bytes)
{
    const auto trim = [](std::string_view text) {
        while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
            text.remove_prefix(1);
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
            text.remove_suffix(1);
        return text;
    };
    const std::string_view trimmed = trim(value);
    std::string clean;
    clean.reserve(std::min(trimmed.size(), maximum_bytes));
    for (std::size_t index = 0; index < trimmed.size();) {
        const std::size_t length = valid_utf8_length(trimmed.substr(index));
        if (length == 0) {
            ++index;
            continue;
        }
        if (clean.size() + length > maximum_bytes)
            return {};
        const unsigned char first = static_cast<unsigned char>(trimmed[index]);
        if (length != 1 || (first >= 0x20 && first != 0x7f))
            clean.append(trimmed.substr(index, length));
        index += length;
    }
    return std::string(trim(clean));
}

constexpr std::size_t max_model_objects = 256;
constexpr std::size_t max_object_parts = 1024;
constexpr std::size_t max_model_parts = 4096;
constexpr std::size_t max_model_config_entries = 512;
constexpr std::size_t max_model_config_key_bytes = 128;
constexpr std::size_t max_model_config_value_bytes = 16 * 1024;
constexpr std::size_t max_layer_profile_values = 4096;

bool editable_part_kind(std::string_view kind)
{
    return kind == "normal_part" || kind == "negative_part" || kind == "modifier_part" ||
           kind == "support_enforcer" || kind == "support_blocker";
}

bool sanitize_model_config(const NativeOverrideMap& config)
{
    if (config.size() > max_model_config_entries)
        return false;
    for (const auto& [key, value] : config) {
        if (key.empty() || key.size() > max_model_config_key_bytes || value.size() > max_model_config_value_bytes ||
            value.find('\0') != std::string::npos)
            return false;
        if (!std::all_of(key.begin(), key.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
            }))
            return false;
    }
    return true;
}

bool sanitize_layer_profile(bool& resolved, std::vector<double>& profile)
{
    if (profile.size() > max_layer_profile_values || profile.size() % 2 != 0 || profile.size() == 2)
        return false;
    double previous_z = -1.0;
    for (std::size_t index = 0; index < profile.size(); index += 2) {
        const double z = profile[index];
        const double layer_height = profile[index + 1];
        if (!std::isfinite(z) || !std::isfinite(layer_height) || z < 0.0 || z > 1.0e6 || z < previous_z ||
            layer_height <= 0.0 || layer_height > 1.0e6)
            return false;
        previous_z = z;
    }
    if (!profile.empty() && profile.front() != 0.0)
        return false;
    if (!profile.empty())
        resolved = true;
    return true;
}

bool sanitize_model_structure(std::vector<ModelObjectState>& objects)
{
    if (objects.size() > max_model_objects)
        return false;
    std::size_t total_parts = 0;
    for (std::size_t object_index = 0; object_index < objects.size(); ++object_index) {
        ModelObjectState& object = objects[object_index];
        if (object.parts.size() > max_object_parts || total_parts > max_model_parts - object.parts.size() ||
            object.instance_count > 65535)
            return false;
        if (object.instances.empty() && object.instance_count > 0)
            object.instances.assign(object.instance_count, {object.visible, object.printable});
        if (object.instances.size() > 65535 ||
            !std::all_of(object.instances.begin(), object.instances.end(), valid_model_instance_arrangement))
            return false;
        object.instance_count = static_cast<std::uint32_t>(object.instances.size());
        if (!object.instances.empty()) {
            object.visible = std::any_of(object.instances.begin(), object.instances.end(),
                                         [](const ModelInstanceState& instance) { return instance.visible; });
            object.printable = std::any_of(object.instances.begin(), object.instances.end(),
                                           [](const ModelInstanceState& instance) { return instance.printable; });
        }
        total_parts += object.parts.size();
        object.name = clean_display_name(object.name, 255);
        if (object.name.empty())
            object.name = "Object " + std::to_string(object_index + 1);
        if (!sanitize_model_config(object.config))
            return false;
        if (!object.config.empty())
            object.config_resolved = true;
        if (!sanitize_layer_profile(object.layer_profile_resolved, object.layer_height_profile))
            return false;
        if (object.brim_ears.size() > max_model_brim_ears ||
            !std::all_of(object.brim_ears.begin(), object.brim_ears.end(), valid_model_brim_ear))
            return false;
        if (!object.brim_ears.empty())
            object.brim_ears_resolved = true;
        bool primitive_seen = false;
        for (std::size_t part_index = 0; part_index < object.parts.size(); ++part_index) {
            ModelPartState& part = object.parts[part_index];
            part.name = clean_display_name(part.name, 255);
            if (part.name.empty())
                part.name = "Part " + std::to_string(part_index + 1);
            const bool valid_kind = !part.kind.empty() && part.kind.size() <= 64 &&
                                    std::all_of(part.kind.begin(), part.kind.end(), [](unsigned char c) {
                                        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
                                    });
            if (!valid_kind)
                part.kind = "normal_part";
            if (!valid_model_primitive(part.primitive_shape, part.primitive_size, part.primitive_offset,
                                       part.primitive_rotation))
                return false;
            if (part.primitive_shape.empty() && primitive_seen)
                return false;
            primitive_seen = primitive_seen || !part.primitive_shape.empty();
            if (!sanitize_model_config(part.config))
                return false;
            if (!part.config.empty())
                part.config_resolved = true;
        }
    }
    return true;
}

bool valid_plate_settings(const PlateSettings& settings)
{
    const auto valid_order = [](const std::vector<std::uint32_t>& order) {
        if (order.empty() || order.size() > 64)
            return false;
        for (std::size_t index = 0; index < order.size(); ++index) {
            const std::uint32_t filament = order[index];
            const auto previous_end = order.begin() + static_cast<std::ptrdiff_t>(index);
            if (filament == 0 || filament > 64 || std::find(order.begin(), previous_end, filament) != previous_end)
                return false;
        }
        return true;
    };
    if (static_cast<unsigned>(settings.bed_type) > static_cast<unsigned>(PlateBedType::supertack) ||
        static_cast<unsigned>(settings.print_sequence) >
            static_cast<unsigned>(PlatePrintSequence::by_object) ||
        static_cast<unsigned>(settings.spiral_mode) > static_cast<unsigned>(PlateSpiralMode::on))
        return false;
    if (settings.skirt_start_angle &&
        (!std::isfinite(*settings.skirt_start_angle) || *settings.skirt_start_angle < -180.0 ||
         *settings.skirt_start_angle > 180.0))
        return false;
    if (!settings.first_layer_print_sequence.empty() && !valid_order(settings.first_layer_print_sequence))
        return false;
    if (settings.other_layer_print_sequences.size() > 64)
        return false;
    std::uint32_t previous_to = 1;
    bool previous_open = false;
    for (const PlateLayerSequence& range : settings.other_layer_print_sequences) {
        if (range.from_layer < 2 || range.from_layer > 1000000 || previous_open || range.from_layer <= previous_to ||
            !valid_order(range.order))
            return false;
        if (range.to_layer && (*range.to_layer < range.from_layer || *range.to_layer > 1000000))
            return false;
        previous_open = !range.to_layer.has_value();
        previous_to = range.to_layer.value_or(0);
    }
    return true;
}

bool same_transform(const ModelTransform& left, const ModelTransform& right)
{
    return left.x_mm == right.x_mm && left.y_mm == right.y_mm && left.z_mm == right.z_mm &&
           left.rotation_x_degrees == right.rotation_x_degrees &&
           left.rotation_y_degrees == right.rotation_y_degrees &&
           left.rotation_z_degrees == right.rotation_z_degrees && left.scale == right.scale &&
           left.mirror_x == right.mirror_x && left.mirror_y == right.mirror_y &&
           left.mirror_z == right.mirror_z;
}

} // namespace

std::filesystem::path SessionStore::make_session_directory()
{
    const auto base = std::filesystem::temp_directory_path();
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        const auto id   = next_session.fetch_add(1, std::memory_order_relaxed);
        const auto salt = std::random_device{}();
        const auto path = base / ("orcaslicer-web-" + std::to_string(id) + "-" + std::to_string(salt));
        std::error_code error;
        if (std::filesystem::create_directory(path, error))
            return path;
        if (error)
            return path;
    }
    return base / ("orcaslicer-web-" + std::to_string(next_session.fetch_add(1, std::memory_order_relaxed)));
}

SessionStore::SessionStore(std::filesystem::path root) : m_root(std::move(root))
{
    m_plates.push_back({default_plate_id, "Plate 1", {}});
}

SessionStore::~SessionStore()
{
    std::error_code error;
    std::filesystem::remove_all(m_root, error);
}

std::string SessionStore::clean_client_name(const std::string& name)
{
    const auto separator = name.find_last_of("/\\");
    const auto basename  = separator == std::string::npos ? name : name.substr(separator + 1);

    std::string clean;
    clean.reserve(std::min<std::size_t>(basename.size(), 255));
    for (const unsigned char c : basename) {
        if (clean.size() == 255)
            break;
        if (valid_file_name_byte(c))
            clean.push_back(static_cast<char>(c));
    }

    const auto first_non_space = std::find_if_not(clean.begin(), clean.end(), [](char c) { return c == ' '; });
    clean.erase(clean.begin(), first_non_space);
    while (!clean.empty() && (clean.back() == ' ' || clean.back() == '.'))
        clean.pop_back();
    return clean == "." || clean == ".." ? std::string{} : clean;
}

std::string SessionStore::clean_plate_name(const std::string& name)
{
    return clean_display_name(name, max_plate_name_bytes);
}

std::string SessionStore::clean_structure_name(const std::string& name)
{
    return clean_display_name(name, 255);
}

std::string SessionStore::extension_lowercase(const std::string& name)
{
    const auto position = name.find_last_of('.');
    if (position == std::string::npos)
        return {};

    std::string extension = name.substr(position);
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return extension;
}

bool SessionStore::is_supported_extension(const std::string& extension)
{
    static constexpr const char* supported[] = {
        ".3mf", ".amf", ".drc", ".fbx", ".glb", ".gltf", ".obj", ".ply", ".step", ".stl", ".stp",
    };
    return std::find(std::begin(supported), std::end(supported), extension) != std::end(supported);
}

void SessionStore::record_history()
{
    constexpr std::size_t max_history = 50;
    if (m_undo.size() == max_history)
        m_undo.erase(m_undo.begin());
    m_undo.push_back({m_models, m_plates, m_active_plate_id});
    m_redo.clear();
}

void SessionStore::normalize_active_plate_locked()
{
    const auto current = std::find_if(m_plates.begin(), m_plates.end(), [this](const ModelPlate& plate) {
        return plate.id == m_active_plate_id;
    });
    if (current != m_plates.end())
        return;
    if (m_plates.empty())
        m_plates.push_back({default_plate_id, "Plate 1", {}});
    m_active_plate_id = m_plates.front().id;
}

ImportResult SessionStore::import_file(const std::filesystem::path& spool_file,
                                       const std::string&           client_name,
                                       ImportTransfer               transfer)
{
    std::string clean_name = clean_client_name(client_name);
    if (clean_name.empty())
        clean_name = "model";
    const std::string extension  = extension_lowercase(clean_name);
    if (!is_supported_extension(extension))
        return {ImportError::unsupported_format, std::nullopt};

    std::error_code error;
    const auto      size = std::filesystem::file_size(spool_file, error);
    if (error)
        return {ImportError::unreadable_file, std::nullopt};
    if (size == 0)
        return {ImportError::empty_file, std::nullopt};
    if (size > max_file_size)
        return {ImportError::file_too_large, std::nullopt};

    std::lock_guard lock(m_mutex);
    normalize_active_plate_locked();
    std::filesystem::create_directories(m_root, error);
    if (error)
        return {ImportError::storage_unavailable, std::nullopt};

    const auto id = m_next_id++;
    const auto stored_path = m_root / ("model-" + std::to_string(id) + extension);
    if (transfer == ImportTransfer::move) {
        std::filesystem::rename(spool_file, stored_path, error);
        if (error) {
            error.clear();
            std::filesystem::copy_file(spool_file, stored_path,
                                       std::filesystem::copy_options::overwrite_existing, error);
            if (!error) {
                std::filesystem::remove(spool_file, error);
                if (error) {
                    std::error_code remove_error;
                    std::filesystem::remove(stored_path, remove_error);
                    return {ImportError::storage_unavailable, std::nullopt};
                }
            }
        }
    } else {
        std::filesystem::copy_file(spool_file, stored_path,
                                   std::filesystem::copy_options::overwrite_existing, error);
    }
    if (error) {
        std::error_code remove_error;
        std::filesystem::remove(stored_path, remove_error);
        return {ImportError::storage_unavailable, std::nullopt};
    }

    ModelFile model{id, clean_name, "model/" + extension.substr(1), stored_path, size, ModelTransform{},
                    m_active_plate_id, true, true, {}, false};
    if (extension == ".stl") {
        std::string part_name = clean_name;
        const auto dot = part_name.find_last_of('.');
        if (dot != std::string::npos && dot != 0)
            part_name.resize(dot);
        part_name = clean_structure_name(part_name);
        if (part_name.empty())
            part_name = "STL model";
        ModelObjectState object;
        object.name = part_name;
        ModelPartState part;
        part.name = part_name;
        object.parts.push_back(std::move(part));
        object.instances.push_back({true, true});
        model.objects.push_back(std::move(object));
    }
    record_history();
    m_models.push_back(model);
    return {ImportError::none, std::move(model)};
}

std::vector<ModelFile> SessionStore::models() const
{
    std::lock_guard lock(m_mutex);
    return m_models;
}

std::vector<ModelFile> SessionStore::models_for_plate(std::uint64_t plate_id) const
{
    std::lock_guard lock(m_mutex);
    std::vector<ModelFile> models;
    for (const ModelFile& model : m_models) {
        if (model.plate_id == plate_id)
            models.push_back(model);
    }
    return models;
}

std::vector<ModelPlate> SessionStore::plates() const
{
    std::lock_guard lock(m_mutex);
    return m_plates;
}

std::uint64_t SessionStore::active_plate_id() const
{
    std::lock_guard lock(m_mutex);
    return m_active_plate_id;
}

std::uint64_t SessionStore::slice_fingerprint(std::uint64_t plate_id) const
{
    std::lock_guard lock(m_mutex);
    const auto plate = std::find_if(m_plates.begin(), m_plates.end(), [plate_id](const ModelPlate& candidate) {
        return candidate.id == plate_id;
    });
    if (plate == m_plates.end())
        return 0;

    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix_bytes = [&](const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (std::size_t index = 0; index < size; ++index) {
            hash ^= bytes[index];
            hash *= 1099511628211ULL;
        }
    };
    const auto mix_u64 = [&](std::uint64_t value) { mix_bytes(&value, sizeof(value)); };
    const auto mix_double = [&](double value) {
        std::uint64_t bits = 0;
        static_assert(sizeof(bits) == sizeof(value));
        std::memcpy(&bits, &value, sizeof(bits));
        mix_u64(bits);
    };
    const auto mix_string = [&](const std::string& value) {
        mix_u64(static_cast<std::uint64_t>(value.size()));
        mix_bytes(value.data(), value.size());
    };
    const auto mix_config = [&](bool resolved, const NativeOverrideMap& config) {
        mix_u64(resolved ? 1U : 0U);
        mix_u64(config.size());
        for (const auto& [key, value] : config) {
            mix_string(key);
            mix_string(value);
        }
    };
    const auto mix_layer_profile = [&](const ModelObjectState& object) {
        mix_u64(object.layer_profile_resolved ? 1U : 0U);
        mix_u64(object.layer_height_profile.size());
        for (const double value : object.layer_height_profile)
            mix_double(value);
    };
    const auto mix_brim_ears = [&](const ModelObjectState& object) {
        mix_u64(object.brim_ears_resolved ? 1U : 0U);
        mix_u64(object.brim_ears.size());
        for (const ModelBrimEarState& ear : object.brim_ears) {
            for (const double value : ear.position)
                mix_double(value);
            mix_double(ear.radius);
        }
    };

    mix_u64(plate->id);
    mix_string(plate->name);
    mix_bytes(&plate->settings.bed_type, sizeof(plate->settings.bed_type));
    mix_bytes(&plate->settings.print_sequence, sizeof(plate->settings.print_sequence));
    mix_bytes(&plate->settings.spiral_mode, sizeof(plate->settings.spiral_mode));
    mix_u64(plate->settings.skirt_start_angle ? 1U : 0U);
    if (plate->settings.skirt_start_angle)
        mix_double(*plate->settings.skirt_start_angle);
    mix_u64(plate->settings.first_layer_print_sequence.size());
    for (const std::uint32_t filament : plate->settings.first_layer_print_sequence)
        mix_u64(filament);
    mix_u64(plate->settings.other_layer_print_sequences.size());
    for (const PlateLayerSequence& range : plate->settings.other_layer_print_sequences) {
        mix_u64(range.from_layer);
        mix_u64(range.to_layer.value_or(0));
        mix_u64(range.order.size());
        for (const std::uint32_t filament : range.order)
            mix_u64(filament);
    }

    std::size_t model_count = 0;
    for (const ModelFile& model : m_models) {
        if (model.plate_id != plate_id)
            continue;
        ++model_count;
        mix_u64(model.id);
        mix_string(model.client_name);
        mix_string(model.media_type);
        mix_string(model.stored_path.generic_string());
        mix_u64(model.size_bytes);
        mix_double(model.transform.x_mm);
        mix_double(model.transform.y_mm);
        mix_double(model.transform.z_mm);
        mix_double(model.transform.rotation_x_degrees);
        mix_double(model.transform.rotation_y_degrees);
        mix_double(model.transform.rotation_z_degrees);
        mix_double(model.transform.scale);
        mix_u64((model.transform.mirror_x ? 1U : 0U) | (model.transform.mirror_y ? 2U : 0U) |
                (model.transform.mirror_z ? 4U : 0U));
        mix_u64(model.printable ? 1U : 0U);
        mix_u64(model.objects.size());
        for (const ModelObjectState& object : model.objects) {
            mix_string(object.name);
            mix_u64(object.instance_count);
            mix_u64(object.printable ? 1U : 0U);
            mix_u64(object.instances.size());
            for (const ModelInstanceState& instance : object.instances) {
                mix_u64(instance.printable ? 1U : 0U);
                mix_double(instance.arrange_offset_x_mm);
                mix_double(instance.arrange_offset_y_mm);
                mix_double(instance.arrange_rotation_z_degrees);
            }
            mix_config(object.config_resolved, object.config);
            mix_layer_profile(object);
            mix_brim_ears(object);
            mix_u64(object.parts.size());
            for (const ModelPartState& part : object.parts) {
                mix_string(part.name);
                mix_string(part.kind);
                mix_string(part.primitive_shape);
                mix_u64(part.primitive_size.size());
                for (const double value : part.primitive_size)
                    mix_double(value);
                for (const double value : part.primitive_offset)
                    mix_double(value);
                for (const double value : part.primitive_rotation)
                    mix_double(value);
                mix_config(part.config_resolved, part.config);
            }
        }
    }
    mix_u64(model_count);
    return hash;
}

bool SessionStore::set_active_plate(std::uint64_t plate_id)
{
    std::lock_guard lock(m_mutex);
    if (std::none_of(m_plates.begin(), m_plates.end(), [plate_id](const ModelPlate& plate) {
            return plate.id == plate_id;
        }))
        return false;
    m_active_plate_id = plate_id;
    return true;
}

std::optional<ModelPlate> SessionStore::add_plate(std::string name)
{
    std::lock_guard lock(m_mutex);
    if (m_plates.size() >= max_plates)
        return std::nullopt;

    std::string clean;
    if (name.empty()) {
        for (std::size_t number = m_plates.size() + 1; number < m_plates.size() + max_plates + 2; ++number) {
            const std::string candidate = "Plate " + std::to_string(number);
            if (std::none_of(m_plates.begin(), m_plates.end(), [&](const ModelPlate& plate) {
                    return plate.name == candidate;
                })) {
                clean = candidate;
                break;
            }
        }
    } else
        clean = clean_plate_name(name);
    if (clean.empty())
        return std::nullopt;

    ModelPlate plate{m_next_plate_id++, std::move(clean), {}};
    record_history();
    m_plates.push_back(plate);
    return plate;
}

bool SessionStore::rename_plate(std::uint64_t plate_id, std::string name)
{
    const std::string clean = clean_plate_name(name);
    if (clean.empty())
        return false;
    std::lock_guard lock(m_mutex);
    const auto plate = std::find_if(m_plates.begin(), m_plates.end(), [plate_id](const ModelPlate& candidate) {
        return candidate.id == plate_id;
    });
    if (plate == m_plates.end())
        return false;
    if (plate->name == clean)
        return true;
    record_history();
    plate->name = clean;
    return true;
}

bool SessionStore::set_plate_settings(std::uint64_t plate_id, PlateSettings settings)
{
    if (!valid_plate_settings(settings))
        return false;
    std::lock_guard lock(m_mutex);
    const auto plate = std::find_if(m_plates.begin(), m_plates.end(), [plate_id](const ModelPlate& candidate) {
        return candidate.id == plate_id;
    });
    if (plate == m_plates.end())
        return false;
    if (plate->settings == settings)
        return true;
    record_history();
    plate->settings = settings;
    return true;
}

bool SessionStore::remove_plate(std::uint64_t plate_id)
{
    std::lock_guard lock(m_mutex);
    if (m_plates.size() <= 1)
        return false;
    const auto plate = std::find_if(m_plates.begin(), m_plates.end(), [plate_id](const ModelPlate& candidate) {
        return candidate.id == plate_id;
    });
    if (plate == m_plates.end())
        return false;
    if (plate->settings.locked)
        return false;
    const std::uint64_t fallback = plate == m_plates.begin() ? m_plates[1].id : m_plates.front().id;
    record_history();
    for (ModelFile& model : m_models) {
        if (model.plate_id == plate_id)
            model.plate_id = fallback;
    }
    m_plates.erase(plate);
    if (m_active_plate_id == plate_id)
        m_active_plate_id = fallback;
    normalize_active_plate_locked();
    return true;
}

bool SessionStore::move_models_to_plate(const std::vector<std::uint64_t>& ids, std::uint64_t plate_id)
{
    if (ids.empty())
        return false;
    std::lock_guard lock(m_mutex);
    if (std::none_of(m_plates.begin(), m_plates.end(), [plate_id](const ModelPlate& plate) {
            return plate.id == plate_id;
        }))
        return false;

    std::vector<ModelFile*> resolved;
    resolved.reserve(ids.size());
    for (const std::uint64_t id : ids) {
        if (std::any_of(resolved.begin(), resolved.end(), [id](const ModelFile* model) { return model->id == id; }))
            return false;
        const auto found = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (found == m_models.end())
            return false;
        resolved.push_back(&*found);
    }

    const bool changed = std::any_of(resolved.begin(), resolved.end(), [plate_id](const ModelFile* model) {
        return model->plate_id != plate_id;
    });
    if (!changed)
        return true;
    record_history();
    for (ModelFile* model : resolved)
        model->plate_id = plate_id;
    return true;
}

bool SessionStore::adopt_model_structure(std::uint64_t id, std::vector<ModelObjectState> objects)
{
    if (objects.empty() || !sanitize_model_structure(objects))
        return false;

    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end())
        return false;

    for (std::size_t object_index = 0; object_index < objects.size(); ++object_index) {
        ModelObjectState& detected = objects[object_index];
        if (object_index >= model->objects.size()) {
            if (!model->visible) {
                detected.visible = false;
                for (ModelInstanceState& instance : detected.instances)
                    instance.visible = false;
            }
            if (!model->printable) {
                detected.printable = false;
                for (ModelInstanceState& instance : detected.instances)
                    instance.printable = false;
            }
            continue;
        }
        const ModelObjectState& existing = model->objects[object_index];
        if (!existing.name.empty())
            detected.name = existing.name;
        detected.visible = existing.visible;
        detected.printable = existing.printable;
        if (existing.config_resolved) {
            detected.config_resolved = true;
            detected.config = existing.config;
        }
        if (existing.layer_profile_resolved) {
            detected.layer_profile_resolved = true;
            detected.layer_height_profile = existing.layer_height_profile;
        }
        if (existing.brim_ears_resolved) {
            detected.brim_ears_resolved = true;
            detected.brim_ears = existing.brim_ears;
        }
        for (std::size_t part_index = 0; part_index < detected.parts.size() && part_index < existing.parts.size();
             ++part_index) {
            ModelPartState& part = detected.parts[part_index];
            const ModelPartState& old_part = existing.parts[part_index];
            if (!old_part.name.empty())
                part.name = old_part.name;
            part.visible = old_part.visible;
            part.kind = old_part.kind;
            part.primitive_shape = old_part.primitive_shape;
            part.primitive_size = old_part.primitive_size;
            part.primitive_offset = old_part.primitive_offset;
            part.primitive_rotation = old_part.primitive_rotation;
            if (old_part.config_resolved) {
                part.config_resolved = true;
                part.config = old_part.config;
            }
        }
        for (std::size_t instance_index = 0; instance_index < detected.instances.size() &&
                                               instance_index < existing.instances.size();
             ++instance_index)
            detected.instances[instance_index] = existing.instances[instance_index];
        for (std::size_t instance_index = existing.instances.size(); instance_index < detected.instances.size();
             ++instance_index) {
            if (!existing.visible)
                detected.instances[instance_index].visible = false;
            if (!existing.printable)
                detected.instances[instance_index].printable = false;
        }
        if (!detected.instances.empty()) {
            detected.visible = std::any_of(detected.instances.begin(), detected.instances.end(),
                                           [](const ModelInstanceState& instance) { return instance.visible; });
            detected.printable = std::any_of(detected.instances.begin(), detected.instances.end(),
                                             [](const ModelInstanceState& instance) { return instance.printable; });
        }
    }
    model->objects = std::move(objects);
    model->visible = std::any_of(model->objects.begin(), model->objects.end(),
                                 [](const ModelObjectState& object) { return object.visible; });
    model->printable = std::any_of(model->objects.begin(), model->objects.end(),
                                   [](const ModelObjectState& object) { return object.printable; });
    model->structure_resolved = true;
    return true;
}

bool SessionStore::set_model_visible(std::uint64_t id, bool visible)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end())
        return false;
    const bool changed = model->visible != visible ||
                         std::any_of(model->objects.begin(), model->objects.end(), [visible](const ModelObjectState& object) {
                             return object.visible != visible ||
                                    std::any_of(object.instances.begin(), object.instances.end(),
                                                [visible](const ModelInstanceState& instance) {
                                                    return instance.visible != visible;
                                                });
                         });
    if (!changed)
        return true;
    record_history();
    model->visible = visible;
    for (ModelObjectState& object : model->objects) {
        object.visible = visible;
        for (ModelInstanceState& instance : object.instances)
            instance.visible = visible;
    }
    return true;
}

bool SessionStore::set_model_printable(std::uint64_t id, bool printable)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end())
        return false;
    const bool changed = model->printable != printable ||
                         std::any_of(model->objects.begin(), model->objects.end(), [printable](const ModelObjectState& object) {
                             return object.printable != printable ||
                                    std::any_of(object.instances.begin(), object.instances.end(),
                                                [printable](const ModelInstanceState& instance) {
                                                    return instance.printable != printable;
                                                });
                         });
    if (!changed)
        return true;
    record_history();
    model->printable = printable;
    for (ModelObjectState& object : model->objects) {
        object.printable = printable;
        for (ModelInstanceState& instance : object.instances)
            instance.printable = printable;
    }
    return true;
}

bool SessionStore::set_model_object_visible(std::uint64_t id, std::size_t object_index, bool visible)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    const bool changed = object.visible != visible ||
                         std::any_of(object.instances.begin(), object.instances.end(),
                                     [visible](const ModelInstanceState& instance) {
                                         return instance.visible != visible;
                                     });
    if (!changed)
        return true;
    record_history();
    object.visible = visible;
    for (ModelInstanceState& instance : object.instances)
        instance.visible = visible;
    model->visible = std::any_of(model->objects.begin(), model->objects.end(),
                                 [](const ModelObjectState& object) { return object.visible; });
    return true;
}

bool SessionStore::set_model_object_printable(std::uint64_t id, std::size_t object_index, bool printable)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    const bool changed = object.printable != printable ||
                         std::any_of(object.instances.begin(), object.instances.end(),
                                     [printable](const ModelInstanceState& instance) {
                                         return instance.printable != printable;
                                     });
    if (!changed)
        return true;
    record_history();
    object.printable = printable;
    for (ModelInstanceState& instance : object.instances)
        instance.printable = printable;
    model->printable = std::any_of(model->objects.begin(), model->objects.end(),
                                   [](const ModelObjectState& object) { return object.printable; });
    return true;
}

bool SessionStore::set_model_instance_visible(std::uint64_t id, std::size_t object_index, std::size_t instance_index,
                                              bool visible)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size() ||
        instance_index >= model->objects[object_index].instances.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (object.instances[instance_index].visible == visible)
        return true;
    record_history();
    object.instances[instance_index].visible = visible;
    object.visible = std::any_of(object.instances.begin(), object.instances.end(),
                                 [](const ModelInstanceState& instance) { return instance.visible; });
    model->visible = std::any_of(model->objects.begin(), model->objects.end(),
                                 [](const ModelObjectState& candidate) { return candidate.visible; });
    return true;
}

bool SessionStore::set_model_instance_printable(std::uint64_t id, std::size_t object_index,
                                                std::size_t instance_index, bool printable)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size() ||
        instance_index >= model->objects[object_index].instances.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (object.instances[instance_index].printable == printable)
        return true;
    record_history();
    object.instances[instance_index].printable = printable;
    object.printable = std::any_of(object.instances.begin(), object.instances.end(),
                                   [](const ModelInstanceState& instance) { return instance.printable; });
    model->printable = std::any_of(model->objects.begin(), model->objects.end(),
                                   [](const ModelObjectState& candidate) { return candidate.printable; });
    return true;
}

bool SessionStore::set_model_instance_arrangements(
    const std::vector<ModelInstanceArrangementUpdate>& updates)
{
    if (updates.empty() || updates.size() > 65536)
        return false;

    std::lock_guard lock(m_mutex);
    std::vector<ModelInstanceState*> resolved;
    resolved.reserve(updates.size());
    bool changed = false;
    for (const ModelInstanceArrangementUpdate& update : updates) {
        const ModelInstanceState candidate{true, true, update.offset_x_mm, update.offset_y_mm,
                                           update.rotation_z_degrees};
        if (!valid_model_instance_arrangement(candidate))
            return false;
        const auto model = std::find_if(m_models.begin(), m_models.end(), [&](const ModelFile& candidate_model) {
            return candidate_model.id == update.model_id;
        });
        if (model == m_models.end() || update.object_index >= model->objects.size() ||
            update.instance_index >= model->objects[update.object_index].instances.size())
            return false;
        ModelInstanceState* instance =
            &model->objects[update.object_index].instances[update.instance_index];
        if (std::find(resolved.begin(), resolved.end(), instance) != resolved.end())
            return false;
        resolved.push_back(instance);
        changed = changed || instance->arrange_offset_x_mm != update.offset_x_mm ||
                  instance->arrange_offset_y_mm != update.offset_y_mm ||
                  instance->arrange_rotation_z_degrees != update.rotation_z_degrees;
    }
    if (!changed)
        return true;

    record_history();
    for (std::size_t index = 0; index < updates.size(); ++index) {
        resolved[index]->arrange_offset_x_mm = updates[index].offset_x_mm;
        resolved[index]->arrange_offset_y_mm = updates[index].offset_y_mm;
        resolved[index]->arrange_rotation_z_degrees = updates[index].rotation_z_degrees;
    }
    return true;
}

bool SessionStore::add_model_object_instances(std::uint64_t id, std::size_t object_index,
                                              const std::vector<ModelInstanceState>& instances)
{
    if (instances.empty() || instances.size() > 8192 ||
        !std::all_of(instances.begin(), instances.end(), valid_model_instance_arrangement))
        return false;

    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (object.instances.empty() || object.instances.size() + instances.size() > 65535)
        return false;

    record_history();
    object.instances.insert(object.instances.end(), instances.begin(), instances.end());
    object.instance_count = static_cast<std::uint32_t>(object.instances.size());
    object.visible = object.visible || std::any_of(instances.begin(), instances.end(),
                                                  [](const ModelInstanceState& instance) { return instance.visible; });
    object.printable = object.printable || std::any_of(instances.begin(), instances.end(),
                                                      [](const ModelInstanceState& instance) { return instance.printable; });
    model->visible = std::any_of(model->objects.begin(), model->objects.end(),
                                 [](const ModelObjectState& candidate) { return candidate.visible; });
    model->printable = std::any_of(model->objects.begin(), model->objects.end(),
                                   [](const ModelObjectState& candidate) { return candidate.printable; });
    return true;
}

bool SessionStore::rename_model_object(std::uint64_t id, std::size_t object_index, std::string name)
{
    const std::string clean = clean_structure_name(name);
    if (clean.empty())
        return false;
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    if (model->objects[object_index].name == clean)
        return true;
    record_history();
    model->objects[object_index].name = clean;
    return true;
}

std::optional<NativeOverrideMap> SessionStore::model_object_config(std::uint64_t id,
                                                                   std::size_t object_index) const
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return std::nullopt;
    return model->objects[object_index].config;
}

bool SessionStore::set_model_object_config(std::uint64_t id, std::size_t object_index, NativeOverrideMap config)
{
    if (!sanitize_model_config(config))
        return false;
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (object.config_resolved && object.config == config)
        return true;
    record_history();
    object.config = std::move(config);
    object.config_resolved = true;
    return true;
}

std::optional<std::vector<double>> SessionStore::model_object_layer_profile(std::uint64_t id,
                                                                             std::size_t object_index) const
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return std::nullopt;
    return model->objects[object_index].layer_height_profile;
}

bool SessionStore::set_model_object_layer_profile(std::uint64_t id, std::size_t object_index,
                                                  std::vector<double> profile)
{
    bool resolved = false;
    if (!sanitize_layer_profile(resolved, profile))
        return false;
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (object.layer_profile_resolved && object.layer_height_profile == profile)
        return true;
    record_history();
    object.layer_height_profile = std::move(profile);
    object.layer_profile_resolved = true;
    return true;
}

bool SessionStore::add_model_brim_ear(std::uint64_t id, std::size_t object_index, ModelBrimEarState ear)
{
    if (!valid_model_brim_ear(ear))
        return false;
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (object.brim_ears.size() >= max_model_brim_ears)
        return false;
    if (std::any_of(object.brim_ears.begin(), object.brim_ears.end(), [&](const ModelBrimEarState& existing) {
            return existing == ear;
        }))
        return false;
    record_history();
    object.brim_ears.push_back(ear);
    object.brim_ears_resolved = true;
    return true;
}

bool SessionStore::remove_model_brim_ear(std::uint64_t id, std::size_t object_index, std::size_t ear_index)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (ear_index >= object.brim_ears.size())
        return false;
    record_history();
    object.brim_ears.erase(object.brim_ears.begin() + static_cast<std::ptrdiff_t>(ear_index));
    object.brim_ears_resolved = true;
    return true;
}

bool SessionStore::clear_model_brim_ears(std::uint64_t id, std::size_t object_index)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (object.brim_ears_resolved && object.brim_ears.empty())
        return true;
    record_history();
    object.brim_ears.clear();
    object.brim_ears_resolved = true;
    return true;
}

bool SessionStore::set_model_part_visible(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                                          bool visible)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size() ||
        part_index >= model->objects[object_index].parts.size())
        return false;
    if (model->objects[object_index].parts[part_index].visible == visible)
        return true;
    record_history();
    model->objects[object_index].parts[part_index].visible = visible;
    return true;
}

bool SessionStore::rename_model_part(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                                     std::string name)
{
    const std::string clean = clean_structure_name(name);
    if (clean.empty())
        return false;
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size() ||
        part_index >= model->objects[object_index].parts.size())
        return false;
    if (model->objects[object_index].parts[part_index].name == clean)
        return true;
    record_history();
    model->objects[object_index].parts[part_index].name = clean;
    return true;
}

bool SessionStore::set_model_part_kind(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                                       std::string kind)
{
    if (!editable_part_kind(kind))
        return false;
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size() ||
        part_index >= model->objects[object_index].parts.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    ModelPartState& part = object.parts[part_index];
    if (!editable_part_kind(part.kind))
        return false;
    if (part.kind == kind)
        return true;
    if (part.kind == "normal_part" && kind != "normal_part") {
        const std::size_t normal_parts = std::count_if(object.parts.begin(), object.parts.end(),
                                                       [](const ModelPartState& candidate) {
                                                           return candidate.kind == "normal_part";
                                                       });
        if (normal_parts <= 1)
            return false;
    }
    record_history();
    part.kind = std::move(kind);
    return true;
}

bool SessionStore::add_model_primitive(std::uint64_t id, std::size_t object_index, ModelPartState primitive)
{
    primitive.name = clean_structure_name(primitive.name);
    if (primitive.name.empty()) {
        if (primitive.primitive_shape == "cube")
            primitive.name = "Cube";
        else if (primitive.primitive_shape == "cylinder")
            primitive.name = "Cylinder";
        else if (primitive.primitive_shape == "sphere")
            primitive.name = "Sphere";
        else if (primitive.primitive_shape == "cone")
            primitive.name = "Cone";
        else if (primitive.primitive_shape == "torus")
            primitive.name = "Torus";
        else
            return false;
    }
    if (!editable_part_kind(primitive.kind) || !valid_model_primitive(primitive.primitive_shape,
                                                                      primitive.primitive_size,
                                                                      primitive.primitive_offset,
                                                                      primitive.primitive_rotation) ||
        !sanitize_model_config(primitive.config) ||
        (!primitive.config.empty() && !primitive.config_resolved))
        return false;
    primitive.config_resolved = primitive.config_resolved || !primitive.config.empty();

    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || !model->structure_resolved || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (object.parts.size() >= max_object_parts)
        return false;
    std::size_t total_parts = 0;
    for (const ModelObjectState& candidate : model->objects)
        total_parts += candidate.parts.size();
    if (total_parts >= max_model_parts)
        return false;
    record_history();
    object.parts.push_back(std::move(primitive));
    return true;
}

bool SessionStore::set_model_primitive_geometry(std::uint64_t id, std::size_t object_index,
                                                std::size_t part_index, std::vector<double> dimensions,
                                                std::array<double, 3> offset, std::array<double, 3> rotation)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size() ||
        part_index >= model->objects[object_index].parts.size())
        return false;
    ModelPartState& part = model->objects[object_index].parts[part_index];
    if (part.primitive_shape.empty() ||
        !valid_model_primitive(part.primitive_shape, dimensions, offset, rotation))
        return false;
    if (part.primitive_size == dimensions && part.primitive_offset == offset && part.primitive_rotation == rotation)
        return true;
    record_history();
    part.primitive_size = std::move(dimensions);
    part.primitive_offset = offset;
    part.primitive_rotation = rotation;
    return true;
}

bool SessionStore::remove_model_primitive(std::uint64_t id, std::size_t object_index, std::size_t part_index)
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size())
        return false;
    ModelObjectState& object = model->objects[object_index];
    if (part_index >= object.parts.size() || object.parts[part_index].primitive_shape.empty())
        return false;
    const std::size_t remaining_normals = static_cast<std::size_t>(std::count_if(
        object.parts.begin(), object.parts.end(), [&](const ModelPartState& candidate) {
            return &candidate != &object.parts[part_index] && candidate.kind == "normal_part";
        }));
    if (remaining_normals == 0)
        return false;
    record_history();
    object.parts.erase(object.parts.begin() + static_cast<std::ptrdiff_t>(part_index));
    return true;
}

std::optional<NativeOverrideMap> SessionStore::model_part_config(std::uint64_t id, std::size_t object_index,
                                                                 std::size_t part_index) const
{
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size() ||
        part_index >= model->objects[object_index].parts.size())
        return std::nullopt;
    return model->objects[object_index].parts[part_index].config;
}

bool SessionStore::set_model_part_config(std::uint64_t id, std::size_t object_index, std::size_t part_index,
                                         NativeOverrideMap config)
{
    if (!sanitize_model_config(config))
        return false;
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end() || object_index >= model->objects.size() ||
        part_index >= model->objects[object_index].parts.size())
        return false;
    ModelPartState& part = model->objects[object_index].parts[part_index];
    if (part.config_resolved && part.config == config)
        return true;
    record_history();
    part.config = std::move(config);
    part.config_resolved = true;
    return true;
}

bool SessionStore::update_transform(std::uint64_t id, ModelTransform transform)
{
    return update_transforms({{id, std::move(transform)}});
}

bool SessionStore::update_transforms(const std::vector<ModelTransformUpdate>& updates)
{
    if (updates.empty())
        return false;

    std::lock_guard lock(m_mutex);
    std::vector<ModelFile*> resolved;
    resolved.reserve(updates.size());
    for (const ModelTransformUpdate& update : updates) {
        const auto duplicate = std::find_if(resolved.begin(), resolved.end(), [&](const ModelFile* model) {
            return model->id == update.id;
        });
        if (duplicate != resolved.end())
            return false;
        const auto found = std::find_if(m_models.begin(), m_models.end(), [&](const ModelFile& model) {
            return model.id == update.id;
        });
        if (found == m_models.end())
            return false;
        resolved.push_back(&*found);
    }

    bool changed = false;
    for (std::size_t index = 0; index < updates.size(); ++index)
        changed = changed || !same_transform(resolved[index]->transform, updates[index].transform);
    if (!changed)
        return true;

    record_history();
    for (std::size_t index = 0; index < updates.size(); ++index)
        resolved[index]->transform = updates[index].transform;
    return true;
}

bool SessionStore::rename_model(std::uint64_t id, std::string client_name)
{
    const std::string clean_name = clean_client_name(std::move(client_name));
    if (clean_name.empty())
        return false;
    std::lock_guard lock(m_mutex);
    const auto model = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == m_models.end())
        return false;
    if (model->client_name == clean_name)
        return true;
    record_history();
    model->client_name = clean_name;
    return true;
}

bool SessionStore::copy_models(const std::vector<std::uint64_t>& ids)
{
    std::lock_guard lock(m_mutex);
    std::vector<ModelFile> selected;
    selected.reserve(ids.size());
    for (const std::uint64_t id : ids) {
        const bool already_selected = std::any_of(selected.begin(), selected.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (already_selected)
            continue;
        const auto found = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (found != m_models.end())
            selected.push_back(*found);
    }
    if (selected.empty())
        return false;
    m_clipboard = std::move(selected);
    m_clipboard_cut = false;
    return true;
}

bool SessionStore::cut_models(const std::vector<std::uint64_t>& ids)
{
    std::lock_guard lock(m_mutex);
    std::vector<ModelFile> selected;
    selected.reserve(ids.size());
    for (const std::uint64_t id : ids) {
        const bool already_selected = std::any_of(selected.begin(), selected.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (already_selected)
            continue;
        const auto found = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (found != m_models.end())
            selected.push_back(*found);
    }
    if (selected.empty())
        return false;

    m_clipboard = selected;
    m_clipboard_cut = true;
    record_history();
    m_models.erase(std::remove_if(m_models.begin(), m_models.end(), [&](const ModelFile& model) {
        return std::find_if(selected.begin(), selected.end(), [&](const ModelFile& copied) {
            return copied.id == model.id;
        }) != selected.end();
    }), m_models.end());
    return true;
}

std::vector<ModelFile> SessionStore::clipboard_models() const
{
    std::lock_guard lock(m_mutex);
    return m_clipboard;
}

bool SessionStore::clipboard_available() const
{
    std::lock_guard lock(m_mutex);
    return !m_clipboard.empty();
}

std::optional<std::vector<ModelFile>> SessionStore::paste_models(const std::vector<ModelTransform>& transforms)
{
    std::lock_guard lock(m_mutex);
    if (m_clipboard.empty() || transforms.size() != m_clipboard.size())
        return std::nullopt;

    std::vector<ModelFile> copies;
    copies.reserve(m_clipboard.size());
    std::vector<std::filesystem::path> created_paths;
    created_paths.reserve(m_clipboard.size());
    for (std::size_t index = 0; index < m_clipboard.size(); ++index) {
        const ModelFile& source = m_clipboard[index];
        const std::uint64_t new_id = m_next_id++;
        const auto stored_path = m_root / ("model-" + std::to_string(new_id) +
                                           source.stored_path.extension().string());
        std::error_code error;
        std::filesystem::copy_file(source.stored_path, stored_path,
                                   std::filesystem::copy_options::overwrite_existing, error);
        if (error) {
            for (const auto& created : created_paths) {
                std::error_code remove_error;
                std::filesystem::remove(created, remove_error);
            }
            return std::nullopt;
        }
        created_paths.push_back(stored_path);
        ModelFile copy = source;
        copy.id = new_id;
        copy.stored_path = stored_path;
        copy.client_name = m_clipboard_cut ? source.client_name : "copy-of-" + source.client_name;
        copy.transform = transforms[index];
        normalize_active_plate_locked();
        copy.plate_id = m_active_plate_id;
        copies.push_back(std::move(copy));
    }

    record_history();
    m_models.insert(m_models.end(), copies.begin(), copies.end());
    return copies;
}

std::optional<std::vector<ModelFile>> SessionStore::replace_model_with_derived_sources(
    std::uint64_t id, std::vector<DerivedModelSource> sources)
{
    return replace_models_with_derived_sources({id}, std::move(sources));
}

std::optional<std::vector<ModelFile>> SessionStore::replace_models_with_derived_sources(
    const std::vector<std::uint64_t>& ids, std::vector<DerivedModelSource> sources)
{
    constexpr std::size_t max_derived_models = 64;
    if (ids.empty() || ids.size() > max_derived_models || sources.empty() ||
        sources.size() > max_derived_models)
        return std::nullopt;

    std::lock_guard lock(m_mutex);
    std::vector<std::size_t> positions;
    positions.reserve(ids.size());
    std::size_t insertion_index = std::numeric_limits<std::size_t>::max();
    for (std::size_t id_index = 0; id_index < ids.size(); ++id_index) {
        if (std::find(ids.begin(), ids.begin() + static_cast<std::ptrdiff_t>(id_index), ids[id_index]) !=
            ids.begin() + static_cast<std::ptrdiff_t>(id_index))
            return std::nullopt;
        const auto found = std::find_if(m_models.begin(), m_models.end(), [&](const ModelFile& model) {
            return model.id == ids[id_index];
        });
        if (found == m_models.end())
            return std::nullopt;
        if (id_index != 0 && found->plate_id != m_models[positions.front()].plate_id)
            return std::nullopt;
        const std::size_t position = static_cast<std::size_t>(found - m_models.begin());
        positions.push_back(position);
        insertion_index = std::min(insertion_index, position);
    }
    const ModelFile& original = m_models[positions.front()];

    std::vector<ModelFile> replacements;
    replacements.reserve(sources.size());
    for (std::size_t index = 0; index < sources.size(); ++index) {
        const DerivedModelSource& source = sources[index];
        const std::string client_name = clean_client_name(source.client_name);
        if (client_name.empty())
            return std::nullopt;
        const std::string extension = extension_lowercase(client_name);
        if (!is_supported_extension(extension) || source.bytes == 0 || source.bytes > max_file_size)
            return std::nullopt;
        if (source.media_type.size() > 128 ||
            std::any_of(source.media_type.begin(), source.media_type.end(), [](unsigned char c) {
                return c < 0x20 || c == 0x7f;
            }))
            return std::nullopt;

        std::error_code equivalent_error;
        if (!std::filesystem::equivalent(source.path.parent_path(), m_root, equivalent_error) || equivalent_error)
            return std::nullopt;
        std::error_code file_error;
        if (!std::filesystem::is_regular_file(source.path, file_error) || file_error)
            return std::nullopt;
        const std::uint64_t bytes = std::filesystem::file_size(source.path, file_error);
        if (file_error || bytes != source.bytes)
            return std::nullopt;
        const std::filesystem::path normalized_path = source.path.lexically_normal();
        if (std::any_of(positions.begin(), positions.end(), [&](std::size_t position) {
                return normalized_path == m_models[position].stored_path.lexically_normal();
            }))
            return std::nullopt;
        for (std::size_t previous = 0; previous < index; ++previous) {
            if (normalized_path == sources[previous].path.lexically_normal())
                return std::nullopt;
        }

        ModelFile derived;
        derived.id = index == 0 ? original.id : m_next_id + index - 1;
        derived.client_name = client_name;
        derived.media_type = source.media_type.empty()
                                 ? (extension == ".3mf" ? "model/3mf" : "application/octet-stream")
                                 : source.media_type;
        derived.stored_path = source.path;
        derived.size_bytes = source.bytes;
        derived.transform = ModelTransform{};
        derived.plate_id = original.plate_id;
        derived.visible = original.visible;
        derived.printable = original.printable;
        derived.structure_resolved = false;
        replacements.push_back(std::move(derived));
    }
    if (sources.size() > 1)
        m_next_id += sources.size() - 1;

    record_history();
    std::sort(positions.begin(), positions.end(), std::greater<std::size_t>());
    for (const std::size_t position : positions)
        m_models.erase(m_models.begin() + static_cast<std::ptrdiff_t>(position));
    m_models.insert(m_models.begin() + static_cast<std::ptrdiff_t>(insertion_index),
                    replacements.begin(), replacements.end());
    return replacements;
}

std::optional<std::vector<ModelFile>> SessionStore::replace_model_with_restored(
    std::uint64_t id, const std::vector<RestoredModelSource>& restored,
    const std::vector<ModelPlate>& restored_plates, std::size_t active_plate_index)
{
    if (restored.empty())
        return std::nullopt;
    std::lock_guard lock(m_mutex);
    const auto project = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& model) {
        return model.id == id;
    });
    if (project == m_models.end())
        return std::nullopt;
    const std::size_t project_index = static_cast<std::size_t>(project - m_models.begin());

    std::vector<std::string> clean_plate_names;
    std::vector<PlateSettings> clean_plate_settings;
    clean_plate_names.reserve(restored_plates.size());
    clean_plate_settings.reserve(restored_plates.size());
    for (const ModelPlate& restored_plate : restored_plates) {
        std::string clean = clean_plate_name(restored_plate.name);
        if (clean.empty() || !valid_plate_settings(restored_plate.settings))
            return std::nullopt;
        clean_plate_names.push_back(std::move(clean));
        clean_plate_settings.push_back(restored_plate.settings);
    }
    if (!clean_plate_names.empty() &&
        (clean_plate_names.size() > max_plates || active_plate_index >= clean_plate_names.size()))
        return std::nullopt;
    for (const RestoredModelSource& source : restored) {
        if (!clean_plate_names.empty() && source.plate_index >= clean_plate_names.size())
            return std::nullopt;
    }
    std::vector<std::vector<ModelObjectState>> restored_structures;
    restored_structures.reserve(restored.size());
    for (const RestoredModelSource& source : restored) {
        std::vector<ModelObjectState> objects = source.objects;
        if (!objects.empty() && !sanitize_model_structure(objects))
            return std::nullopt;
        restored_structures.push_back(std::move(objects));
    }

    std::vector<ModelPlate> next_plates = m_plates;
    std::vector<std::uint64_t> restored_plate_ids;
    std::uint64_t next_plate_id = m_next_plate_id;
    const bool only_project_model = std::all_of(m_models.begin(), m_models.end(), [&](const ModelFile& model) {
        return &model == &*project;
    });
    if (!clean_plate_names.empty() &&
        (only_project_model ? clean_plate_names.size() > max_plates
                            : m_plates.size() + clean_plate_names.size() > max_plates))
        return std::nullopt;
    if (!clean_plate_names.empty()) {
        if (only_project_model)
            next_plates.clear();
        restored_plate_ids.reserve(clean_plate_names.size());
        for (std::size_t index = 0; index < clean_plate_names.size(); ++index) {
            const std::uint64_t plate_id = next_plate_id++;
            restored_plate_ids.push_back(plate_id);
            next_plates.push_back({plate_id, clean_plate_names[index], clean_plate_settings[index]});
        }
    }

    std::error_code directory_error;
    std::filesystem::create_directories(m_root, directory_error);
    if (directory_error)
        return std::nullopt;

    std::vector<ModelFile> replacements;
    replacements.reserve(restored.size());
    std::vector<std::filesystem::path> created_paths;
    created_paths.reserve(restored.size());
    bool complete = true;
    for (std::size_t source_index = 0; source_index < restored.size(); ++source_index) {
        const RestoredModelSource& source = restored[source_index];
        const std::string extension = extension_lowercase(source.client_name);
        if (!is_supported_extension(extension)) {
            complete = false;
            break;
        }
        std::error_code size_error;
        if (std::filesystem::file_size(source.path, size_error) != source.bytes || size_error || source.bytes == 0 ||
            source.bytes > max_file_size || clean_client_name(source.client_name).empty()) {
            complete = false;
            break;
        }

        const std::uint64_t new_id = m_next_id++;
        const auto stored_path = m_root / ("model-" + std::to_string(new_id) + extension);
        std::error_code transfer_error;
        std::filesystem::rename(source.path, stored_path, transfer_error);
        if (transfer_error) {
            transfer_error.clear();
            std::filesystem::copy_file(source.path, stored_path,
                                       std::filesystem::copy_options::overwrite_existing, transfer_error);
            if (!transfer_error) {
                std::error_code remove_error;
                std::filesystem::remove(source.path, remove_error);
            }
        }
        if (transfer_error) {
            complete = false;
            break;
        }
        created_paths.push_back(stored_path);
        const std::uint64_t plate_id = clean_plate_names.empty()
                                           ? project->plate_id
                                           : restored_plate_ids[source.plate_index];
        const std::vector<ModelObjectState>& objects = restored_structures[source_index];
        const bool visible = objects.empty() ||
                             std::any_of(objects.begin(), objects.end(),
                                         [](const ModelObjectState& object) { return object.visible; });
        const bool printable = objects.empty() ||
                               std::any_of(objects.begin(), objects.end(),
                                           [](const ModelObjectState& object) { return object.printable; });
        replacements.push_back({new_id, clean_client_name(source.client_name), source.media_type, stored_path,
                                source.bytes, source.transform, plate_id, visible, printable, objects,
                                !objects.empty()});
    }

    if (!complete) {
        for (const auto& path : created_paths) {
            std::error_code error;
            std::filesystem::remove(path, error);
        }
        return std::nullopt;
    }

    record_history();
    m_models.erase(project);
    const auto insert_at = m_models.begin() + static_cast<std::ptrdiff_t>(
        std::min(project_index, m_models.size()));
    m_models.insert(insert_at, replacements.begin(), replacements.end());
    if (!clean_plate_names.empty()) {
        m_plates = std::move(next_plates);
        m_next_plate_id = next_plate_id;
        m_active_plate_id = restored_plate_ids[active_plate_index];
        normalize_active_plate_locked();
    }
    return replacements;
}

std::optional<ModelFile> SessionStore::duplicate_model(std::uint64_t id,
                                                       std::optional<ModelTransform> transform)
{
    ModelTransform selected;
    {
        std::lock_guard lock(m_mutex);
        const auto source = std::find_if(m_models.begin(), m_models.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (source == m_models.end())
            return std::nullopt;
        selected = transform ? std::move(*transform) : source->transform;
    }

    auto copies = duplicate_models({{id, std::move(selected)}});
    if (!copies || copies->size() != 1)
        return std::nullopt;
    return std::move(copies->front());
}

std::optional<std::vector<ModelFile>> SessionStore::duplicate_models(
    const std::vector<ModelDuplicateRequest>& requests)
{
    if (requests.empty())
        return std::nullopt;

    std::lock_guard lock(m_mutex);
    std::vector<const ModelFile*> sources;
    sources.reserve(requests.size());
    for (const ModelDuplicateRequest& request : requests) {
        const auto duplicate = std::find_if(sources.begin(), sources.end(), [&](const ModelFile* source) {
            return source->id == request.id;
        });
        if (duplicate != sources.end())
            return std::nullopt;
        const auto source = std::find_if(m_models.begin(), m_models.end(), [&](const ModelFile& model) {
            return model.id == request.id;
        });
        if (source == m_models.end())
            return std::nullopt;
        sources.push_back(&*source);
    }

    std::vector<ModelFile> copies;
    copies.reserve(requests.size());
    std::vector<std::filesystem::path> created_paths;
    created_paths.reserve(requests.size());
    for (std::size_t index = 0; index < requests.size(); ++index) {
        const ModelFile& source = *sources[index];
        const std::uint64_t new_id = m_next_id++;
        const auto stored_path = m_root / ("model-" + std::to_string(new_id) +
                                           source.stored_path.extension().string());
        std::error_code error;
        std::filesystem::copy_file(source.stored_path, stored_path,
                                   std::filesystem::copy_options::overwrite_existing, error);
        if (error) {
            for (const auto& created : created_paths) {
                std::error_code remove_error;
                std::filesystem::remove(created, remove_error);
            }
            return std::nullopt;
        }
        created_paths.push_back(stored_path);
        ModelFile copy = source;
        copy.id = new_id;
        copy.stored_path = stored_path;
        copy.client_name = "copy-of-" + copy.client_name;
        copy.transform = requests[index].transform;
        copies.push_back(std::move(copy));
    }

    record_history();
    m_models.insert(m_models.end(), copies.begin(), copies.end());
    return copies;
}

bool SessionStore::remove_model(std::uint64_t id)
{
    return remove_models({id});
}

bool SessionStore::remove_models(const std::vector<std::uint64_t>& ids)
{
    if (ids.empty())
        return false;

    std::lock_guard lock(m_mutex);
    std::vector<std::uint64_t> matched;
    matched.reserve(ids.size());
    for (const std::uint64_t id : ids) {
        const bool already_selected = std::find(matched.begin(), matched.end(), id) != matched.end();
        const bool exists = std::any_of(m_models.begin(), m_models.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (exists && !already_selected)
            matched.push_back(id);
    }
    if (matched.empty())
        return false;

    record_history();
    m_models.erase(std::remove_if(m_models.begin(), m_models.end(), [&](const ModelFile& model) {
        return std::find(matched.begin(), matched.end(), model.id) != matched.end();
    }), m_models.end());
    return true;
}

void SessionStore::reset_transforms()
{
    std::lock_guard lock(m_mutex);
    if (std::none_of(m_models.begin(), m_models.end(), [](const ModelFile& model) {
            return !model.transform.is_identity();
        }))
        return;
    record_history();
    for (ModelFile& model : m_models)
        model.transform = {};
}

void SessionStore::reset_transforms_for_plate(std::uint64_t plate_id)
{
    std::lock_guard lock(m_mutex);
    const auto plate = std::find_if(m_plates.begin(), m_plates.end(), [plate_id](const ModelPlate& candidate) {
        return candidate.id == plate_id;
    });
    if (plate == m_plates.end() || plate->settings.locked)
        return;
    if (std::none_of(m_models.begin(), m_models.end(), [plate_id](const ModelFile& model) {
            return model.plate_id == plate_id && !model.transform.is_identity();
        }))
        return;
    record_history();
    for (ModelFile& model : m_models) {
        if (model.plate_id == plate_id)
            model.transform = {};
    }
}

bool SessionStore::undo()
{
    std::lock_guard lock(m_mutex);
    if (m_undo.empty())
        return false;
    m_redo.push_back({m_models, m_plates, m_active_plate_id});
    m_models = std::move(m_undo.back().models);
    m_plates = std::move(m_undo.back().plates);
    m_active_plate_id = m_undo.back().active_plate_id;
    m_undo.pop_back();
    normalize_active_plate_locked();
    return true;
}

bool SessionStore::redo()
{
    std::lock_guard lock(m_mutex);
    if (m_redo.empty())
        return false;
    m_undo.push_back({m_models, m_plates, m_active_plate_id});
    m_models = std::move(m_redo.back().models);
    m_plates = std::move(m_redo.back().plates);
    m_active_plate_id = m_redo.back().active_plate_id;
    m_redo.pop_back();
    normalize_active_plate_locked();
    return true;
}

bool SessionStore::can_undo() const
{
    std::lock_guard lock(m_mutex);
    return !m_undo.empty();
}

bool SessionStore::can_redo() const
{
    std::lock_guard lock(m_mutex);
    return !m_redo.empty();
}

void SessionStore::clear()
{
    std::lock_guard lock(m_mutex);
    std::error_code error;
    std::filesystem::remove_all(m_root, error);
    m_models.clear();
    m_plates = {{default_plate_id, "Plate 1", {}}};
    m_active_plate_id = default_plate_id;
    m_next_plate_id = default_plate_id + 1;
    m_undo.clear();
    m_redo.clear();
    m_clipboard.clear();
    m_clipboard_cut = false;
}

std::string SessionStore::error_message(ImportError error)
{
    switch (error) {
    case ImportError::none: return {};
    case ImportError::unsupported_format:
        return "This file type is not supported. Choose a 3MF, STL, OBJ, AMF, STEP, PLY, DRC, GLTF, GLB or FBX model.";
    case ImportError::empty_file: return "The selected file is empty.";
    case ImportError::file_too_large: return "The selected file is larger than the 1 GiB upload limit.";
    case ImportError::unreadable_file: return "The uploaded file could not be read.";
    case ImportError::storage_unavailable: return "The server could not store the uploaded model.";
    }
    return "The model could not be imported.";
}

} // namespace orca::web
