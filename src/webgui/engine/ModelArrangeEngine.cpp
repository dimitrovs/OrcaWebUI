#include "ModelArrangeInternal.hpp"

#include "ModelTransformEngine.hpp"
#include "ProfileBundleInternal.hpp"

#include <libslic3r/Arrange.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/ModelArrange.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace orca::web {

bool ModelArrangeJob::available()
{
    return true;
}

namespace detail {
namespace {

constexpr std::size_t max_arrange_instances = 8192;
constexpr double pi = 3.14159265358979323846;

struct BaseTransform
{
    double offset_x_mm{0.0};
    double offset_y_mm{0.0};
    double rotation_z_radians{0.0};
};

struct ArrangeTarget
{
    std::size_t model_index{0};
    std::size_t object_index{0};
    std::size_t instance_index{0};
    BaseTransform base;
};

ModelArrangeResult failure(std::string message)
{
    ModelArrangeResult result;
    result.error = std::move(message);
    return result;
}

double normalized_rotation(double radians)
{
    while (radians > pi)
        radians -= 2.0 * pi;
    while (radians < -pi)
        radians += 2.0 * pi;
    return radians;
}

} // namespace

ModelArrangeResult arrange_models(const std::vector<ModelFile>& inputs, const ModelArrangeRequest& request)
{
    if (inputs.empty() || inputs.size() > 64 || request.model_ids.size() != inputs.size())
        return failure("Select between 1 and 64 models to arrange.");
    if (request.plate_id == 0)
        return failure("The active build plate is no longer available.");

    std::set<std::uint64_t> seen_ids;
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        if (inputs[index].id != request.model_ids[index] || inputs[index].plate_id != request.plate_id ||
            !seen_ids.emplace(inputs[index].id).second)
            return failure("The build plate changed before the models could be arranged.");
    }

    std::string config_error;
    Slic3r::DynamicPrintConfig config = profile_config(request.profiles, config_error);
    if (!config_error.empty())
        return failure(std::move(config_error));
    apply_plate_settings(config, request.plate_settings);

    const Slic3r::Points bed = Slic3r::get_bed_shape(config);
    if (bed.size() < 3)
        return failure("The selected printer profile does not define a printable bed.");

    Slic3r::ArrangeParams params;
    params.parallel = true;
    params.accuracy = 0.65f;
    params.allow_rotations = false;
    params.do_final_align = true;
    params.allow_multi_materials_on_same_plate = true;
    params.avoid_extrusion_cali_region = true;
    params.bed_shrink_x = 1.0f;
    params.bed_shrink_y = 1.0f;
    if (const auto* sequence =
            config.opt<Slic3r::ConfigOptionEnum<Slic3r::PrintSequence>>("print_sequence")) {
        params.is_seq_print = sequence->value == Slic3r::PrintSequence::ByObject;
    }
    if (params.is_seq_print) {
        params.bed_shrink_x = BED_SHRINK_SEQ_PRINT;
        params.bed_shrink_y = BED_SHRINK_SEQ_PRINT;
    }
    if (const auto* best_position = config.opt<Slic3r::ConfigOptionPoint>("best_object_pos"))
        params.align_center = best_position->value;
    params.clearance_height_to_rod = config.opt_float("extruder_clearance_height_to_rod");
    params.clearance_height_to_lid = config.opt_float("extruder_clearance_height_to_lid");
    params.clearance_dist_to_rod = config.opt_float("extruder_clearance_dist_to_rod");
    params.clearance_radius = config.opt_float("extruder_clearance_radius");
    params.nozzle_height = config.opt_float("nozzle_height");
    params.printable_height = config.opt_float("printable_height");

    std::vector<Slic3r::Model> models;
    models.reserve(inputs.size());
    std::vector<std::vector<std::vector<BaseTransform>>> base_transforms(inputs.size());
    for (std::size_t model_index = 0; model_index < inputs.size(); ++model_index) {
        Slic3r::Model model;
        try {
            model = Slic3r::Model::read_from_file(inputs[model_index].stored_path.string());
        } catch (const std::exception& error) {
            return failure(std::string("A selected model could not be loaded for arrangement: ") + error.what());
        }
        apply_model_primitives(model, inputs[model_index]);
        apply_model_transform(model, inputs[model_index].transform);

        auto& model_bases = base_transforms[model_index];
        model_bases.resize(model.objects.size());
        for (std::size_t object_index = 0; object_index < model.objects.size(); ++object_index) {
            const Slic3r::ModelObject* object = model.objects[object_index];
            if (object == nullptr)
                continue;
            auto& object_bases = model_bases[object_index];
            object_bases.reserve(object->instances.size());
            for (const Slic3r::ModelInstance* instance : object->instances) {
                if (instance == nullptr) {
                    object_bases.push_back({});
                    continue;
                }
                object_bases.push_back({instance->get_offset(Slic3r::Axis::X),
                                        instance->get_offset(Slic3r::Axis::Y),
                                        instance->get_rotation(Slic3r::Axis::Z)});
            }
        }
        models.push_back(std::move(model));
    }
    for (std::size_t model_index = 0; model_index < models.size(); ++model_index)
        apply_model_structure(models[model_index], inputs[model_index]);

    std::vector<ArrangeTarget> targets;
    std::vector<Slic3r::ArrangePolygon> polygons;
    for (std::size_t model_index = 0; model_index < models.size(); ++model_index) {
        Slic3r::Model& model = models[model_index];
        for (std::size_t object_index = 0; object_index < model.objects.size(); ++object_index) {
            Slic3r::ModelObject* object = model.objects[object_index];
            if (object == nullptr)
                continue;
            for (std::size_t instance_index = 0; instance_index < object->instances.size(); ++instance_index) {
                Slic3r::ModelInstance* instance = object->instances[instance_index];
                if (instance == nullptr || !instance->printable)
                    continue;
                if (polygons.size() >= max_arrange_instances)
                    return failure("The build plate contains more than 8192 printable instances and cannot be arranged at once.");

                Slic3r::ArrangePolygon polygon = Slic3r::get_instance_arrange_poly(instance, config);
                if (polygon.poly.contour.points.size() < 3 ||
                    std::any_of(polygon.poly.contour.points.begin(), polygon.poly.contour.points.end(),
                                [](const Slic3r::Point& point) {
                                    return !std::isfinite(Slic3r::unscale<double>(point.x())) ||
                                           !std::isfinite(Slic3r::unscale<double>(point.y()));
                                }))
                    return failure("A selected model has an invalid outline for arrangement.");

                polygon.itemid = static_cast<int>(polygons.size());
                polygons.push_back(std::move(polygon));
                targets.push_back({model_index, object_index, instance_index,
                                   base_transforms[model_index][object_index][instance_index]});
            }
        }
    }
    if (polygons.empty())
        return failure("No printable objects were found on this build plate.");

    Slic3r::ArrangePolygons fixed;
    Slic3r::arrangement::update_arrange_items(polygons, fixed, &config, params);
    Slic3r::arrangement::arrange(polygons, bed, params);

    ModelArrangeResult result;
    result.placements.reserve(polygons.size());
    for (std::size_t index = 0; index < polygons.size(); ++index) {
        const Slic3r::ArrangePolygon& polygon = polygons[index];
        if (polygon.bed_idx != 0)
            return failure("One or more models do not fit on the selected build plate.");

        const Slic3r::Vec2d final_offset = Slic3r::unscale(polygon.translation);
        const ArrangeTarget& target = targets[index];
        const double rotation_z_radians = normalized_rotation(polygon.rotation - target.base.rotation_z_radians);

        ModelArrangePlacement placement;
        placement.model_id = inputs[target.model_index].id;
        placement.object_index = target.object_index;
        placement.instance_index = target.instance_index;
        placement.offset_x_mm = final_offset.x() - target.base.offset_x_mm;
        placement.offset_y_mm = final_offset.y() - target.base.offset_y_mm;
        placement.rotation_z_degrees = rotation_z_radians * 180.0 / pi;
        const ModelInstanceState candidate{true, true, placement.offset_x_mm, placement.offset_y_mm,
                                           placement.rotation_z_degrees};
        if (!valid_model_instance_arrangement(candidate))
            return failure("The arranged placement is outside the supported bounds.");
        result.placements.push_back(placement);
    }

    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
