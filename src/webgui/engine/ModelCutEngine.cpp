#include "ModelCutInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/CutUtils.hpp>
#include <libslic3r/Format/3mf.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace orca::web {

bool ModelCutJob::available()
{
    return true;
}

namespace detail {
namespace {

constexpr double pi = 3.14159265358979323846;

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
    return clean.empty() ? "cut" : clean;
}

std::string object_name(const std::string& base, const ModelCutRequest& request,
                        std::size_t piece_index, std::size_t piece_count)
{
    if (request.keep_as_parts || (piece_count == 1 && request.keep_upper == request.keep_lower))
        return base;
    const char* suffix = piece_count == 2
                             ? (piece_index == 0 ? " (upper)" : " (lower)")
                             : (request.keep_upper ? " (upper)" : " (lower)");
    return base + suffix;
}

std::string output_name(const std::string& base, const ModelCutRequest& request,
                        std::size_t piece_index, std::size_t piece_count)
{
    return object_name(base, request, piece_index, piece_count) + ".3mf";
}

Slic3r::BoundingBoxf3 model_part_bounds(const Slic3r::ModelObject& object, std::size_t instance_index)
{
    Slic3r::BoundingBoxf3 bounds;
    const Slic3r::Transform3d instance = object.instances[instance_index]->get_matrix();
    for (const Slic3r::ModelVolume* volume : object.volumes) {
        if (volume == nullptr || !volume->is_model_part() || volume->mesh().empty())
            continue;
        bounds.merge(volume->mesh().transformed_bounding_box(instance * volume->get_matrix()));
    }
    return bounds;
}

Slic3r::Transform3d plane_rotation(ModelCutAxis axis)
{
    switch (axis) {
    case ModelCutAxis::x: return Slic3r::Geometry::rotation_transform(Slic3r::Vec3d(0.0, 0.5 * pi, 0.0));
    case ModelCutAxis::y: return Slic3r::Geometry::rotation_transform(Slic3r::Vec3d(-0.5 * pi, 0.0, 0.0));
    case ModelCutAxis::z: break;
    }
    return Slic3r::Transform3d::Identity();
}

int axis_index(ModelCutAxis axis)
{
    switch (axis) {
    case ModelCutAxis::x: return 0;
    case ModelCutAxis::y: return 1;
    case ModelCutAxis::z: return 2;
    }
    return 2;
}

void remove_outputs(const std::vector<ModelCutOutput>& outputs)
{
    for (const ModelCutOutput& output : outputs) {
        std::error_code error;
        std::filesystem::remove(output.path, error);
    }
}

ModelCutResult failure(std::string message)
{
    ModelCutResult result;
    result.error = std::move(message);
    return result;
}

} // namespace

ModelCutResult cut_model(const ModelFile& input, const ModelCutRequest& request,
                         const std::filesystem::path& output_directory,
                         const std::string& output_prefix)
{
    if (input.id != request.model_id)
        return failure("The selected model no longer matches the cut request.");
    if (!request.keep_upper && !request.keep_lower)
        return failure("Keep at least one side of the cut.");
    if (request.keep_as_parts && (!request.keep_upper || !request.keep_lower))
        return failure("Keeping halves as parts requires both sides of the cut.");
    if (!std::isfinite(request.position) || request.position < 0.0 || request.position > 1.0)
        return failure("Cut plane position must be between 0 and 100 percent.");

    Slic3r::Model model = Slic3r::Model::read_from_file(input.stored_path.string());
    if (model.objects.empty())
        return failure("The selected file does not contain a printable object.");
    apply_model_primitives(model, input);
    apply_model_transform(model, input.transform);
    apply_model_structure(model, input);
    if (model.objects.size() != 1)
        return failure("Plane cutting currently requires a model file with one object.");
    if (request.object_index != 0)
        return failure("The selected object is no longer available.");

    Slic3r::ModelObject* object = model.objects.front();
    if (object == nullptr || object->instances.empty())
        return failure("The selected object has no instances to cut.");
    const Slic3r::BoundingBoxf3 bounds = model_part_bounds(*object, 0);
    if (!bounds.defined || !std::isfinite(bounds.min[2]) || !std::isfinite(bounds.max[2]) ||
        bounds.min[2] > bounds.max[2])
        return failure("The selected object does not have cuttable solid geometry.");

    const int axis = axis_index(request.axis);
    const double range = bounds.max[axis] - bounds.min[axis];
    if (!std::isfinite(range) || range <= 1.0e-9)
        return failure("The selected object has no size along the cut axis.");

    Slic3r::Vec3d plane_center = bounds.center();
    plane_center[axis] = bounds.min[axis] + request.position * range;
    const Slic3r::Vec3d instance_offset = object->instances.front()->get_offset();
    const Slic3r::Transform3d cut_matrix =
        Slic3r::Geometry::translation_transform(plane_center - instance_offset) * plane_rotation(request.axis);

    using Attribute = Slic3r::ModelObjectCutAttribute;
    Slic3r::ModelObjectCutAttributes attributes = Attribute::KeepPaint | Attribute::InvalidateCutInfo;
    if (request.keep_upper)
        attributes = attributes | Attribute::KeepUpper;
    if (request.keep_lower)
        attributes = attributes | Attribute::KeepLower;
    if (request.keep_as_parts)
        attributes = attributes | Attribute::KeepAsParts;

    Slic3r::Cut cut(object, 0, cut_matrix, attributes);
    const Slic3r::ModelObjectPtrs& pieces = cut.perform_with_plane();
    if (pieces.empty())
        return failure("The cut plane did not produce any pieces.");
    if (request.keep_as_parts) {
        if (pieces.size() != 1 || pieces.front() == nullptr || pieces.front()->volumes.empty())
            return failure("The cut plane did not produce a split model part.");
    } else {
        const std::size_t expected = (request.keep_upper ? 1U : 0U) + (request.keep_lower ? 1U : 0U);
        if (pieces.size() != expected)
            return failure("The cut plane did not intersect the selected object.");
    }

    std::error_code directory_error;
    std::filesystem::create_directories(output_directory, directory_error);
    if (directory_error)
        return failure("The cut output folder could not be created.");

    const std::string base_name = clean_stem(input.client_name);
    const std::string prefix = clean_prefix(output_prefix);
    ModelCutResult result;
    result.outputs.reserve(pieces.size());
    for (std::size_t index = 0; index < pieces.size(); ++index) {
        Slic3r::Model piece_model;
        for (const auto& material : model.materials) {
            if (material.second != nullptr)
                piece_model.add_material(material.first, *material.second);
        }
        Slic3r::ModelObject* piece = pieces[index] == nullptr ? nullptr : piece_model.add_object(*pieces[index]);
        if (piece == nullptr) {
            remove_outputs(result.outputs);
            return failure("A cut piece could not be copied into the output model.");
        }
        piece->name = object_name(base_name, request, index, pieces.size());

        ModelCutOutput output;
        output.path = output_directory / (prefix + "-" + std::to_string(index + 1) + ".3mf");
        output.client_name = output_name(base_name, request, index, pieces.size());
        std::error_code remove_error;
        std::filesystem::remove(output.path, remove_error);
        if (!Slic3r::store_3mf(output.path.string().c_str(), &piece_model, nullptr, false)) {
            remove_outputs(result.outputs);
            return failure("OrcaSlicer could not write the cut model.");
        }
        std::error_code size_error;
        output.bytes = std::filesystem::file_size(output.path, size_error);
        if (size_error || output.bytes == 0) {
            std::filesystem::remove(output.path, remove_error);
            remove_outputs(result.outputs);
            return failure("The cut model was written but could not be read back.");
        }
        result.outputs.push_back(std::move(output));
    }

    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
