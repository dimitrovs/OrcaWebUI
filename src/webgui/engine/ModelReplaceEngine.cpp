#include "ModelReplaceInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Format/3mf.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/SLA/ReprojectPointsOnMesh.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace orca::web {

bool ModelReplaceJob::available()
{
    return true;
}

namespace detail {
namespace {

std::string clean_stem(const std::string& name)
{
    std::filesystem::path path(name);
    std::string stem = path.filename().stem().string();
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
    return clean.empty() ? "replace" : clean;
}

ModelReplaceResult failure(std::string message)
{
    ModelReplaceResult result;
    result.error = std::move(message);
    return result;
}

} // namespace

ModelReplaceResult replace_model(const ModelFile& input, const ModelReplaceRequest& request,
                                 const std::filesystem::path& output_directory,
                                 const std::string& output_prefix)
{
    if (input.id != request.model_id)
        return failure("The selected model no longer matches the replacement request.");
    if (request.replacement_path.empty())
        return failure("Choose a replacement model file.");

    Slic3r::Model model;
    try {
        model = Slic3r::Model::read_from_file(input.stored_path.string());
    } catch (const std::exception&) {
        return failure("The selected model file could not be loaded for replacement.");
    }
    if (request.object_index >= model.objects.size())
        return failure("The selected object is no longer available.");

    apply_model_primitives(model, input);
    apply_model_transform(model, input.transform);
    apply_model_structure(model, input);

    Slic3r::ModelObject* object = model.objects[request.object_index];
    if (object == nullptr)
        return failure("The selected object is no longer available.");
    if (request.part_index >= object->volumes.size() || object->volumes[request.part_index] == nullptr)
        return failure("The selected model part is no longer available.");

    Slic3r::Model replacement;
    try {
        replacement = Slic3r::Model::read_from_file(
            request.replacement_path.string(), nullptr, nullptr,
            Slic3r::LoadStrategy::AddDefaultInstances | Slic3r::LoadStrategy::LoadModel);
    } catch (const std::exception&) {
        return failure("The replacement file could not be loaded as a 3D model.");
    }
    for (Slic3r::ModelObject* object_item : replacement.objects) {
        if (object_item == nullptr)
            continue;
        object_item->center_around_origin();
        object_item->ensure_on_bed();
    }

    if (replacement.objects.empty())
        return failure("The replacement file does not contain a 3D model part.");
    if (replacement.objects.size() != 1 || replacement.objects.front() == nullptr ||
        replacement.objects.front()->volumes.size() != 1 ||
        replacement.objects.front()->volumes.front() == nullptr)
        return failure("The replacement file must contain exactly one object with one model part.");
    if (replacement.objects.front()->volumes.front()->mesh().empty())
        return failure("The replacement model part does not contain mesh geometry.");

    Slic3r::ModelVolume* old_volume = object->volumes[request.part_index];
    const bool sinking = object->min_z() < Slic3r::SINKING_Z_THRESHOLD;

    object->add_volume(*replacement.objects.front()->volumes.front());
    Slic3r::ModelVolume* new_volume = object->volumes.back();
    if (new_volume == nullptr)
        return failure("OrcaSlicer could not add the replacement model part.");

    new_volume->set_new_unique_id();
    new_volume->config.apply(old_volume->config);
    new_volume->set_type(old_volume->type());
    new_volume->set_material_id(old_volume->material_id());
    new_volume->set_transformation(old_volume->get_transformation());
    new_volume->translate(new_volume->get_transformation().get_matrix_no_offset() *
                          (new_volume->source.mesh_offset - old_volume->source.mesh_offset));

    if (old_volume->source.is_converted_from_inches)
        new_volume->convert_from_imperial_units();
    else if (old_volume->source.is_converted_from_meters)
        new_volume->convert_from_meters();

    std::optional<Slic3r::TriangleSelector::SavedPainting> saved_painting = old_volume->save_painting();
    if (saved_painting) {
        saved_painting->mesh.transform(
            Slic3r::Geometry::translation_transform(new_volume->mesh().get_init_shift()));
        new_volume->restore_painting(saved_painting);
    }

    std::swap(object->volumes[request.part_index], object->volumes.back());
    object->delete_volume(object->volumes.size() - 1);
    if (!sinking)
        object->ensure_on_bed();
    object->sort_volumes(true);
    if (object->volumes.size() == 1 && object->volumes.front() != nullptr)
        object->name = object->volumes.front()->name;
    Slic3r::sla::reproject_points_and_holes(object);

    std::error_code directory_error;
    std::filesystem::create_directories(output_directory, directory_error);
    if (directory_error)
        return failure("The replacement output folder could not be created.");

    ModelReplaceResult result;
    result.path = output_directory / (clean_prefix(output_prefix) + "-1.3mf");
    result.client_name = clean_stem(input.client_name) + " (part replaced).3mf";
    std::error_code remove_error;
    std::filesystem::remove(result.path, remove_error);
    if (!Slic3r::store_3mf(result.path.string().c_str(), &model, nullptr, false)) {
        std::filesystem::remove(result.path, remove_error);
        return failure("OrcaSlicer could not write the model with the replacement part.");
    }
    std::error_code size_error;
    result.bytes = std::filesystem::file_size(result.path, size_error);
    if (size_error || result.bytes == 0) {
        std::filesystem::remove(result.path, remove_error);
        return failure("The replacement model was written but could not be read back.");
    }
    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
