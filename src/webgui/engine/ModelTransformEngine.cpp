#include "ModelTransformEngine.hpp"

#include "model/SessionStore.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <string_view>

namespace orca::web::detail {

Slic3r::Model read_model_file(const std::string& path)
{
    return Slic3r::Model::read_from_file(
        path, nullptr, nullptr,
        Slic3r::LoadStrategy::AddDefaultInstances | Slic3r::LoadStrategy::LoadModel);
}

namespace {

void apply_model_config(Slic3r::ModelConfig& target, const NativeOverrideMap& config)
{
    Slic3r::ConfigSubstitutionContext context{Slic3r::ForwardCompatibilitySubstitutionRule::Disable};
    target.reset();
    for (const auto& [key, value] : config)
        target.set_deserialize(key, value, context);
}

void apply_part_kind(Slic3r::ModelVolume& volume, const std::string& kind)
{
    if (kind == "normal_part" || kind == "negative_part" || kind == "modifier_part" ||
        kind == "support_enforcer" || kind == "support_blocker")
        volume.set_type(Slic3r::ModelVolume::type_from_string(kind));
}

double primitive_angle_step(double radius)
{
    constexpr double pi = 3.14159265358979323846;
    const double step = 2.0 * std::acos(1.0 - std::min(1.0, 0.002 / radius));
    return std::clamp(step, 2.0 * pi / 720.0, 2.0 * pi / 16.0);
}

Slic3r::TriangleMesh primitive_mesh(const ModelPartState& part)
{
    const std::vector<double>& size = part.primitive_size;
    if (part.primitive_shape == "cube")
        return Slic3r::TriangleMesh(Slic3r::its_make_cube(size[0], size[1], size[2]));
    if (part.primitive_shape == "cylinder")
        return Slic3r::TriangleMesh(Slic3r::its_make_cylinder(0.5 * size[0], size[1], primitive_angle_step(0.5 * size[0])));
    if (part.primitive_shape == "sphere")
        return Slic3r::TriangleMesh(Slic3r::its_make_sphere(0.5 * size[0], primitive_angle_step(0.5 * size[0])));
    if (part.primitive_shape == "cone")
        return Slic3r::TriangleMesh(Slic3r::its_make_cone(0.5 * size[0], size[1], primitive_angle_step(0.5 * size[0])));
    if (part.primitive_shape == "torus") {
        const double tube_radius = 0.5 * size[1];
        const double radius = 0.5 * size[0] + tube_radius;
        return Slic3r::TriangleMesh(Slic3r::its_make_torus(radius, tube_radius,
                                                           primitive_angle_step(radius + tube_radius),
                                                           primitive_angle_step(tube_radius)));
    }
    return {};
}

} // namespace

void apply_model_transform(Slic3r::Model& model, const ModelTransform& transform)
{
    if (transform.is_identity())
        return;
    constexpr double pi = 3.14159265358979323846;
    const double x_radians = transform.rotation_x_degrees * pi / 180.0;
    const double y_radians = transform.rotation_y_degrees * pi / 180.0;
    const double z_radians = transform.rotation_z_degrees * pi / 180.0;
    for (Slic3r::ModelObject* object : model.objects) {
        if (transform.mirror_x)
            object->mirror(Slic3r::Axis::X);
        if (transform.mirror_y)
            object->mirror(Slic3r::Axis::Y);
        if (transform.mirror_z)
            object->mirror(Slic3r::Axis::Z);
        object->scale(transform.scale);
        object->rotate(x_radians, Slic3r::Axis::X);
        object->rotate(y_radians, Slic3r::Axis::Y);
        object->rotate(z_radians, Slic3r::Axis::Z);
        object->translate(transform.x_mm, transform.y_mm, transform.z_mm);
    }
}

void apply_model_primitives(Slic3r::Model& model, const ModelFile& input)
{
    for (std::size_t object_index = 0; object_index < model.objects.size(); ++object_index) {
        Slic3r::ModelObject* object = model.objects[object_index];
        if (object == nullptr || object_index >= input.objects.size())
            continue;
        const ModelObjectState& state_object = input.objects[object_index];
        if (std::none_of(state_object.parts.begin(), state_object.parts.end(), [](const ModelPartState& part) {
                return !part.primitive_shape.empty();
            }))
            continue;
        Slic3r::Vec3d center = object->raw_mesh_bounding_box().center();
        if (!std::isfinite(center.x()) || !std::isfinite(center.y()) || !std::isfinite(center.z()))
            center.setZero();

        constexpr double degrees_to_radians = 3.14159265358979323846 / 180.0;
        for (const ModelPartState& part : state_object.parts) {
            if (part.primitive_shape.empty())
                continue;
            if (!valid_model_primitive(part.primitive_shape, part.primitive_size, part.primitive_offset,
                                       part.primitive_rotation))
                throw std::runtime_error("Invalid primitive volume data.");
            Slic3r::TriangleMesh mesh = primitive_mesh(part);
            if (mesh.empty())
                throw std::runtime_error("Unsupported primitive volume shape.");
            Slic3r::ModelVolumeType type = Slic3r::ModelVolumeType::MODEL_PART;
            if (part.kind == "negative_part")
                type = Slic3r::ModelVolumeType::NEGATIVE_VOLUME;
            else if (part.kind == "modifier_part")
                type = Slic3r::ModelVolumeType::PARAMETER_MODIFIER;
            else if (part.kind == "support_blocker")
                type = Slic3r::ModelVolumeType::SUPPORT_BLOCKER;
            else if (part.kind == "support_enforcer")
                type = Slic3r::ModelVolumeType::SUPPORT_ENFORCER;
            Slic3r::ModelVolume* volume = object->add_volume(std::move(mesh), type);
            if (volume == nullptr)
                throw std::runtime_error("A primitive volume could not be added to the model.");
            volume->name = part.name;
            volume->set_rotation(Slic3r::Vec3d(part.primitive_rotation[0] * degrees_to_radians,
                                               part.primitive_rotation[1] * degrees_to_radians,
                                               part.primitive_rotation[2] * degrees_to_radians));
            volume->set_offset(center + Slic3r::Vec3d(part.primitive_offset[0], part.primitive_offset[1],
                                                     part.primitive_offset[2]));
        }
    }
}

void apply_model_structure(Slic3r::Model& model, const ModelFile& input)
{
    for (std::size_t object_index = 0; object_index < model.objects.size(); ++object_index) {
        Slic3r::ModelObject* object = model.objects[object_index];
        if (object == nullptr)
            continue;
        const ModelObjectState* state = object_index < input.objects.size() ? &input.objects[object_index] : nullptr;
        if (state != nullptr && state->instances.size() > object->instances.size()) {
            if (object->instances.empty())
                throw std::runtime_error("The model object has no base instance to repeat.");
            while (object->instances.size() < state->instances.size())
                object->add_instance(*object->instances.front());
            object->invalidate_bounding_box();
        }
        if (state != nullptr && !state->name.empty())
            object->name = state->name;
        if (state != nullptr && state->config_resolved)
            apply_model_config(object->config, state->config);
        if (state != nullptr && state->layer_profile_resolved) {
            if (state->layer_height_profile.empty())
                object->layer_height_profile.clear();
            else {
                std::vector<double> profile(state->layer_height_profile.begin(),
                                            state->layer_height_profile.end());
                object->layer_height_profile.set(std::move(profile));
            }
        }
        if (state != nullptr && state->brim_ears_resolved) {
            object->brim_points.clear();
            for (const ModelBrimEarState& ear : state->brim_ears) {
                if (!valid_model_brim_ear(ear))
                    throw std::runtime_error("Invalid brim ear data.");
                object->brim_points.emplace_back(
                    Slic3r::Vec3f(static_cast<float>(ear.position[0]),
                                  static_cast<float>(ear.position[1]),
                                  static_cast<float>(ear.position[2])),
                    static_cast<float>(ear.radius));
            }
        }
        if (state != nullptr && state->instances.size() == object->instances.size()) {
            object->printable = true;
            for (std::size_t instance_index = 0; instance_index < object->instances.size(); ++instance_index) {
                if (object->instances[instance_index] != nullptr)
                    object->instances[instance_index]->printable = state->instances[instance_index].printable;
            }
        } else if (state != nullptr || !input.printable) {
            const bool printable = state != nullptr ? state->printable : false;
            object->printable = printable;
            for (Slic3r::ModelInstance* instance : object->instances) {
                if (instance != nullptr)
                    instance->printable = printable;
            }
        }
        if (state != nullptr) {
            constexpr double degrees_to_radians = 3.14159265358979323846 / 180.0;
            for (std::size_t instance_index = 0;
                 instance_index < object->instances.size() && instance_index < state->instances.size();
                 ++instance_index) {
                Slic3r::ModelInstance* instance = object->instances[instance_index];
                const ModelInstanceState& instance_state = state->instances[instance_index];
                if (instance == nullptr)
                    continue;
                if (!valid_model_instance_arrangement(instance_state))
                    throw std::runtime_error("Invalid arranged instance data.");
                if (instance_state.arrange_offset_x_mm == 0.0 && instance_state.arrange_offset_y_mm == 0.0 &&
                    instance_state.arrange_rotation_z_degrees == 0.0)
                    continue;
                Slic3r::Vec3d offset = instance->get_offset();
                offset.x() += instance_state.arrange_offset_x_mm;
                offset.y() += instance_state.arrange_offset_y_mm;
                instance->set_offset(offset);
                instance->set_rotation(Slic3r::Axis::Z,
                                       instance->get_rotation(Slic3r::Axis::Z) +
                                           instance_state.arrange_rotation_z_degrees * degrees_to_radians);
                object->invalidate_bounding_box();
            }
        }
        if (state != nullptr) {
            for (std::size_t part_index = 0; part_index < object->volumes.size() && part_index < state->parts.size();
                 ++part_index) {
                Slic3r::ModelVolume* volume = object->volumes[part_index];
                if (volume == nullptr)
                    continue;
                apply_part_kind(*volume, state->parts[part_index].kind);
                if (!state->parts[part_index].name.empty())
                    volume->name = state->parts[part_index].name;
                if (state->parts[part_index].config_resolved)
                    apply_model_config(volume->config, state->parts[part_index].config);
            }
        }
    }
}

} // namespace orca::web::detail
