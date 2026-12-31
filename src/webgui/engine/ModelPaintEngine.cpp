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
    if (!std::all_of(request.hit_position.begin(), request.hit_position.end(),
                     [](double value) { return std::isfinite(value) && std::abs(value) <= 1.0e6; }))
        return failure("The selected surface point is invalid.");
    const float fill_angle = std::clamp(std::isfinite(request.fill_angle_degrees)
                                            ? request.fill_angle_degrees
                                            : 30.0f,
                                        0.0f, 90.0f);

    Slic3r::Model model;
    try {
        model = read_model_file(input.stored_path.string());
    } catch (const std::exception&) {
        return failure("The selected model file could not be loaded for painting.");
    }
    if (request.object_index >= model.objects.size())
        return failure("The selected model object is no longer available.");
    apply_model_primitives(model, input);
    apply_model_transform(model, input.transform);
    apply_model_structure(model, input);

    Slic3r::ModelObject* object = model.objects[request.object_index];
    if (object == nullptr || request.instance_index >= object->instances.size() ||
        object->instances[request.instance_index] == nullptr)
        return failure("The selected model instance is no longer available.");
    if (request.part_index >= object->volumes.size() || object->volumes[request.part_index] == nullptr)
        return failure("The selected model part is no longer available.");

    Slic3r::ModelVolume* volume = object->volumes[request.part_index];
    if (volume->mesh().its.indices.empty())
        return failure("The selected model part contains no paintable triangles.");
    if (volume->mesh().its.indices.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        request.triangle_index >= volume->mesh().its.indices.size())
        return failure("The selected triangle is no longer part of the model part.");

    Slic3r::FacetsAnnotation* annotation = facets_for(*volume, request.kind);
    if (annotation == nullptr)
        return failure("The selected paint annotation is unavailable.");

    const Slic3r::Transform3d world_matrix =
        object->instances[request.instance_index]->get_matrix() * volume->get_matrix();
    const Slic3r::Vec3d local_hit =
        world_matrix.inverse() * Slic3r::Vec3d(request.hit_position[0], request.hit_position[1],
                                              request.hit_position[2]);
    if (!std::isfinite(local_hit.x()) || !std::isfinite(local_hit.y()) || !std::isfinite(local_hit.z()) ||
        std::abs(local_hit.x()) > 1.0e8 || std::abs(local_hit.y()) > 1.0e8 || std::abs(local_hit.z()) > 1.0e8)
        return failure("The selected surface point could not be converted into model space.");

    Slic3r::TriangleSelector selector(volume->mesh());
    selector.deserialize(annotation->get_data(), false);
    selector.bucket_fill_select_triangles(local_hit.cast<float>(), static_cast<int>(request.triangle_index),
                                          Slic3r::TriangleSelector::ClippingPlane{}, fill_angle, true, true);
    selector.seed_fill_apply_on_triangles(blocker_state(request.kind, request.paint_state));
    if (!annotation->set(selector)) {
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
