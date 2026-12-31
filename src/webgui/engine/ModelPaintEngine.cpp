#include "ModelPaintInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <libslic3r/TriangleSelector.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace orca::web {

bool ModelPaintJob::available()
{
    return true;
}

namespace detail {
namespace {

ModelPaintResult failure(std::string message)
{
    ModelPaintResult result;
    result.error = std::move(message);
    return result;
}

std::string clean_stem(const std::string& name)
{
    const std::filesystem::path path(name);
    const std::string stem = path.filename().stem().string();
    std::string clean;
    clean.reserve(std::min<std::size_t>(stem.size(), 96));
    for (const unsigned char c : stem) {
        if (clean.size() >= 96)
            break;
        if (c >= 32 && c != 127 && c != '/' && c != '\\')
            clean.push_back(static_cast<char>(c));
    }
    while (!clean.empty() && (clean.back() == ' ' || clean.back() == '.'))
        clean.pop_back();
    return clean.empty() ? "model" : clean;
}

std::string clean_prefix(const std::string& prefix)
{
    std::string clean;
    clean.reserve(std::min<std::size_t>(prefix.size(), 64));
    for (const unsigned char c : prefix) {
        if (clean.size() >= 64)
            break;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_')
            clean.push_back(static_cast<char>(c));
    }
    return clean.empty() ? "paint" : clean;
}

std::string painted_client_name(const std::string& input_name)
{
    std::string stem = clean_stem(input_name);
    constexpr std::string_view suffix = " (painted)";
    if (stem.size() < suffix.size() ||
        std::string_view(stem).substr(stem.size() - suffix.size()) != suffix)
        stem += suffix;
    return stem + ".3mf";
}

Slic3r::FacetsAnnotation* facets_for(Slic3r::ModelVolume& volume, ModelPaintKind kind)
{
    switch (kind) {
    case ModelPaintKind::support: return &volume.supported_facets;
    case ModelPaintKind::seam: return &volume.seam_facets;
    case ModelPaintKind::fuzzy_skin: return &volume.fuzzy_skin_facets;
    case ModelPaintKind::filament: return &volume.mmu_segmentation_facets;
    }
    return nullptr;
}

bool valid_paint_state(ModelPaintKind kind, int state)
{
    switch (kind) {
    case ModelPaintKind::support:
    case ModelPaintKind::seam:
        return state >= 0 && state <= 2;
    case ModelPaintKind::fuzzy_skin:
        return state == 0 || state == 1;
    case ModelPaintKind::filament:
        return state >= 1 && state <= static_cast<int>(Slic3r::EnforcerBlockerType::Extruder32);
    }
    return false;
}

Slic3r::EnforcerBlockerType blocker_state(ModelPaintKind kind, int state)
{
    if (kind == ModelPaintKind::filament)
        return static_cast<Slic3r::EnforcerBlockerType>(state);
    if (state == 0)
        return Slic3r::EnforcerBlockerType::NONE;
    if (state == 2 && kind != ModelPaintKind::fuzzy_skin)
        return Slic3r::EnforcerBlockerType::BLOCKER;
    return Slic3r::EnforcerBlockerType::ENFORCER;
}

} // namespace

ModelPaintResult paint_model_facets(const ModelFile& input, const ModelPaintRequest& request,
                                    const std::filesystem::path& output_directory,
                                    const std::string& output_prefix)
{
    if (input.id != request.model_id)
        return failure("The selected model no longer matches the paint request.");
    if (!valid_model_paint_kind(request.kind) || !valid_paint_state(request.kind, request.paint_state))
        return failure("The selected paint kind or state is invalid.");
    if (request.mode != ModelPaintMode::fill && request.mode != ModelPaintMode::planar_fill &&
        request.mode != ModelPaintMode::brush)
        return failure("The selected paint mode is invalid.");
    const auto finite_point = [](const std::array<double, 3>& point) {
        return std::all_of(point.begin(), point.end(),
                           [](double value) { return std::isfinite(value) && std::abs(value) <= 1.0e6; });
    };
    std::vector<ModelPaintRequest::Sample> samples = request.samples;
    if (samples.empty()) {
        ModelPaintRequest::Sample sample;
        sample.object_index = request.object_index;
        sample.instance_index = request.instance_index;
        sample.part_index = request.part_index;
        sample.triangle_index = request.triangle_index;
        sample.hit_position = request.hit_position;
        sample.camera_position = request.camera_position;
        samples.push_back(sample);
    }
    if (samples.size() > 4096)
        return failure("The paint stroke contains too many surface samples.");
    const float fill_angle = std::clamp(std::isfinite(request.fill_angle_degrees)
                                            ? request.fill_angle_degrees
                                            : 30.0f,
                                        0.0f, 90.0f);
    const float overhang_angle = std::clamp(std::isfinite(request.overhang_threshold_degrees)
                                                ? request.overhang_threshold_degrees
                                                : 45.0f,
                                            0.0f, 90.0f);
    const float planar_offset = std::clamp(std::isfinite(request.planar_fill_offset_mm)
                                               ? request.planar_fill_offset_mm
                                               : 0.0f,
                                           0.0f, 10.0f);
    const float brush_radius = std::clamp(std::isfinite(request.brush_radius_mm)
                                              ? request.brush_radius_mm
                                              : 2.0f,
                                          0.4f, 8.0f);

    Slic3r::Model model;
    try {
        model = read_model_file(input.stored_path.string());
    } catch (const std::exception&) {
        return failure("The selected model file could not be loaded for painting.");
    }
    apply_model_primitives(model, input);
    apply_model_transform(model, input.transform);
    apply_model_structure(model, input);

    struct PaintPart
    {
        Slic3r::ModelVolume*                     volume{nullptr};
        Slic3r::FacetsAnnotation*                annotation{nullptr};
        std::unique_ptr<Slic3r::TriangleSelector> selector;
    };
    std::map<std::pair<std::size_t, std::size_t>, PaintPart> parts;
    const Slic3r::EnforcerBlockerType new_state = blocker_state(request.kind, request.paint_state);
    struct PreviousBrushSample
    {
        std::pair<std::size_t, std::size_t> key;
        Slic3r::Vec3f                       local_hit;
        std::size_t                         triangle_index{0};
    };
    std::optional<PreviousBrushSample> previous_brush;
    for (const ModelPaintRequest::Sample& sample : samples) {
        if (!finite_point(sample.hit_position) ||
            (request.mode == ModelPaintMode::brush && !finite_point(sample.camera_position)))
            return failure("A paint sample contains an invalid surface or camera point.");
        if (sample.object_index >= model.objects.size())
            return failure("A painted model object is no longer available.");
        Slic3r::ModelObject* object = model.objects[sample.object_index];
        if (object == nullptr || sample.instance_index >= object->instances.size() ||
            object->instances[sample.instance_index] == nullptr)
            return failure("A painted model instance is no longer available.");
        if (sample.part_index >= object->volumes.size() || object->volumes[sample.part_index] == nullptr)
            return failure("A painted model part is no longer available.");

        const auto key = std::make_pair(sample.object_index, sample.part_index);
        auto part_it = parts.find(key);
        if (part_it == parts.end()) {
            PaintPart part;
            part.volume = object->volumes[sample.part_index];
            if (part.volume->mesh().its.indices.empty())
                return failure("A painted model part contains no paintable triangles.");
            if (part.volume->mesh().its.indices.size() >
                static_cast<std::size_t>(std::numeric_limits<int>::max()))
                return failure("The selected model part has too many triangles to paint.");
            part.annotation = facets_for(*part.volume, request.kind);
            if (part.annotation == nullptr)
                return failure("The selected paint annotation is unavailable.");
            part.selector = std::make_unique<Slic3r::TriangleSelector>(part.volume->mesh());
            part.selector->deserialize(part.annotation->get_data(), false);
            part_it = parts.emplace(key, std::move(part)).first;
        }
        PaintPart& part = part_it->second;
        if (sample.triangle_index >= part.volume->mesh().its.indices.size())
            return failure("A painted triangle is no longer part of the model part.");

        const Slic3r::Transform3d world_matrix =
            object->instances[sample.instance_index]->get_matrix() * part.volume->get_matrix();
        const Slic3r::Transform3d inverse = world_matrix.inverse();
        const Slic3r::Vec3d local_hit =
            inverse * Slic3r::Vec3d(sample.hit_position[0], sample.hit_position[1], sample.hit_position[2]);
        if (!std::isfinite(local_hit.x()) || !std::isfinite(local_hit.y()) || !std::isfinite(local_hit.z()) ||
            std::abs(local_hit.x()) > 1.0e8 || std::abs(local_hit.y()) > 1.0e8 ||
            std::abs(local_hit.z()) > 1.0e8)
            return failure("A painted surface point could not be converted into model space.");

        if (request.mode == ModelPaintMode::fill) {
            if (request.overhang_only) {
                part.selector->seed_fill_select_triangles(
                    local_hit.cast<float>(), static_cast<int>(sample.triangle_index),
                    Slic3r::Transform3d(world_matrix.linear()),
                    Slic3r::TriangleSelector::ClippingPlane{}, fill_angle, overhang_angle,
                    Slic3r::Vec3f::UnitZ(), true);
            } else {
                part.selector->bucket_fill_select_triangles(
                    local_hit.cast<float>(), static_cast<int>(sample.triangle_index),
                    Slic3r::TriangleSelector::ClippingPlane{}, fill_angle, true, true);
            }
            part.selector->seed_fill_apply_on_triangles(new_state);
        } else if (request.mode == ModelPaintMode::planar_fill) {
            part.selector->coplanar_paint_triangles(
                static_cast<int>(sample.triangle_index), Slic3r::Transform3d(world_matrix.linear()),
                Slic3r::TriangleSelector::ClippingPlane{}, planar_offset, request.planar_fill_connected,
                request.overhang_only ? overhang_angle : 0.0f, Slic3r::Vec3f::UnitZ(), new_state);
        } else {
            const Slic3r::Vec3d local_camera =
                inverse * Slic3r::Vec3d(sample.camera_position[0], sample.camera_position[1],
                                        sample.camera_position[2]);
            if (!std::isfinite(local_camera.x()) || !std::isfinite(local_camera.y()) ||
                !std::isfinite(local_camera.z()))
                return failure("A paint brush camera position could not be converted into model space.");
            const Slic3r::Vec3f local_hit_f = local_hit.cast<float>();
            const bool connect_previous = previous_brush && previous_brush->key == key;
            std::unique_ptr<Slic3r::TriangleSelector::Cursor> cursor;
            std::size_t facet_start = sample.triangle_index;
            if (connect_previous) {
                cursor = Slic3r::TriangleSelector::DoublePointCursor::cursor_factory(
                    previous_brush->local_hit, local_hit_f, local_camera.cast<float>(), brush_radius,
                    Slic3r::TriangleSelector::CursorType::SPHERE, world_matrix,
                    Slic3r::TriangleSelector::ClippingPlane{});
                facet_start = previous_brush->triangle_index;
            } else {
                cursor = Slic3r::TriangleSelector::SinglePointCursor::cursor_factory(
                    local_hit_f, local_camera.cast<float>(), brush_radius,
                    Slic3r::TriangleSelector::CursorType::SPHERE, world_matrix,
                    Slic3r::TriangleSelector::ClippingPlane{});
            }
            part.selector->select_patch(static_cast<int>(facet_start), std::move(cursor), new_state,
                                        Slic3r::Transform3d(world_matrix.linear()), true,
                                        request.overhang_only ? overhang_angle : 0.0f,
                                        Slic3r::Vec3f::UnitZ());
            previous_brush = PreviousBrushSample{key, local_hit_f, sample.triangle_index};
        }
    }

    bool modified = false;
    for (auto& entry : parts)
        modified = entry.second.annotation->set(*entry.second.selector) || modified;
    if (!modified) {
        ModelPaintResult result;
        result.success = true;
        result.modified = false;
        return result;
    }

    std::error_code directory_error;
    std::filesystem::create_directories(output_directory, directory_error);
    if (directory_error)
        return failure("The paint output folder could not be created.");

    ModelPaintResult result;
    result.modified = true;
    result.path = output_directory / (clean_prefix(output_prefix) + "-1.3mf");
    result.client_name = painted_client_name(input.client_name);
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
        return failure("OrcaSlicer could not write the painted model.");
    }
    std::error_code size_error;
    result.bytes = std::filesystem::file_size(result.path, size_error);
    if (size_error || result.bytes == 0) {
        std::filesystem::remove(result.path, remove_error);
        return failure("The painted model was written but could not be read back.");
    }
    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
