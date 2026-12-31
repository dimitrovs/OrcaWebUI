#include "TextEmbossInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Emboss.hpp>
#include <libslic3r/EmbossShape.hpp>
#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/TextConfiguration.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <boost/nowide/convert.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#ifndef ORCA_WEBGUI_FONT_DIR
#define ORCA_WEBGUI_FONT_DIR ""
#endif

namespace orca::web {

namespace {

struct FontDefinition
{
    std::string_view id;
    std::string_view label;
    std::string_view filename;
    std::string_view family;
};

constexpr std::array<FontDefinition, 6> font_definitions{{
    {"sarabun-medium", "Sarabun Medium", "Sarabun-Medium.ttf", "Sarabun"},
    {"sarabun-semibold", "Sarabun SemiBold", "Sarabun-SemiBold.ttf", "Sarabun"},
    {"nanum-gothic", "Nanum Gothic", "NanumGothic-Regular.ttf", "NanumGothic"},
    {"nanum-gothic-bold", "Nanum Gothic Bold", "NanumGothic-Bold.ttf", "NanumGothic"},
    {"harmonyos-sc", "HarmonyOS Sans SC", "HarmonyOS_Sans_SC_Regular.ttf", "HarmonyOS Sans SC"},
    {"harmonyos-sc-bold", "HarmonyOS Sans SC Bold", "HarmonyOS_Sans_SC_Bold.ttf", "HarmonyOS Sans SC"},
}};

const FontDefinition* find_font(std::string_view id)
{
    const auto found = std::find_if(font_definitions.begin(), font_definitions.end(),
                                    [id](const FontDefinition& font) { return font.id == id; });
    return found == font_definitions.end() ? nullptr : &*found;
}

std::filesystem::path font_directory()
{
    if (const char* override_path = std::getenv("ORCA_WEB_FONT_DIR"); override_path != nullptr && *override_path != '\0')
        return override_path;
    return ORCA_WEBGUI_FONT_DIR;
}

TextEmbossResult failure(std::string message)
{
    TextEmbossResult result;
    result.error = std::move(message);
    return result;
}

bool normalize_text(const std::string& input, std::string& output, std::string& error)
{
    output.clear();
    output.reserve(std::min<std::size_t>(input.size(), 512));
    for (std::size_t index = 0; index < input.size(); ++index) {
        const unsigned char value = static_cast<unsigned char>(input[index]);
        if (value == 0) {
            error = "Embossed text contains a null byte.";
            return false;
        }
        if (value == '\r') {
            if (index + 1 < input.size() && input[index + 1] == '\n')
                ++index;
            output.push_back('\n');
            continue;
        }
        if (value == '\t') {
            output.push_back(' ');
            continue;
        }
        if (value < 0x20 && value != '\n') {
            error = "Embossed text contains an unsupported control character.";
            return false;
        }
        output.push_back(static_cast<char>(value));
    }
    const auto not_space = [](unsigned char value) { return !std::isspace(value); };
    const auto first = std::find_if(output.begin(), output.end(), not_space);
    const auto last = std::find_if(output.rbegin(), output.rend(), not_space).base();
    output = first < last ? std::string(first, last) : std::string{};
    if (output.empty()) {
        error = "Enter text to emboss.";
        return false;
    }
    if (output.size() > 1024)
        output.resize(1024);
    while (!output.empty() && (static_cast<unsigned char>(output.back()) & 0xC0) == 0x80)
        output.pop_back();
    if (output.empty()) {
        error = "The embossed text is too long.";
        return false;
    }
    return true;
}

std::string display_name(const std::string& text)
{
    std::string result;
    result.reserve(std::min<std::size_t>(text.size(), 120));
    bool space = false;
    for (const unsigned char value : text) {
        if (value == '\n' || value == ' ' || value == '\t' || value < 0x20) {
            space = !result.empty();
            continue;
        }
        if (space && result.size() < 119) {
            result.push_back(' ');
            space = false;
        }
        if (result.size() >= 120)
            break;
        result.push_back(static_cast<char>(value));
    }
    while (!result.empty() && (static_cast<unsigned char>(result.back()) & 0xC0) == 0x80)
        result.pop_back();
    while (!result.empty() && result.back() == ' ')
        result.pop_back();
    return result.empty() ? "Embossed text" : result;
}

std::string file_name(const std::string& text)
{
    std::string slug;
    bool separator = false;
    for (const unsigned char value : text) {
        const bool alphanumeric = (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                                  (value >= '0' && value <= '9');
        if (alphanumeric) {
            if (separator && !slug.empty())
                slug.push_back('-');
            separator = false;
            slug.push_back(static_cast<char>(value));
            if (slug.size() >= 48)
                break;
        } else {
            separator = true;
        }
    }
    while (!slug.empty() && slug.back() == '-')
        slug.pop_back();
    return (slug.empty() ? "embossed-text" : slug) + ".3mf";
}

std::string clean_prefix(std::string prefix)
{
    prefix.erase(std::remove_if(prefix.begin(), prefix.end(), [](unsigned char value) {
                     return !((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                              (value >= '0' && value <= '9') || value == '-' || value == '_');
                 }),
                 prefix.end());
    if (prefix.size() > 64)
        prefix.resize(64);
    return prefix.empty() ? "text" : prefix;
}

} // namespace

bool TextEmbossJob::available()
{
    return true;
}

std::vector<TextEmbossFont> TextEmbossJob::fonts()
{
    std::vector<TextEmbossFont> result;
    const std::filesystem::path directory = font_directory();
    std::error_code error;
    if (directory.empty() || !std::filesystem::is_directory(directory, error) || error)
        return result;
    result.reserve(font_definitions.size());
    for (const FontDefinition& font : font_definitions) {
        error.clear();
        if (std::filesystem::is_regular_file(directory / std::string(font.filename), error) && !error)
            result.push_back({std::string(font.id), std::string(font.label)});
    }
    return result;
}

namespace detail {

TextEmbossResult generate_text_model(const TextEmbossRequest& request,
                                     const std::optional<ModelFile>& target_model,
                                     const std::filesystem::path& output_directory,
                                     const std::string& output_prefix,
                                     const std::atomic_bool& canceled)
{
    std::string text;
    std::string error;
    if (!normalize_text(request.text, text, error))
        return failure(std::move(error));
    const FontDefinition* font_definition = find_font(request.font_id);
    if (font_definition == nullptr)
        return failure("Select an available emboss font.");
    if (!std::isfinite(request.height_mm) || request.height_mm < 0.5 || request.height_mm > 500.0)
        return failure("Text height must be between 0.5 and 500 mm.");
    if (!std::isfinite(request.depth_mm) || request.depth_mm < 0.1 || request.depth_mm > 50.0)
        return failure("Text depth must be between 0.1 and 50 mm.");
    if (!std::isfinite(request.rotation_z_degrees) || std::abs(request.rotation_z_degrees) > 3600.0)
        return failure("Text rotation must be a finite angle.");
    if (!std::isfinite(request.place_x_mm) || !std::isfinite(request.place_y_mm) ||
        std::abs(request.place_x_mm) > 1.0e6 || std::abs(request.place_y_mm) > 1.0e6)
        return failure("The text placement is outside the supported build area.");
    if (request.placement != TextEmbossPlacement::bed &&
        request.placement != TextEmbossPlacement::raised_surface &&
        request.placement != TextEmbossPlacement::engraved_surface)
        return failure("The selected text placement mode is invalid.");
    const bool surface_placement = request.placement != TextEmbossPlacement::bed;
    if (surface_placement) {
        if (!target_model || target_model->id != request.model_id)
            return failure("The selected model is no longer available for surface embossing.");
        const auto finite_surface_value = [](double value) {
            return std::isfinite(value) && std::abs(value) <= 1.0e6;
        };
        if (!std::all_of(request.surface_position.begin(), request.surface_position.end(), finite_surface_value) ||
            !std::all_of(request.surface_normal.begin(), request.surface_normal.end(), finite_surface_value))
            return failure("The selected emboss surface is invalid.");
        const double normal_length_squared =
            request.surface_normal[0] * request.surface_normal[0] +
            request.surface_normal[1] * request.surface_normal[1] +
            request.surface_normal[2] * request.surface_normal[2];
        if (!std::isfinite(normal_length_squared) || normal_length_squared < 1.0e-8)
            return failure("The selected face has no usable surface normal.");
    }

    const std::filesystem::path font_root = font_directory();
    const std::filesystem::path font_path = font_root / std::string(font_definition->filename);
    std::error_code file_error;
    if (font_root.empty() || !std::filesystem::is_regular_file(font_path, file_error) || file_error)
        return failure("The selected emboss font is unavailable in this build.");

    std::unique_ptr<Slic3r::Emboss::FontFile> font_file =
        Slic3r::Emboss::create_font_file(font_path.string().c_str());
    if (!font_file)
        return failure("OrcaSlicer could not read the selected emboss font.");
    Slic3r::Emboss::FontFileWithCache font(std::move(font_file));

    Slic3r::FontProp prop(static_cast<float>(request.height_mm));
    prop.align = {Slic3r::FontProp::HorizontalAlign::center, Slic3r::FontProp::VerticalAlign::center};
    prop.family = std::string(font_definition->family);
    prop.face_name = std::string(font_definition->label);
    Slic3r::EmbossStyle style{std::string(font_definition->label), font_path.string(),
                              Slic3r::EmbossStyle::Type::file_path, prop};
    Slic3r::TextConfiguration text_configuration{std::move(style), text};

    Slic3r::EmbossShape shape;
    shape.projection.depth = request.depth_mm;
    shape.scale = Slic3r::Emboss::get_text_shape_scale(prop, *font.font_file);
    const std::wstring wide_text = boost::nowide::widen(text.c_str());
    const auto was_canceled = [&canceled]() { return canceled.load(std::memory_order_acquire); };
    shape.shapes_with_ids = Slic3r::Emboss::text2vshapes(font, wide_text, prop, was_canceled);
    if (was_canceled())
        return failure("Text emboss generation was canceled.");
    if (shape.shapes_with_ids.empty())
        return failure("The selected font contains no outlines for that text.");

    const Slic3r::ExPolygons polygons =
        Slic3r::union_with_delta(shape, Slic3r::Emboss::UNION_DELTA, Slic3r::Emboss::UNION_MAX_ITERATIN);
    if (was_canceled())
        return failure("Text emboss generation was canceled.");
    if (polygons.empty())
        return failure("The selected text produced no printable outlines.");

    auto projection_z = std::make_unique<Slic3r::Emboss::ProjectZ>(
        request.depth_mm / shape.scale);
    const double projection_offset = request.placement == TextEmbossPlacement::engraved_surface
                                         ? 0.015 - request.depth_mm
                                         : -0.015;
    const Slic3r::Transform3d projection_transform =
        Eigen::Translation<double, 3>(0.0, 0.0, projection_offset) * Eigen::Scaling(shape.scale);
    const Slic3r::Emboss::ProjectTransform projection(std::move(projection_z), projection_transform);
    indexed_triangle_set mesh_data = Slic3r::Emboss::polygons2model(polygons, projection);
    if (was_canceled()) {
        mesh_data.clear();
        return failure("Text emboss generation was canceled.");
    }
    if (mesh_data.empty())
        return failure("The selected text produced an empty mesh.");
    constexpr std::size_t max_text_triangles = 2000000;
    if (mesh_data.indices.size() > max_text_triangles)
        return failure("The selected text is too complex to create as one object.");

    TextEmbossResult result;
    Slic3r::Model model;
    const std::string volume_name = display_name(text);
    if (!surface_placement) {
        Slic3r::ModelObject* object = model.add_object();
        object->name = volume_name;
        object->config.set_key_value("extruder", new Slic3r::ConfigOptionInt(1));
        Slic3r::ModelInstance* instance = object->add_instance();
        Slic3r::ModelVolume* volume = object->add_volume(Slic3r::TriangleMesh(std::move(mesh_data)));
        volume->name = volume_name;
        volume->config.set_key_value("extruder", new Slic3r::ConfigOptionInt(1));
        volume->source.is_from_builtin_objects = true;
        volume->emboss_shape = shape;
        volume->text_configuration = text_configuration;
        volume->calculate_convex_hull();

        const Slic3r::BoundingBoxf3 bounds = volume->mesh().bounding_box();
        const Slic3r::Vec3d center = bounds.center();
        const Slic3r::Transform3d local(
            Eigen::Translation<double, 3>(-center.x(), -center.y(), -bounds.min.z()));
        const Slic3r::Transform3d rotation(Eigen::AngleAxisd(
            Slic3r::Geometry::deg2rad(request.rotation_z_degrees), Slic3r::Vec3d::UnitZ()));
        const Slic3r::Transform3d placement(
            Eigen::Translation<double, 3>(request.place_x_mm, request.place_y_mm, 0.0));
        instance->set_transformation(Slic3r::Geometry::Transformation(placement * rotation * local));
        object->invalidate_bounding_box();
        object->ensure_on_bed();
        result.client_name = file_name(text);
    } else {
        model = read_model_file(target_model->stored_path.string());
        apply_model_primitives(model, *target_model);
        apply_model_transform(model, target_model->transform);
        apply_model_structure(model, *target_model);
        if (request.object_index >= model.objects.size() || model.objects[request.object_index] == nullptr)
            return failure("The embossed model object is no longer available.");
        Slic3r::ModelObject* object = model.objects[request.object_index];
        if (request.instance_index >= object->instances.size() ||
            object->instances[request.instance_index] == nullptr)
            return failure("The embossed model instance is no longer available.");

        const Slic3r::Vec3d normal = Slic3r::Vec3d(request.surface_normal[0], request.surface_normal[1],
                                                  request.surface_normal[2])
                                        .normalized();
        const Slic3r::Vec3d position(request.surface_position[0], request.surface_position[1],
                                     request.surface_position[2]);
        Slic3r::Transform3d surface_world =
            Slic3r::Emboss::create_transformation_onto_surface(position, normal);
        Slic3r::Emboss::apply_transformation(
            static_cast<float>(Slic3r::Geometry::deg2rad(request.rotation_z_degrees)), std::nullopt,
            surface_world);
        const Slic3r::Transform3d object_local =
            object->instances[request.instance_index]->get_matrix().inverse() * surface_world;
        const Slic3r::ModelVolumeType volume_type =
            request.placement == TextEmbossPlacement::raised_surface ? Slic3r::ModelVolumeType::MODEL_PART
                                                                     : Slic3r::ModelVolumeType::NEGATIVE_VOLUME;
        Slic3r::ModelVolume* volume = object->add_volume(Slic3r::make_cube(1.0, 1.0, 1.0), volume_type);
        volume->set_mesh(Slic3r::TriangleMesh(std::move(mesh_data)));
        volume->calculate_convex_hull();
        volume->config.set_key_value("extruder", new Slic3r::ConfigOptionInt(1));
        volume->source.is_from_builtin_objects = true;
        volume->name = volume_name;
        volume->set_transformation(object_local);
        volume->emboss_shape = shape;
        volume->text_configuration = text_configuration;
        object->sort_volumes(true);
        object->invalidate_bounding_box();
        if (volume_type == Slic3r::ModelVolumeType::MODEL_PART)
            object->ensure_on_bed();

        const std::filesystem::path input_name(target_model->client_name);
        std::string stem = input_name.filename().stem().string();
        if (stem.empty())
            stem = "model";
        constexpr std::string_view suffix = " (text)";
        if (stem.size() < suffix.size() ||
            std::string_view(stem).substr(stem.size() - suffix.size()) != suffix)
            stem += suffix;
        result.client_name = stem + ".3mf";
        result.derived_model = true;
        result.model_id = target_model->id;
    }

    std::error_code directory_error;
    std::filesystem::create_directories(output_directory, directory_error);
    if (directory_error)
        return failure("The text output folder could not be created.");

    result.path = output_directory / (clean_prefix(output_prefix) + ".3mf");
    std::error_code remove_error;
    std::filesystem::remove(result.path, remove_error);
    Slic3r::DynamicPrintConfig store_config;
    Slic3r::StoreParams store_params;
    store_params.path = result.path.string();
    store_params.model = &model;
    store_params.config = &store_config;
    store_params.strategy = Slic3r::SaveStrategy::Zip64 | Slic3r::SaveStrategy::Silence;
    store_params.machine = Slic3r::Machine::from_bambu_flag(false);
    if (!Slic3r::store_bbs_3mf(store_params)) {
        std::filesystem::remove(result.path, remove_error);
        return failure("OrcaSlicer could not write the embossed text model.");
    }
    std::error_code size_error;
    result.bytes = std::filesystem::file_size(result.path, size_error);
    if (size_error || result.bytes == 0) {
        std::filesystem::remove(result.path, remove_error);
        return failure("The embossed text model was written but could not be read back.");
    }
    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
