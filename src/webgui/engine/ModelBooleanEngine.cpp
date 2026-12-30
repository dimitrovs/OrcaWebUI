#include "ModelBooleanInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Format/3mf.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/MeshBoolean.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace orca::web {

bool ModelBooleanJob::available()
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
    return clean.empty() ? "boolean" : clean;
}

std::string operation_suffix(ModelBooleanOperation operation)
{
    switch (operation) {
    case ModelBooleanOperation::union_operation: return "union";
    case ModelBooleanOperation::difference: return "difference";
    case ModelBooleanOperation::intersection: return "intersection";
    }
    return "boolean";
}

ModelBooleanResult failure(std::string message)
{
    ModelBooleanResult result;
    result.error = std::move(message);
    return result;
}

Slic3r::Model load_model(const ModelFile& input)
{
    Slic3r::Model model = Slic3r::Model::read_from_file(input.stored_path.string());
    apply_model_primitives(model, input);
    apply_model_transform(model, input.transform);
    apply_model_structure(model, input);
    return model;
}

std::optional<Slic3r::TriangleMesh> printed_solid(const Slic3r::Model& model, std::string& error)
{
    std::vector<Slic3r::TriangleMesh> parts;
    std::vector<Slic3r::TriangleMesh> negatives;
    for (const Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr)
            continue;
        for (const Slic3r::ModelInstance* instance : object->instances) {
            if (instance == nullptr)
                continue;
            const Slic3r::Transform3d instance_matrix = instance->get_matrix();
            for (const Slic3r::ModelVolume* volume : object->volumes) {
                if (volume == nullptr || volume->mesh().empty())
                    continue;
                const bool solid = volume->type() == Slic3r::ModelVolumeType::MODEL_PART;
                const bool negative = volume->type() == Slic3r::ModelVolumeType::NEGATIVE_VOLUME;
                if (!solid && !negative)
                    continue;
                Slic3r::TriangleMesh mesh = volume->mesh();
                mesh.transform(instance_matrix * volume->get_matrix(), true);
                Slic3r::MeshBoolean::ops::normalize_input(mesh);
                (solid ? parts : negatives).push_back(std::move(mesh));
            }
        }
    }
    if (parts.empty()) {
        error = "A selected model does not contain printable solid geometry.";
        return std::nullopt;
    }
    std::optional<Slic3r::TriangleMesh> solid = Slic3r::MeshBoolean::ops::solid(parts, negatives);
    if (!solid || solid->empty()) {
        error = "A selected model could not be reduced to one printable solid.";
        return std::nullopt;
    }
    Slic3r::MeshBoolean::ops::normalize_input(*solid);
    return solid;
}

void copy_materials(const Slic3r::Model& from, Slic3r::Model& to)
{
    for (const auto& material : from.materials) {
        if (material.second != nullptr && to.materials.find(material.first) == to.materials.end())
            to.add_material(material.first, *material.second);
    }
}

} // namespace

ModelBooleanResult run_boolean(const ModelFile& source, const ModelFile& tool,
                               const ModelBooleanRequest& request,
                               const std::filesystem::path& output_directory,
                               const std::string& output_prefix)
{
    if (source.id != request.source_id || tool.id != request.tool_id || source.id == tool.id)
        return failure("The selected source and tool models no longer match the boolean request.");

    Slic3r::Model source_model = load_model(source);
    Slic3r::Model tool_model = load_model(tool);
    std::string solid_error;
    std::optional<Slic3r::TriangleMesh> source_solid = printed_solid(source_model, solid_error);
    if (!source_solid)
        return failure(solid_error);
    std::optional<Slic3r::TriangleMesh> tool_solid = printed_solid(tool_model, solid_error);
    if (!tool_solid)
        return failure(solid_error);

    std::optional<Slic3r::TriangleMesh> combined;
    bool intersection_failed = false;
    switch (request.operation) {
    case ModelBooleanOperation::union_operation:
        combined = Slic3r::MeshBoolean::ops::union_all({*source_solid, *tool_solid});
        if (!combined)
            return failure("The selected models could not be united.");
        break;
    case ModelBooleanOperation::difference:
    {
        std::vector<std::optional<Slic3r::TriangleMesh>> results =
            Slic3r::MeshBoolean::ops::subtract_union({*source_solid}, {*tool_solid});
        if (results.empty())
            return failure("The mesh difference operation failed.");
        combined = std::move(results.front());
        if (!combined)
            return failure("The tool model removed the entire source model.");
        break;
    }
    case ModelBooleanOperation::intersection:
        combined = Slic3r::MeshBoolean::ops::intersect_all({*source_solid, *tool_solid}, {}, {}, &intersection_failed);
        if (!combined) {
            return failure(intersection_failed ? "The mesh intersection operation failed."
                                               : "The selected models do not overlap.");
        }
        break;
    }
    if (!combined || combined->empty())
        return failure("The mesh boolean operation produced an empty result.");

    const Slic3r::ModelObject* anchor_object = nullptr;
    const Slic3r::ModelVolume* anchor_volume = nullptr;
    for (const Slic3r::ModelObject* object : source_model.objects) {
        if (object == nullptr)
            continue;
        anchor_object = object;
        for (const Slic3r::ModelVolume* volume : object->volumes) {
            if (volume != nullptr && volume->type() == Slic3r::ModelVolumeType::MODEL_PART) {
                anchor_volume = volume;
                break;
            }
        }
        if (anchor_volume != nullptr)
            break;
    }

    const std::string suffix = operation_suffix(request.operation);
    const std::string base_name = anchor_object != nullptr && !anchor_object->name.empty()
                                      ? anchor_object->name
                                      : clean_stem(source.client_name);
    Slic3r::Model output;
    copy_materials(source_model, output);
    copy_materials(tool_model, output);
    Slic3r::ModelObject* result_object = output.add_object();
    result_object->name = base_name + " - " + suffix;
    if (anchor_object != nullptr)
        result_object->config.assign_config(anchor_object->config);
    Slic3r::ModelInstance* result_instance = result_object->add_instance();
    result_instance->set_transformation(Slic3r::Geometry::Transformation());
    const std::uint64_t triangle_count = combined->its.indices.size();
    Slic3r::ModelVolume* result_volume =
        result_object->add_volume(std::move(*combined), Slic3r::ModelVolumeType::MODEL_PART, false);
    result_volume->name = result_object->name;
    if (anchor_volume != nullptr && !anchor_volume->material_id().empty())
        result_volume->set_material_id(anchor_volume->material_id());
    result_volume->calculate_convex_hull();
    result_volume->invalidate_convex_hull_2d();
    result_object->invalidate_bounding_box();
    result_object->ensure_on_bed();

    std::error_code directory_error;
    std::filesystem::create_directories(output_directory, directory_error);
    if (directory_error)
        return failure("The boolean output folder could not be created.");

    ModelBooleanResult result;
    result.path = output_directory / (clean_prefix(output_prefix) + "-1.3mf");
    result.client_name = clean_stem(source.client_name) + " - " + suffix + ".3mf";
    result.triangles = triangle_count;
    std::error_code remove_error;
    std::filesystem::remove(result.path, remove_error);
    if (!Slic3r::store_3mf(result.path.string().c_str(), &output, nullptr, false)) {
        std::filesystem::remove(result.path, remove_error);
        return failure("OrcaSlicer could not write the boolean result.");
    }
    std::error_code size_error;
    result.bytes = std::filesystem::file_size(result.path, size_error);
    if (size_error || result.bytes == 0) {
        std::filesystem::remove(result.path, remove_error);
        return failure("The boolean result was written but could not be read back.");
    }
    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
