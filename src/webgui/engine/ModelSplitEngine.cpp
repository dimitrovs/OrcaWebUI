#include "ModelSplitInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Format/3mf.hpp>
#include <libslic3r/Model.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace orca::web {

bool ModelSplitJob::available()
{
    return true;
}

namespace detail {
namespace {

constexpr std::size_t max_object_outputs = 64;
constexpr std::size_t max_part_outputs = 1024;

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
    return clean.empty() ? "piece" : clean;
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
    return clean.empty() ? "split" : clean;
}

ModelSplitResult failure(std::string message)
{
    ModelSplitResult result;
    result.error = std::move(message);
    return result;
}

void copy_materials(const Slic3r::Model& from, Slic3r::Model& to)
{
    for (const auto& material : from.materials) {
        if (material.second != nullptr)
            to.add_material(material.first, *material.second);
    }
}

void remove_outputs(const std::vector<ModelSplitOutput>& outputs)
{
    for (const ModelSplitOutput& output : outputs) {
        std::error_code error;
        std::filesystem::remove(output.path, error);
    }
}

} // namespace

ModelSplitResult split_model(const ModelFile& input, const ModelSplitRequest& request,
                             const std::filesystem::path& output_directory,
                             const std::string& output_prefix)
{
    if (input.id != request.model_id)
        return failure("The selected model no longer matches the split request.");

    Slic3r::Model model = Slic3r::Model::read_from_file(input.stored_path.string());
    if (request.object_index >= model.objects.size())
        return failure("The selected object is no longer available.");
    apply_model_primitives(model, input);
    apply_model_transform(model, input.transform);
    apply_model_structure(model, input);

    Slic3r::ModelObject* object = model.objects[request.object_index];
    if (object == nullptr)
        return failure("The selected object is no longer available.");

    std::error_code directory_error;
    std::filesystem::create_directories(output_directory, directory_error);
    if (directory_error)
        return failure("The split output folder could not be created.");

    const std::string prefix = clean_prefix(output_prefix);
    ModelSplitResult result;
    if (request.mode == ModelSplitMode::parts) {
        if (request.part_index >= object->volumes.size() || object->volumes[request.part_index] == nullptr)
            return failure("The selected model part is no longer available.");
        Slic3r::ModelVolume* volume = object->volumes[request.part_index];
        if (!volume->is_splittable())
            return failure("The selected model part contains one connected piece and cannot be split further.");
        const std::size_t part_count = volume->split(1, true);
        if (part_count <= 1)
            return failure("The selected model part could not be split into multiple parts.");
        if (part_count > max_part_outputs)
            return failure("The selected part contains more than 1024 pieces; split it in smaller operations.");
        object->invalidate_bounding_box();

        ModelSplitOutput output;
        output.path = output_directory / (prefix + "-1.3mf");
        output.client_name = clean_stem(input.client_name) + " (split parts).3mf";
        std::error_code remove_error;
        std::filesystem::remove(output.path, remove_error);
        if (!Slic3r::store_3mf(output.path.string().c_str(), &model, nullptr, false)) {
            std::filesystem::remove(output.path, remove_error);
            return failure("OrcaSlicer could not write the split-part model.");
        }
        std::error_code size_error;
        output.bytes = std::filesystem::file_size(output.path, size_error);
        if (size_error || output.bytes == 0) {
            std::filesystem::remove(output.path, remove_error);
            return failure("The split-part model was written but could not be read back.");
        }
        result.outputs.push_back(std::move(output));
        result.piece_count = part_count;
        result.success = true;
        return result;
    }

    Slic3r::ModelObjectPtrs pieces;
    object->split(&pieces, true);
    if (pieces.size() <= 1)
        return failure("The selected object contains one connected piece and cannot be split into objects.");
    if (pieces.size() > max_object_outputs)
        return failure("The selected object contains more than 64 pieces; split it in smaller operations.");

    std::set<std::string, std::less<>> used_names;
    result.outputs.reserve(pieces.size());
    for (std::size_t index = 0; index < pieces.size(); ++index) {
        const Slic3r::ModelObject* piece = pieces[index];
        if (piece == nullptr || piece->volumes.empty()) {
            remove_outputs(result.outputs);
            return failure("OrcaSlicer produced an empty split object.");
        }
        Slic3r::Model output_model;
        copy_materials(model, output_model);
        output_model.add_object(*piece);

        std::string base = clean_stem(piece->name.empty() ? clean_stem(input.client_name) + "_" +
                                                                  std::to_string(index + 1)
                                                            : piece->name);
        std::string unique = base;
        unsigned suffix = 2;
        while (!used_names.emplace(unique).second)
            unique = base + "_" + std::to_string(suffix++);

        ModelSplitOutput output;
        output.path = output_directory / (prefix + "-" + std::to_string(index + 1) + ".3mf");
        output.client_name = unique + ".3mf";
        std::error_code remove_error;
        std::filesystem::remove(output.path, remove_error);
        if (!Slic3r::store_3mf(output.path.string().c_str(), &output_model, nullptr, false)) {
            remove_outputs(result.outputs);
            std::filesystem::remove(output.path, remove_error);
            return failure("OrcaSlicer could not write a split object.");
        }
        std::error_code size_error;
        output.bytes = std::filesystem::file_size(output.path, size_error);
        if (size_error || output.bytes == 0) {
            remove_outputs(result.outputs);
            std::filesystem::remove(output.path, remove_error);
            return failure("A split object was written but could not be read back.");
        }
        result.outputs.push_back(std::move(output));
    }
    result.piece_count = result.outputs.size();
    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
