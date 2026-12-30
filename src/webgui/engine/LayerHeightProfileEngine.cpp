#include "LayerHeightProfileInternal.hpp"

#include "ProfileBundleInternal.hpp"
#include "ModelTransformEngine.hpp"

#include <libslic3r/Model.hpp>
#include <libslic3r/Print.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/Slicing.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <limits>
#include <utility>

namespace orca::web {

bool LayerHeightProfileJob::available()
{
    return true;
}

namespace detail {
namespace {

LayerProfileResult failure(LayerProfileOperation operation, std::string message)
{
    LayerProfileResult result;
    result.operation = operation;
    result.error = std::move(message);
    return result;
}

bool valid_profile(const std::vector<double>& profile)
{
    if (profile.empty() || profile.size() % 2 != 0 || profile.size() == 2 || profile.size() > 4096)
        return false;
    double previous_z = -1.0;
    for (std::size_t index = 0; index < profile.size(); index += 2) {
        const double z = profile[index];
        const double height = profile[index + 1];
        if (!std::isfinite(z) || !std::isfinite(height) || z < 0.0 || z > 1.0e6 || z < previous_z ||
            height <= 0.0 || height > 1.0e6)
            return false;
        previous_z = z;
    }
    return profile.front() == 0.0;
}

} // namespace

LayerProfileResult read_layer_profile(const LayerProfileRequest& request)
{
    if (request.models.empty())
        return failure(request.operation, "Add a model before editing its variable layer height.");
    if (request.target_model_id == 0)
        return failure(request.operation, "The selected model is no longer available.");
    if (request.operation == LayerProfileOperation::adaptive &&
        (!std::isfinite(request.adaptive_quality) || request.adaptive_quality < 0.0f ||
         request.adaptive_quality > 1.0f))
        return failure(request.operation, "Adaptive quality must be between 0 and 1.");
    if (request.operation == LayerProfileOperation::smooth &&
        (request.smoothing_radius < 1 || request.smoothing_radius > 10))
        return failure(request.operation, "Smoothing radius must be between 1 and 10.");

    try {
        Slic3r::Model model;
        bool target_found = false;
        std::size_t object_offset = 0;
        std::size_t target_index = 0;
        for (std::size_t input_index = 0; input_index < request.models.size(); ++input_index) {
            const ModelFile& input = request.models[input_index];
            Slic3r::Model imported = Slic3r::Model::read_from_file(input.stored_path.string());
            apply_model_primitives(imported, input);
            apply_model_transform(imported, input.transform);
            apply_model_structure(imported, input);

            if (input.id == request.target_model_id) {
                if (target_found || request.target_object_index >= imported.objects.size())
                    return failure(request.operation, "The selected object is no longer available.");
                target_found = true;
                target_index = object_offset + request.target_object_index;
            }

            if (input_index == 0) {
                model = std::move(imported);
            } else {
                for (Slic3r::ModelObject* object : imported.objects)
                    model.add_object(*object);
            }
            object_offset = model.objects.size();
        }
        if (!target_found || target_index >= model.objects.size())
            return failure(request.operation, "The selected object is no longer available.");

        std::string profile_error;
        Slic3r::DynamicPrintConfig config = profile_config(request.profiles, profile_error);
        if (!profile_error.empty())
            return failure(request.operation, profile_error);
        apply_plate_settings(config, request.plate_settings);

        Slic3r::Print print;
        for (Slic3r::ModelObject* object : model.objects) {
            object->ensure_on_bed();
            print.auto_assign_extruders(object);
        }
        print.apply(model, config);

        const Slic3r::ObjectID target_id = model.objects[target_index]->id();
        const Slic3r::PrintObject* print_object = nullptr;
        for (const Slic3r::PrintObject* candidate : print.objects()) {
            if (candidate != nullptr && candidate->model_object() != nullptr &&
                candidate->model_object()->id() == target_id) {
                print_object = candidate;
                break;
            }
        }
        if (print_object == nullptr || print_object->model_object() == nullptr)
            return failure(request.operation, "The selected object is not printable.");

        const Slic3r::ModelObject& target = *print_object->model_object();
        const Slic3r::SlicingParameters& parameters = print_object->slicing_parameters();
        std::vector<double> profile;
        if (request.operation == LayerProfileOperation::adaptive) {
            profile = Slic3r::layer_height_profile_adaptive(parameters, target, request.adaptive_quality);
        } else {
            Slic3r::PrintObject::update_layer_height_profile(target, parameters, profile);
            if (profile.empty())
                return failure(request.operation, "The object has no layer height profile to smooth.");
            const Slic3r::HeightProfileSmoothingParams smoothing(request.smoothing_radius, request.smoothing_keep_min);
            profile = Slic3r::smooth_height_profile(profile, parameters, smoothing);
        }
        if (profile.size() > 4096)
            return failure(request.operation,
                           "The variable layer height profile exceeds the 2,048 control point limit.");
        if (!valid_profile(profile))
            return failure(request.operation, "OrcaSlicer did not produce a valid variable layer height profile.");

        LayerProfileResult result;
        result.operation = request.operation;
        result.profile = std::move(profile);
        result.control_points = result.profile.size() / 2;
        result.minimum_layer_height = std::numeric_limits<double>::max();
        for (std::size_t index = 1; index < result.profile.size(); index += 2) {
            result.minimum_layer_height = std::min(result.minimum_layer_height, result.profile[index]);
            result.maximum_layer_height = std::max(result.maximum_layer_height, result.profile[index]);
        }
        const std::vector<double> layers =
            Slic3r::generate_object_layers(parameters, result.profile, false);
        result.layers = layers.size() / 2;
        result.object_height = parameters.object_print_z_uncompensated_height();
        result.success = true;
        return result;
    } catch (const std::exception& error) {
        return failure(request.operation, error.what());
    }
}

} // namespace detail

} // namespace orca::web
