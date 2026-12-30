#include "ProjectManifest.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <set>
#include <utility>

namespace orca::web {
namespace {

constexpr char legacy_magic[] = {'O', 'W', 'M', '1'};
constexpr char plate_magic[] = {'O', 'W', 'M', '2'};
constexpr char object_magic[] = {'O', 'W', 'M', '3'};
constexpr char bed_magic[] = {'O', 'W', 'M', '4'};
constexpr char lock_magic[] = {'O', 'W', 'M', '5'};
constexpr char sequence_magic[] = {'O', 'W', 'M', '6'};
constexpr char instance_magic[] = {'O', 'W', 'M', '7'};
constexpr char config_magic[] = {'O', 'W', 'M', '8'};
constexpr char profile_magic[] = {'O', 'W', 'M', '9'};
constexpr char primitive_magic[] = {'O', 'W', 'M', '1', '0'};
constexpr char brim_magic[] = {'O', 'W', 'M', '1', '1'};
constexpr char magic[] = {'O', 'W', 'M', '1', '2'};
constexpr std::size_t max_manifest_bytes = 512 * 1024;
constexpr std::size_t max_models = 256;
constexpr std::size_t max_plates = 64;
constexpr std::size_t max_objects_per_model = 256;
constexpr std::size_t max_total_objects = 4096;
constexpr std::size_t max_parts_per_object = 1024;
constexpr std::size_t max_total_parts = 8192;
constexpr std::size_t max_name_bytes = 255;
constexpr std::size_t max_media_bytes = 128;
constexpr std::size_t max_entry_bytes = 255;
constexpr std::size_t max_plate_name_bytes = 80;
constexpr std::size_t max_kind_bytes = 64;
constexpr std::size_t max_config_entries = 512;
constexpr std::size_t max_config_key_bytes = 128;
constexpr std::size_t max_config_value_bytes = 16 * 1024;
constexpr std::size_t max_layer_profile_values = 4096;
constexpr std::size_t max_primitive_dimensions = 3;

void append_u32(std::string& output, std::uint32_t value)
{
    for (unsigned int shift = 0; shift < 32; shift += 8)
        output.push_back(static_cast<char>((value >> shift) & 0xffU));
}

void append_u64(std::string& output, std::uint64_t value)
{
    for (unsigned int shift = 0; shift < 64; shift += 8)
        output.push_back(static_cast<char>((value >> shift) & 0xffU));
}

void append_double(std::string& output, double value)
{
    std::uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    append_u64(output, bits);
}

void append_block(std::string& output, std::string_view value)
{
    append_u32(output, static_cast<std::uint32_t>(value.size()));
    output.append(value);
}

void append_model_config(std::string& output, bool resolved, const NativeOverrideMap& config)
{
    output.push_back(resolved ? 1 : 0);
    append_u32(output, static_cast<std::uint32_t>(config.size()));
    for (const auto& [key, value] : config) {
        append_block(output, key);
        append_block(output, value);
    }
}

bool read_u32(std::string_view& input, std::uint32_t& value)
{
    if (input.size() < 4)
        return false;
    value = 0;
    for (unsigned int shift = 0; shift < 32; shift += 8)
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(input[shift / 8])) << shift;
    input.remove_prefix(4);
    return true;
}

bool read_u64(std::string_view& input, std::uint64_t& value)
{
    if (input.size() < 8)
        return false;
    value = 0;
    for (unsigned int shift = 0; shift < 64; shift += 8)
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(input[shift / 8])) << shift;
    input.remove_prefix(8);
    return true;
}

bool read_double(std::string_view& input, double& value)
{
    std::uint64_t bits = 0;
    if (!read_u64(input, bits))
        return false;
    std::memcpy(&value, &bits, sizeof(value));
    return std::isfinite(value);
}

bool read_block(std::string_view& input, std::size_t maximum, std::string_view& value)
{
    std::uint32_t size = 0;
    if (!read_u32(input, size) || size > maximum || input.size() < size)
        return false;
    value = input.substr(0, size);
    input.remove_prefix(size);
    return true;
}

bool read_bool(std::string_view& input, bool& value)
{
    if (input.empty() || (input.front() != 0 && input.front() != 1))
        return false;
    value = input.front() == 1;
    input.remove_prefix(1);
    return true;
}

bool read_u8(std::string_view& input, std::uint8_t& value)
{
    if (input.empty())
        return false;
    value = static_cast<std::uint8_t>(static_cast<unsigned char>(input.front()));
    input.remove_prefix(1);
    return true;
}

bool valid_config_key(std::string_view key)
{
    return !key.empty() && key.size() <= max_config_key_bytes &&
           std::all_of(key.begin(), key.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
           });
}

bool valid_model_config(bool resolved, const NativeOverrideMap& config)
{
    if (config.size() > max_config_entries || (!resolved && !config.empty()))
        return false;
    for (const auto& [key, value] : config) {
        if (!valid_config_key(key) || value.size() > max_config_value_bytes ||
            value.find('\0') != std::string::npos)
            return false;
    }
    return true;
}

bool read_model_config(std::string_view& input, bool& resolved, NativeOverrideMap& config)
{
    std::uint32_t count = 0;
    if (!read_bool(input, resolved) || !read_u32(input, count) || count > max_config_entries)
        return false;
    std::set<std::string, std::less<>> seen;
    config.clear();
    for (std::uint32_t index = 0; index < count; ++index) {
        std::string_view key;
        std::string_view value;
        if (!read_block(input, max_config_key_bytes, key) || !valid_config_key(key) ||
            !read_block(input, max_config_value_bytes, value) || value.find('\0') != std::string_view::npos ||
            !seen.emplace(key).second)
            return false;
        config.emplace(std::string(key), std::string(value));
    }
    return valid_model_config(resolved, config);
}

bool valid_layer_profile(bool resolved, const std::vector<double>& profile)
{
    if (profile.size() > max_layer_profile_values || profile.size() % 2 != 0 || profile.size() == 2 ||
        (!resolved && !profile.empty()))
        return false;
    double previous_z = -1.0;
    for (std::size_t index = 0; index < profile.size(); index += 2) {
        if (!std::isfinite(profile[index]) || !std::isfinite(profile[index + 1]) || profile[index] < 0.0 ||
            profile[index] > 1.0e6 || profile[index] < previous_z || profile[index + 1] <= 0.0 ||
            profile[index + 1] > 1.0e6)
            return false;
        previous_z = profile[index];
    }
    return profile.empty() || profile.front() == 0.0;
}

bool read_layer_profile(std::string_view& input, bool& resolved, std::vector<double>& profile)
{
    std::uint32_t count = 0;
    if (!read_bool(input, resolved) || !read_u32(input, count) || count > max_layer_profile_values)
        return false;
    profile.clear();
    profile.reserve(count);
    for (std::uint32_t index = 0; index < count; ++index) {
        double value = 0.0;
        if (!read_double(input, value))
            return false;
        profile.push_back(value);
    }
    return valid_layer_profile(resolved, profile);
}

void append_primitive(std::string& output, const ModelPartState& part)
{
    append_block(output, part.primitive_shape);
    append_u32(output, static_cast<std::uint32_t>(part.primitive_size.size()));
    for (const double value : part.primitive_size)
        append_double(output, value);
    for (const double value : part.primitive_offset)
        append_double(output, value);
    for (const double value : part.primitive_rotation)
        append_double(output, value);
}

bool read_primitive(std::string_view& input, ModelPartState& part)
{
    std::string_view shape;
    std::uint32_t dimensions = 0;
    if (!read_block(input, max_kind_bytes, shape) ||
        !read_u32(input, dimensions) || dimensions > max_primitive_dimensions)
        return false;
    part.primitive_shape = std::string(shape);
    part.primitive_size.clear();
    part.primitive_size.reserve(dimensions);
    for (std::uint32_t index = 0; index < dimensions; ++index) {
        double value = 0.0;
        if (!read_double(input, value))
            return false;
        part.primitive_size.push_back(value);
    }
    for (double& value : part.primitive_offset)
        if (!read_double(input, value))
            return false;
    for (double& value : part.primitive_rotation)
        if (!read_double(input, value))
            return false;
    return valid_model_primitive(part.primitive_shape, part.primitive_size,
                                 part.primitive_offset, part.primitive_rotation);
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

bool valid_transform(const ModelTransform& transform)
{
    constexpr double limit = 10000.0;
    return std::isfinite(transform.x_mm) && std::isfinite(transform.y_mm) && std::isfinite(transform.z_mm) &&
           transform.x_mm >= -limit && transform.x_mm <= limit &&
           transform.y_mm >= -limit && transform.y_mm <= limit &&
           transform.z_mm >= -limit && transform.z_mm <= limit &&
           transform.rotation_x_degrees >= -3600.0 && transform.rotation_x_degrees <= 3600.0 &&
           transform.rotation_y_degrees >= -3600.0 && transform.rotation_y_degrees <= 3600.0 &&
           transform.rotation_z_degrees >= -3600.0 && transform.rotation_z_degrees <= 3600.0 &&
           transform.scale > 0.0 && transform.scale <= 1000.0;
}

bool valid_kind(std::string_view kind)
{
    return !kind.empty() && kind.size() <= max_kind_bytes &&
           std::all_of(kind.begin(), kind.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
           });
}

bool valid_structure_name(std::string_view name)
{
    return !name.empty() && name.size() <= max_name_bytes &&
           std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

bool valid_objects(const std::vector<ModelObjectState>& objects, std::size_t& total_objects,
                   std::size_t& total_parts)
{
    if (objects.size() > max_objects_per_model || total_objects > max_total_objects - objects.size())
        return false;
    total_objects += objects.size();
    for (const ModelObjectState& object : objects) {
        if (!valid_structure_name(object.name) || object.instance_count > 65535 || object.instances.size() > 65535 ||
            (!object.instances.empty() && object.instances.size() != object.instance_count) ||
            !std::all_of(object.instances.begin(), object.instances.end(), valid_model_instance_arrangement) ||
            object.parts.size() > max_parts_per_object || total_parts > max_total_parts - object.parts.size() ||
            !valid_model_config(object.config_resolved, object.config) ||
            !valid_layer_profile(object.layer_profile_resolved, object.layer_height_profile) ||
            object.brim_ears.size() > max_model_brim_ears ||
            !std::all_of(object.brim_ears.begin(), object.brim_ears.end(), valid_model_brim_ear))
            return false;
        total_parts += object.parts.size();
        bool primitive_seen = false;
        for (const ModelPartState& part : object.parts) {
            if (!valid_structure_name(part.name) || !valid_kind(part.kind) ||
                !valid_model_primitive(part.primitive_shape, part.primitive_size, part.primitive_offset,
                                       part.primitive_rotation) ||
                (part.primitive_shape.empty() && primitive_seen) ||
                !valid_model_config(part.config_resolved, part.config))
                return false;
            primitive_seen = primitive_seen || !part.primitive_shape.empty();
        }
    }
    return true;
}

} // namespace

std::string serialize_web_project_manifest(const WebProjectManifest& manifest)
{
    if (manifest.models.empty() || manifest.models.size() > max_models)
        return {};
    const std::vector<WebProjectPlateRecord> default_plates{{"Plate 1", {}}};
    const std::vector<WebProjectPlateRecord>& plates = manifest.plates.empty() ? default_plates : manifest.plates;
    if (plates.empty() || plates.size() > max_plates || manifest.active_plate_index >= plates.size())
        return {};
    std::string output(magic, sizeof(magic));
    append_u32(output, static_cast<std::uint32_t>(manifest.models.size()));
    append_u32(output, static_cast<std::uint32_t>(plates.size()));
    append_u32(output, manifest.active_plate_index);
    std::set<std::string, std::less<>> entries;
    std::uint64_t total_bytes = 0;
    std::size_t total_objects = 0;
    std::size_t total_parts = 0;
    for (const WebProjectModelRecord& model : manifest.models) {
        if (model.client_name.empty() || model.client_name.size() > max_name_bytes ||
            model.media_type.size() > max_media_bytes || model.source_entry.empty() ||
            model.source_entry.size() > max_entry_bytes || model.bytes == 0 ||
            model.bytes > max_web_project_source_bytes || !valid_transform(model.transform) ||
            model.plate_index >= plates.size() ||
            !entries.emplace(model.source_entry).second ||
            total_bytes > max_web_project_source_bytes - model.bytes ||
            !valid_objects(model.objects, total_objects, total_parts))
            return {};
        total_bytes += model.bytes;
        append_block(output, model.client_name);
        append_block(output, model.media_type);
        append_block(output, model.source_entry);
        append_u64(output, model.bytes);
        append_double(output, model.transform.x_mm);
        append_double(output, model.transform.y_mm);
        append_double(output, model.transform.z_mm);
        append_double(output, model.transform.rotation_x_degrees);
        append_double(output, model.transform.rotation_y_degrees);
        append_double(output, model.transform.rotation_z_degrees);
        append_double(output, model.transform.scale);
        output.push_back(model.transform.mirror_x ? 1 : 0);
        output.push_back(model.transform.mirror_y ? 1 : 0);
        output.push_back(model.transform.mirror_z ? 1 : 0);
        append_u32(output, model.plate_index);
        append_u32(output, static_cast<std::uint32_t>(model.objects.size()));
        for (const ModelObjectState& object : model.objects) {
            append_block(output, object.name);
            append_u32(output, object.instance_count);
            output.push_back(object.visible ? 1 : 0);
            output.push_back(object.printable ? 1 : 0);
            append_u32(output, static_cast<std::uint32_t>(object.parts.size()));
            for (const ModelPartState& part : object.parts) {
                append_block(output, part.name);
                append_block(output, part.kind);
                output.push_back(part.visible ? 1 : 0);
                append_model_config(output, part.config_resolved, part.config);
                append_primitive(output, part);
            }
            append_u32(output, static_cast<std::uint32_t>(object.instances.size()));
            for (const ModelInstanceState& instance : object.instances) {
                output.push_back(instance.visible ? 1 : 0);
                output.push_back(instance.printable ? 1 : 0);
                append_double(output, instance.arrange_offset_x_mm);
                append_double(output, instance.arrange_offset_y_mm);
                append_double(output, instance.arrange_rotation_z_degrees);
            }
            append_model_config(output, object.config_resolved, object.config);
            output.push_back(object.layer_profile_resolved ? 1 : 0);
            append_u32(output, static_cast<std::uint32_t>(object.layer_height_profile.size()));
            for (const double value : object.layer_height_profile)
                append_double(output, value);
            output.push_back(object.brim_ears_resolved || !object.brim_ears.empty() ? 1 : 0);
            append_u32(output, static_cast<std::uint32_t>(object.brim_ears.size()));
            for (const ModelBrimEarState& ear : object.brim_ears) {
                for (const double value : ear.position)
                    append_double(output, value);
                append_double(output, ear.radius);
            }
        }
        if (output.size() > max_manifest_bytes)
            return {};
    }
    for (const WebProjectPlateRecord& plate : plates) {
        if (plate.name.empty() || plate.name.size() > max_plate_name_bytes || !valid_plate_settings(plate.settings))
            return {};
        for (const unsigned char c : plate.name) {
            if (c < 0x20 || c == 0x7f)
                return {};
        }
        append_block(output, plate.name);
        output.push_back(static_cast<char>(plate.settings.bed_type));
        output.push_back(static_cast<char>(plate.settings.print_sequence));
        output.push_back(static_cast<char>(plate.settings.spiral_mode));
        output.push_back(plate.settings.locked ? 1 : 0);
        output.push_back(plate.settings.skirt_start_angle ? 1 : 0);
        if (plate.settings.skirt_start_angle)
            append_double(output, *plate.settings.skirt_start_angle);
        append_u32(output, static_cast<std::uint32_t>(plate.settings.first_layer_print_sequence.size()));
        for (const std::uint32_t filament : plate.settings.first_layer_print_sequence)
            append_u32(output, filament);
        append_u32(output, static_cast<std::uint32_t>(plate.settings.other_layer_print_sequences.size()));
        for (const PlateLayerSequence& range : plate.settings.other_layer_print_sequences) {
            append_u32(output, range.from_layer);
            output.push_back(range.to_layer ? 1 : 0);
            if (range.to_layer)
                append_u32(output, *range.to_layer);
            append_u32(output, static_cast<std::uint32_t>(range.order.size()));
            for (const std::uint32_t filament : range.order)
                append_u32(output, filament);
        }
        if (output.size() > max_manifest_bytes)
            return {};
    }
    return output;
}

bool parse_web_project_manifest(std::string_view bytes, WebProjectManifest& manifest, std::string& error)
{
    manifest.models.clear();
    manifest.plates.clear();
    manifest.active_plate_index = 0;
    if (bytes.size() < sizeof(legacy_magic) || bytes.size() > max_manifest_bytes) {
        error = "The web project manifest is invalid or too large.";
        return false;
    }
    const bool current = bytes.size() >= sizeof(magic) &&
                         bytes.substr(0, sizeof(magic)) == std::string_view(magic, sizeof(magic));
    const bool legacy_v11 = bytes.size() >= sizeof(brim_magic) &&
                            bytes.substr(0, sizeof(brim_magic)) == std::string_view(brim_magic, sizeof(brim_magic));
    const bool legacy_v10 = bytes.substr(0, sizeof(primitive_magic)) ==
                            std::string_view(primitive_magic, sizeof(primitive_magic));
    const bool legacy_v1 = !current && !legacy_v11 && !legacy_v10 && bytes.substr(0, sizeof(legacy_magic)) ==
                           std::string_view(legacy_magic, sizeof(legacy_magic));
    const bool legacy_v2 = bytes.substr(0, sizeof(plate_magic)) ==
                           std::string_view(plate_magic, sizeof(plate_magic));
    const bool legacy_v3 = bytes.substr(0, sizeof(object_magic)) ==
                           std::string_view(object_magic, sizeof(object_magic));
    const bool legacy_v4 = bytes.substr(0, sizeof(bed_magic)) ==
                           std::string_view(bed_magic, sizeof(bed_magic));
    const bool legacy_v5 = bytes.substr(0, sizeof(lock_magic)) ==
                           std::string_view(lock_magic, sizeof(lock_magic));
    const bool legacy_v6 = bytes.substr(0, sizeof(sequence_magic)) ==
                           std::string_view(sequence_magic, sizeof(sequence_magic));
    const bool legacy_v7 = bytes.substr(0, sizeof(instance_magic)) ==
                           std::string_view(instance_magic, sizeof(instance_magic));
    const bool legacy_v8 = bytes.substr(0, sizeof(config_magic)) ==
                           std::string_view(config_magic, sizeof(config_magic));
    const bool legacy_v9 = bytes.substr(0, sizeof(profile_magic)) ==
                           std::string_view(profile_magic, sizeof(profile_magic));
    if (!legacy_v1 && !legacy_v2 && !legacy_v3 && !legacy_v4 && !legacy_v5 && !legacy_v6 && !legacy_v7 &&
        !legacy_v8 && !legacy_v9 && !legacy_v10 && !legacy_v11 && !current) {
        error = "The web project manifest is invalid or too large.";
        return false;
    }
    bytes.remove_prefix(current || legacy_v11 || legacy_v10 ? sizeof(magic) : sizeof(legacy_magic));
    std::uint32_t count = 0;
    if (!read_u32(bytes, count) || count == 0 || count > max_models) {
        error = "The web project manifest has an invalid model count.";
        return false;
    }
    std::uint32_t plate_count = 1;
    manifest.active_plate_index = 0;
    if ((legacy_v2 || legacy_v3 || legacy_v4 || legacy_v5 || legacy_v6 || legacy_v7 || legacy_v8 || legacy_v9 ||
         legacy_v10 || legacy_v11 || current) &&
        (!read_u32(bytes, plate_count) || plate_count == 0 || plate_count > max_plates ||
         !read_u32(bytes, manifest.active_plate_index) || manifest.active_plate_index >= plate_count)) {
        error = "The web project manifest has an invalid plate list.";
        return false;
    }
    std::set<std::string, std::less<>> entries;
    std::uint64_t total_bytes = 0;
    std::size_t total_objects = 0;
    std::size_t total_parts = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        std::string_view name;
        std::string_view media;
        std::string_view entry;
        WebProjectModelRecord model;
        if (!read_block(bytes, max_name_bytes, name) || name.empty() ||
            !read_block(bytes, max_media_bytes, media) || !read_block(bytes, max_entry_bytes, entry) || entry.empty() ||
            !read_u64(bytes, model.bytes) || model.bytes == 0 ||
            model.bytes > max_web_project_source_bytes || total_bytes > max_web_project_source_bytes - model.bytes) {
            error = "A model record in the web project manifest is invalid.";
            return false;
        }
        total_bytes += model.bytes;
        if (!read_double(bytes, model.transform.x_mm) || !read_double(bytes, model.transform.y_mm) ||
            !read_double(bytes, model.transform.z_mm) || !read_double(bytes, model.transform.rotation_x_degrees) ||
            !read_double(bytes, model.transform.rotation_y_degrees) ||
            !read_double(bytes, model.transform.rotation_z_degrees) || !read_double(bytes, model.transform.scale) ||
            !read_bool(bytes, model.transform.mirror_x) || !read_bool(bytes, model.transform.mirror_y) ||
            !read_bool(bytes, model.transform.mirror_z) || !valid_transform(model.transform) ||
            ((legacy_v2 || legacy_v3 || legacy_v4 || legacy_v5 || legacy_v6 || legacy_v7 || legacy_v8 || legacy_v9 ||
              legacy_v10 || legacy_v11 || current) &&
             (!read_u32(bytes, model.plate_index) || model.plate_index >= plate_count))) {
            error = "A transform in the web project manifest is invalid.";
            return false;
        }
        if (legacy_v3 || legacy_v4 || legacy_v5 || legacy_v6 || legacy_v7 || legacy_v8 || legacy_v9 || legacy_v10 ||
            legacy_v11 || current) {
            std::uint32_t object_count = 0;
            if (!read_u32(bytes, object_count) || object_count > max_objects_per_model ||
                total_objects > max_total_objects - object_count) {
                error = "A model structure in the web project manifest is invalid or too large.";
                return false;
            }
            total_objects += object_count;
            model.objects.reserve(object_count);
            for (std::uint32_t object_index = 0; object_index < object_count; ++object_index) {
                std::string_view object_name;
                ModelObjectState object;
                std::uint32_t part_count = 0;
                if (!read_block(bytes, max_name_bytes, object_name) || !valid_structure_name(object_name) ||
                    !read_u32(bytes, object.instance_count) || object.instance_count > 65535 ||
                    !read_bool(bytes, object.visible) || !read_bool(bytes, object.printable) ||
                    !read_u32(bytes, part_count) || part_count > max_parts_per_object ||
                    total_parts > max_total_parts - part_count) {
                    error = "An object record in the web project manifest is invalid.";
                    return false;
                }
                total_parts += part_count;
                object.name = std::string(object_name);
                object.parts.reserve(part_count);
                for (std::uint32_t part_index = 0; part_index < part_count; ++part_index) {
                    std::string_view part_name;
                    std::string_view kind;
                    ModelPartState part;
                    if (!read_block(bytes, max_name_bytes, part_name) || !valid_structure_name(part_name) ||
                        !read_block(bytes, max_kind_bytes, kind) || !valid_kind(kind) ||
                        !read_bool(bytes, part.visible)) {
                        error = "A part record in the web project manifest is invalid.";
                        return false;
                    }
                    part.name = std::string(part_name);
                    part.kind = std::string(kind);
                    if ((legacy_v8 || legacy_v9 || legacy_v10 || legacy_v11 || current) &&
                        !read_model_config(bytes, part.config_resolved, part.config)) {
                        error = "A part configuration in the web project manifest is invalid.";
                        return false;
                    }
                    if ((legacy_v10 || legacy_v11 || current) && !read_primitive(bytes, part)) {
                        error = "A primitive part in the web project manifest is invalid.";
                        return false;
                    }
                    object.parts.push_back(std::move(part));
                }
                if (legacy_v7 || legacy_v8 || legacy_v9 || legacy_v10 || legacy_v11 || current) {
                    std::uint32_t instance_count = 0;
                    if (!read_u32(bytes, instance_count) || instance_count > 65535 ||
                        (instance_count != 0 && instance_count != object.instance_count)) {
                        error = "An instance record in the web project manifest is invalid.";
                        return false;
                    }
                    object.instances.reserve(instance_count);
                    for (std::uint32_t instance_index = 0; instance_index < instance_count; ++instance_index) {
                        ModelInstanceState instance;
                        if (!read_bool(bytes, instance.visible) || !read_bool(bytes, instance.printable)) {
                            error = "An instance record in the web project manifest is invalid.";
                            return false;
                        }
                        if (current && (!read_double(bytes, instance.arrange_offset_x_mm) ||
                                        !read_double(bytes, instance.arrange_offset_y_mm) ||
                                        !read_double(bytes, instance.arrange_rotation_z_degrees) ||
                                        !valid_model_instance_arrangement(instance))) {
                            error = "An instance arrangement in the web project manifest is invalid.";
                            return false;
                        }
                        object.instances.push_back(instance);
                    }
                }
                if ((legacy_v8 || legacy_v9 || legacy_v10 || legacy_v11 || current) &&
                    !read_model_config(bytes, object.config_resolved, object.config)) {
                    error = "An object configuration in the web project manifest is invalid.";
                    return false;
                }
                if ((legacy_v9 || legacy_v10 || legacy_v11 || current) &&
                    !read_layer_profile(bytes, object.layer_profile_resolved, object.layer_height_profile)) {
                    error = "An object layer profile in the web project manifest is invalid.";
                    return false;
                }
                if (legacy_v11 || current) {
                    std::uint32_t ear_count = 0;
                    if (!read_bool(bytes, object.brim_ears_resolved) || !read_u32(bytes, ear_count) ||
                        ear_count > max_model_brim_ears) {
                        error = "A brim ear list in the web project manifest is invalid.";
                        return false;
                    }
                    object.brim_ears.reserve(ear_count);
                    for (std::uint32_t ear_index = 0; ear_index < ear_count; ++ear_index) {
                        ModelBrimEarState ear;
                        if (!read_double(bytes, ear.position[0]) || !read_double(bytes, ear.position[1]) ||
                            !read_double(bytes, ear.position[2]) || !read_double(bytes, ear.radius) ||
                            !valid_model_brim_ear(ear)) {
                            error = "A brim ear in the web project manifest is invalid.";
                            return false;
                        }
                        object.brim_ears.push_back(ear);
                    }
                    object.brim_ears_resolved = object.brim_ears_resolved || !object.brim_ears.empty();
                }
                if (object.instances.empty() && object.instance_count > 0)
                    object.instances.assign(object.instance_count, {object.visible, object.printable});
                model.objects.push_back(std::move(object));
            }
        }
        model.client_name = std::string(name);
        model.media_type = std::string(media);
        model.source_entry = std::string(entry);
        if (!entries.emplace(model.source_entry).second) {
            error = "The web project manifest repeats a source entry.";
            return false;
        }
        manifest.models.push_back(std::move(model));
    }
    manifest.plates.clear();
    if (legacy_v1) {
        manifest.plates.push_back({"Plate 1", {}});
    } else {
        manifest.plates.reserve(plate_count);
        for (std::uint32_t index = 0; index < plate_count; ++index) {
            std::string_view name;
            if (!read_block(bytes, max_plate_name_bytes, name) || name.empty()) {
                error = "A plate name in the web project manifest is invalid.";
                return false;
            }
            for (const unsigned char c : name) {
                if (c < 0x20 || c == 0x7f) {
                    error = "A plate name in the web project manifest is invalid.";
                    return false;
                }
            }
            WebProjectPlateRecord plate{std::string(name), {}};
            if (legacy_v4 || legacy_v5 || legacy_v6 || legacy_v7 || legacy_v8 || legacy_v9 || legacy_v10 || legacy_v11 ||
                current) {
                std::uint8_t bed_type = 0;
                std::uint8_t print_sequence = 0;
                std::uint8_t spiral_mode = 0;
                if (!read_u8(bytes, bed_type) || !read_u8(bytes, print_sequence) ||
                    !read_u8(bytes, spiral_mode)) {
                    error = "The build plate settings in the web project manifest are invalid.";
                    return false;
                }
                plate.settings.bed_type = static_cast<PlateBedType>(bed_type);
                plate.settings.print_sequence = static_cast<PlatePrintSequence>(print_sequence);
                plate.settings.spiral_mode = static_cast<PlateSpiralMode>(spiral_mode);
                if (legacy_v5 || legacy_v6 || legacy_v7 || legacy_v8 || legacy_v9 || legacy_v10 || legacy_v11 ||
                    current) {
                    if (!read_bool(bytes, plate.settings.locked)) {
                        error = "The build plate settings in the web project manifest are invalid.";
                        return false;
                    }
                    bool has_skirt_angle = false;
                    if (!read_bool(bytes, has_skirt_angle)) {
                        error = "The build plate settings in the web project manifest are invalid.";
                        return false;
                    }
                    if (has_skirt_angle) {
                        double angle = 0.0;
                        if (!read_double(bytes, angle)) {
                            error = "The build plate settings in the web project manifest are invalid.";
                            return false;
                        }
                        plate.settings.skirt_start_angle = angle;
                    }
                    std::uint32_t filament_count = 0;
                    if (!read_u32(bytes, filament_count) || filament_count > 64) {
                        error = "The build plate settings in the web project manifest are invalid.";
                        return false;
                    }
                    plate.settings.first_layer_print_sequence.reserve(filament_count);
                    for (std::uint32_t filament_index = 0; filament_index < filament_count; ++filament_index) {
                        std::uint32_t filament = 0;
                        if (!read_u32(bytes, filament) || filament == 0 || filament > 64) {
                            error = "The build plate settings in the web project manifest are invalid.";
                            return false;
                        }
                        plate.settings.first_layer_print_sequence.push_back(filament);
                    }
                    if (legacy_v6 || legacy_v7 || legacy_v8 || legacy_v9 || legacy_v10 || legacy_v11 || current) {
                        std::uint32_t range_count = 0;
                        if (!read_u32(bytes, range_count) || range_count > 64) {
                            error = "The build plate settings in the web project manifest are invalid.";
                            return false;
                        }
                        plate.settings.other_layer_print_sequences.reserve(range_count);
                        for (std::uint32_t range_index = 0; range_index < range_count; ++range_index) {
                            PlateLayerSequence range;
                            bool has_to = false;
                            std::uint32_t order_count = 0;
                            if (!read_u32(bytes, range.from_layer) || !read_bool(bytes, has_to)) {
                                error = "The build plate settings in the web project manifest are invalid.";
                                return false;
                            }
                            if (has_to) {
                                std::uint32_t to = 0;
                                if (!read_u32(bytes, to)) {
                                    error = "The build plate settings in the web project manifest are invalid.";
                                    return false;
                                }
                                range.to_layer = to;
                            }
                            if (!read_u32(bytes, order_count) || order_count == 0 || order_count > 64) {
                                error = "The build plate settings in the web project manifest are invalid.";
                                return false;
                            }
                            range.order.reserve(order_count);
                            for (std::uint32_t order_index = 0; order_index < order_count; ++order_index) {
                                std::uint32_t filament = 0;
                                if (!read_u32(bytes, filament) || filament == 0 || filament > 64) {
                                    error = "The build plate settings in the web project manifest are invalid.";
                                    return false;
                                }
                                range.order.push_back(filament);
                            }
                            plate.settings.other_layer_print_sequences.push_back(std::move(range));
                        }
                    }
                }
                if (!valid_plate_settings(plate.settings)) {
                    error = "The build plate settings in the web project manifest are invalid.";
                    return false;
                }
            }
            manifest.plates.push_back(std::move(plate));
        }
    }
    if (!bytes.empty()) {
        error = "The web project manifest contains trailing data.";
        return false;
    }
    return true;
}

} // namespace orca::web
