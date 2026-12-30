#include "ModelSimplifyInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Format/3mf.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/QuadricEdgeCollapse.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <utility>

namespace orca::web {

bool ModelSimplifyJob::available()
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
    return clean.empty() ? "simplify" : clean;
}

ModelSimplifyResult failure(std::string message)
{
    ModelSimplifyResult result;
    result.error = std::move(message);
    return result;
}

} // namespace

ModelSimplifyResult simplify_model(const ModelFile& input, const ModelSimplifyRequest& request,
                                   const std::filesystem::path& output_directory,
                                   const std::string& output_prefix)
{
    if (input.id != request.model_id)
        return failure("The selected model no longer matches the simplification request.");
    if (!std::isfinite(request.decimate_ratio_percent) || request.decimate_ratio_percent <= 0.0 ||
        request.decimate_ratio_percent >= 100.0)
        return failure("Decimation ratio must be greater than 0 and less than 100 percent.");

    Slic3r::Model model = Slic3r::Model::read_from_file(input.stored_path.string());
    if (request.object_index >= model.objects.size())
        return failure("The selected object is no longer available.");
    apply_model_primitives(model, input);
    apply_model_transform(model, input.transform);
    apply_model_structure(model, input);

    Slic3r::ModelObject* object = model.objects[request.object_index];
    if (object == nullptr || request.part_index >= object->volumes.size() ||
        object->volumes[request.part_index] == nullptr)
        return failure("The selected model part is no longer available.");
    Slic3r::ModelVolume* volume = object->volumes[request.part_index];
    const indexed_triangle_set& source = volume->mesh().its;
    const std::size_t original_count = source.indices.size();
    if (original_count < 4 || source.vertices.empty())
        return failure("The selected model part does not contain enough triangles to simplify.");
    if (original_count > std::numeric_limits<std::uint32_t>::max())
        return failure("The selected model part has too many triangles to simplify.");

    const double remaining = (100.0 - request.decimate_ratio_percent) / 100.0;
    const std::uint64_t requested_count =
        static_cast<std::uint64_t>(std::llround(static_cast<double>(original_count) * remaining));
    const std::uint32_t target_count =
        static_cast<std::uint32_t>(std::max<std::uint64_t>(1, requested_count));
    if (target_count >= original_count)
        return failure("The selected ratio does not reduce the mesh triangle count.");

    const std::optional<Slic3r::TriangleSelector::SavedPainting> saved_painting = volume->save_painting();
    indexed_triangle_set simplified = source;
    Slic3r::its_quadric_edge_collapse(simplified, target_count);
    if (simplified.vertices.empty() || simplified.indices.empty())
        return failure("Simplification removed all geometry from the selected model part.");
    if (simplified.indices.size() >= original_count)
        return failure("The selected model part could not be simplified at this ratio.");

    const std::size_t simplified_count = simplified.indices.size();
    volume->set_mesh(std::move(simplified));
    volume->restore_painting(saved_painting);
    volume->calculate_convex_hull();
    volume->invalidate_convex_hull_2d();
    volume->set_new_unique_id();
    object->invalidate_bounding_box();
    object->ensure_on_bed();

    std::error_code directory_error;
    std::filesystem::create_directories(output_directory, directory_error);
    if (directory_error)
        return failure("The simplification output folder could not be created.");

    ModelSimplifyResult result;
    result.path = output_directory / (clean_prefix(output_prefix) + "-1.3mf");
    result.client_name = clean_stem(input.client_name) + " (simplified).3mf";
    result.original_triangles = original_count;
    result.simplified_triangles = simplified_count;
    std::error_code remove_error;
    std::filesystem::remove(result.path, remove_error);
    if (!Slic3r::store_3mf(result.path.string().c_str(), &model, nullptr, false)) {
        std::filesystem::remove(result.path, remove_error);
        return failure("OrcaSlicer could not write the simplified model.");
    }
    std::error_code size_error;
    result.bytes = std::filesystem::file_size(result.path, size_error);
    if (size_error || result.bytes == 0) {
        std::filesystem::remove(result.path, remove_error);
        return failure("The simplified model was written but could not be read back.");
    }
    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
