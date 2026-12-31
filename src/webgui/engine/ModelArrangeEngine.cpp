#include "ModelArrangeInternal.hpp"

#include "ModelTransformEngine.hpp"
#include "ProfileBundleInternal.hpp"

#include <libslic3r/Arrange.hpp>
#include <libslic3r/ClipperUtils.hpp>
#include <libslic3r/ExPolygon.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/ModelArrange.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/Polygon.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <numeric>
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
constexpr std::size_t max_fill_copies = 1024;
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

ModelFillBedResult fill_failure(std::string message)
{
    ModelFillBedResult result;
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

bool valid_arrange_outline(const Slic3r::ArrangePolygon& polygon)
{
    return polygon.poly.contour.points.size() >= 3 &&
           std::all_of(polygon.poly.contour.points.begin(), polygon.poly.contour.points.end(),
                       [](const Slic3r::Point& point) {
                           return std::isfinite(Slic3r::unscale<double>(point.x())) &&
                                  std::isfinite(Slic3r::unscale<double>(point.y()));
                       });
}

Slic3r::ArrangeParams make_arrange_params(const Slic3r::DynamicPrintConfig& config)
{
    Slic3r::ArrangeParams params;
    params.parallel = true;
    params.accuracy = 0.65f;
    params.allow_rotations = false;
    params.do_final_align = true;
    params.allow_multi_materials_on_same_plate = true;
    params.avoid_extrusion_cali_region = true;
    params.bed_shrink_x = 1.0f;
    params.bed_shrink_y = 1.0f;
    params.progressind = [](unsigned, std::string) {};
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
    return params;
}

std::string prepare_models_for_arrangement(
    const std::vector<ModelFile>& inputs,
    std::vector<Slic3r::Model>& models,
    std::vector<std::vector<std::vector<BaseTransform>>>& base_transforms)
{
    models.clear();
    models.reserve(inputs.size());
    base_transforms.assign(inputs.size(), {});
    for (std::size_t model_index = 0; model_index < inputs.size(); ++model_index) {
        Slic3r::Model model;
        try {
            model = read_model_file(inputs[model_index].stored_path.string());
        } catch (const std::exception& error) {
            return std::string("A selected model could not be loaded for arrangement: ") + error.what();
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
    return {};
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

    Slic3r::ArrangeParams params = make_arrange_params(config);

    std::vector<Slic3r::Model> models;
    std::vector<std::vector<std::vector<BaseTransform>>> base_transforms;
    if (std::string error = prepare_models_for_arrangement(inputs, models, base_transforms); !error.empty())
        return failure(std::move(error));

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
                if (!valid_arrange_outline(polygon))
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

ModelFillBedResult fill_bed_models(const std::vector<ModelFile>& inputs, const ModelFillBedRequest& request)
{
    if (inputs.empty() || inputs.size() > 64)
        return fill_failure("The active build plate has no models to repeat.");
    if (request.plate_id == 0 || request.template_model_id == 0)
        return fill_failure("Select one model and an active build plate before filling the bed.");

    std::set<std::uint64_t> seen_ids;
    for (const ModelFile& input : inputs) {
        if (input.plate_id != request.plate_id || !seen_ids.emplace(input.id).second)
            return fill_failure("The build plate changed before it could be filled.");
    }
    if (seen_ids.find(request.template_model_id) == seen_ids.end())
        return fill_failure("The selected model is no longer on the active build plate.");

    std::string config_error;
    Slic3r::DynamicPrintConfig config = profile_config(request.profiles, config_error);
    if (!config_error.empty())
        return fill_failure(std::move(config_error));
    apply_plate_settings(config, request.plate_settings);

    const Slic3r::Points bed = Slic3r::get_bed_shape(config);
    if (bed.size() < 3)
        return fill_failure("The selected printer profile does not define a printable bed.");
    Slic3r::ArrangeParams params = make_arrange_params(config);

    std::vector<Slic3r::Model> models;
    std::vector<std::vector<std::vector<BaseTransform>>> base_transforms;
    if (std::string error = prepare_models_for_arrangement(inputs, models, base_transforms); !error.empty())
        return fill_failure(std::move(error));

    std::vector<Slic3r::ArrangePolygon> fixed;
    bool template_found = false;
    std::size_t template_index = 0;
    ArrangeTarget template_target;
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
                if (fixed.size() >= max_arrange_instances)
                    return fill_failure("The build plate contains more than 8192 printable instances and cannot be filled at once.");

                Slic3r::ArrangePolygon polygon = Slic3r::get_instance_arrange_poly(instance, config);
                if (!valid_arrange_outline(polygon))
                    return fill_failure("A model on the build plate has an invalid outline for bed filling.");

                polygon.itemid = static_cast<int>(fixed.size());
                const ArrangeTarget target{model_index, object_index, instance_index,
                                           base_transforms[model_index][object_index][instance_index]};
                if (inputs[model_index].id == request.template_model_id && object_index == 0 && instance_index == 0) {
                    template_found = true;
                    template_index = fixed.size();
                    template_target = target;
                }
                fixed.push_back(std::move(polygon));
            }
        }
    }
    if (fixed.empty())
        return fill_failure("No printable objects were found on this build plate.");
    if (!template_found)
        return fill_failure("The selected model's first instance must be printable to fill the bed.");

    const BaseTransform& base = template_target.base;
    const double scale_squared = Slic3r::scaled<double>(1.0) * Slic3r::scaled<double>(1.0);
    const double fixed_area = std::accumulate(fixed.begin(), fixed.end(), 0.0,
                                              [scale_squared](double total, const Slic3r::ArrangePolygon& polygon) {
                                                  return total + polygon.poly.area() / scale_squared;
                                              });
    const Slic3r::ExPolygons inflated =
        Slic3r::offset_ex(fixed[template_index].poly, params.min_obj_distance / 2);
    const double item_area = (inflated.empty() ? fixed[template_index].poly.area()
                                               : inflated.front().area()) /
                             scale_squared;
    if (!std::isfinite(item_area) || item_area <= 0.0)
        return fill_failure("The selected model has no printable XY area.");

    const double bed_area = Slic3r::Polygon(bed).area() / scale_squared;
    const double available_area = bed_area - fixed_area;
    if (!std::isfinite(available_area) || available_area < item_area)
        return fill_failure("No additional copies of the selected model fit on the build plate.");

    const std::size_t requested_copies = std::min<std::size_t>(
        static_cast<std::size_t>(std::floor(available_area / item_area)), max_fill_copies);
    if (requested_copies == 0)
        return fill_failure("No additional copies of the selected model fit on the build plate.");

    Slic3r::ArrangePolygons copies;
    copies.reserve(requested_copies);
    for (std::size_t index = 0; index < requested_copies; ++index) {
        Slic3r::ArrangePolygon copy = fixed[template_index];
        copy.itemid = -1;
        copy.priority = 0;
        copy.bed_idx = 0;
        copy.setter = nullptr;
        copies.push_back(std::move(copy));
    }

    Slic3r::ArrangePolygons fixed_items = fixed;
    Slic3r::arrangement::update_arrange_params(params, &config, copies);
    Slic3r::arrangement::update_selected_items_inflation(copies, &config, params);
    Slic3r::arrangement::update_unselected_items_inflation(fixed_items, &config, params);
    Slic3r::arrangement::arrange(copies, fixed_items, bed, params);

    ModelFillBedResult result;
    result.copies.reserve(copies.size());
    for (const Slic3r::ArrangePolygon& copy : copies) {
        if (copy.bed_idx != 0)
            continue;
        const Slic3r::Vec2d final_offset = Slic3r::unscale(copy.translation);
        const double rotation_z_radians = normalized_rotation(copy.rotation - base.rotation_z_radians);
        ModelFillBedPlacement placement;
        placement.model_id = inputs[template_target.model_index].id;
        placement.object_index = template_target.object_index;
        placement.offset_x_mm = final_offset.x() - base.offset_x_mm;
        placement.offset_y_mm = final_offset.y() - base.offset_y_mm;
        placement.rotation_z_degrees = rotation_z_radians * 180.0 / pi;
        const ModelInstanceState candidate{true, true, placement.offset_x_mm, placement.offset_y_mm,
                                           placement.rotation_z_degrees};
        if (!valid_model_instance_arrangement(candidate))
            return fill_failure("A filled-bed placement is outside the supported bounds.");
        result.copies.push_back(placement);
    }
    if (result.copies.empty())
        return fill_failure("No additional copies of the selected model fit on the build plate.");

    result.success = true;
    return result;
}

} // namespace detail

} // namespace orca::web
