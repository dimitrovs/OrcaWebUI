#include "ModelRepairInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Format/3mf.hpp>
#include <libslic3r/MeshRepair.hpp>
#include <libslic3r/Model.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace orca::web {

bool ModelRepairJob::available()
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
        if (c >= 32 && c != 127)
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
    return clean.empty() ? "repair" : clean;
}

ModelRepairResult failure(std::string message)
{
    ModelRepairResult result;
    result.error = std::move(message);
    return result;
}

} // namespace

ModelRepairResult repair_model(const ModelFile& input, const ModelRepairRequest& request,
                               const std::filesystem::path& output_directory,
                               const std::string& output_prefix)
{
    if (input.id != request.model_id)
        return failure("The selected model no longer matches the repair request.");

    Slic3r::Model model = Slic3r::Model::read_from_file(input.stored_path.string());
    if (request.object_index >= model.objects.size())
        return failure("The selected object is no longer available.");
    apply_model_primitives(model, input);
    apply_model_transform(model, input.transform);
    apply_model_structure(model, input);

    Slic3r::ModelObject* object = model.objects[request.object_index];
    if (object == nullptr)
        return failure("The selected object is no longer available.");

    std::vector<std::size_t> volume_indices;
    if (request.part_index) {
        if (*request.part_index >= object->volumes.size() || object->volumes[*request.part_index] == nullptr)
            return failure("The selected model part is no longer available.");
        volume_indices.push_back(*request.part_index);
    } else {
        volume_indices.reserve(object->volumes.size());
        for (std::size_t index = 0; index < object->volumes.size(); ++index) {
            if (object->volumes[index] != nullptr && !object->volumes[index]->mesh().empty())
                volume_indices.push_back(index);
        }
    }
    if (volume_indices.empty())
        return failure("The selected object does not contain mesh volumes to repair.");

    ModelRepairResult result;
    for (const std::size_t index : volume_indices) {
        Slic3r::ModelVolume* volume = object->volumes[index];
        if (volume->mesh().empty()) {
            if (request.part_index)
                return failure("The selected model part does not contain mesh geometry.");
            continue;
        }
        Slic3r::MeshRepairStats stats;
        std::string error;
        if (!volume->repair(true, &stats, &error)) {
            return failure(error.empty() ? "OrcaSlicer could not construct a printable solid from the selected mesh."
                                         : error);
        }
        ++result.volume_count;
        result.modified = result.modified || stats.modified;
        result.welded_vertices += stats.welded_vertices;
        result.removed_triangles += stats.removed_triangles;
        result.reversed_shells += stats.reversed_shells;
        result.filled_holes += stats.filled_holes;
        result.removed_shells += stats.removed_shells;
        result.self_intersections += stats.self_intersections;
    }

    if (!result.modified) {
        result.success = true;
        return result;
    }

    object->invalidate_bounding_box();
    std::error_code directory_error;
    std::filesystem::create_directories(output_directory, directory_error);
    if (directory_error)
        return failure("The repair output folder could not be created.");

    result.path = output_directory / (clean_prefix(output_prefix) + "-1.3mf");
    result.client_name = clean_stem(input.client_name) + " (repaired).3mf";
    std::error_code remove_error;
    std::filesystem::remove(result.path, remove_error);
    if (!Slic3r::store_3mf(result.path.string().c_str(), &model, nullptr, false)) {
        std::filesystem::remove(result.path, remove_error);
        return failure("OrcaSlicer could not write the repaired model.");
    }
    std::error_code size_error;
    result.bytes = std::filesystem::file_size(result.path, size_error);
    if (size_error || result.bytes == 0) {
        std::filesystem::remove(result.path, remove_error);
        return failure("The repaired model was written but could not be read back.");
    }
    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
