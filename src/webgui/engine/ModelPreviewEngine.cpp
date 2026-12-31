#include "ModelPreviewInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Model.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

namespace orca::web {

bool ModelPreviewJob::available()
{
    return true;
}

namespace detail {
namespace {

constexpr std::size_t max_preview_triangles = 300000;

void add_vertex(std::vector<float>& vertices, const Slic3r::Vec3f& point, const Slic3r::Vec3f& normal)
{
    vertices.insert(vertices.end(), {point.x(), point.y(), point.z(), normal.x(), normal.y(), normal.z()});
}

std::size_t append_mesh_triangles(std::vector<float>& vertices, const Slic3r::TriangleMesh& mesh,
                                  Slic3r::Vec3f& minimum, Slic3r::Vec3f& maximum)
{
    std::size_t count = 0;
    for (const auto& triangle : mesh.its.indices) {
        const Slic3r::Vec3f& p0 = mesh.its.vertices[triangle[0]];
        const Slic3r::Vec3f& p1 = mesh.its.vertices[triangle[1]];
        const Slic3r::Vec3f& p2 = mesh.its.vertices[triangle[2]];
        Slic3r::Vec3f normal = (p1 - p0).cross(p2 - p0);
        const float length = normal.norm();
        if (length > 1.0e-8f)
            normal /= length;
        else
            normal.setZero();
        add_vertex(vertices, p0, normal);
        add_vertex(vertices, p1, normal);
        add_vertex(vertices, p2, normal);
        minimum = minimum.cwiseMin(p0).cwiseMin(p1).cwiseMin(p2);
        maximum = maximum.cwiseMax(p0).cwiseMax(p1).cwiseMax(p2);
        ++count;
    }
    return count;
}

ModelPreviewResult preview_failure(std::string message)
{
    ModelPreviewResult result;
    result.error = std::move(message);
    return result;
}

std::string volume_kind(const Slic3r::ModelVolume& volume)
{
    if (volume.type() == Slic3r::ModelVolumeType::INVALID)
        return "normal_part";
    return Slic3r::ModelVolume::type_to_string(volume.type());
}

std::uint8_t modifier_kind(const Slic3r::ModelVolume& volume)
{
    switch (volume.type()) {
    case Slic3r::ModelVolumeType::NEGATIVE_VOLUME: return 1;
    case Slic3r::ModelVolumeType::PARAMETER_MODIFIER:
    case Slic3r::ModelVolumeType::PAINTED_MODIFIER: return 2;
    case Slic3r::ModelVolumeType::SUPPORT_BLOCKER: return 3;
    case Slic3r::ModelVolumeType::SUPPORT_ENFORCER: return 4;
    default: return 0;
    }
}

bool capture_model_config(const Slic3r::ModelConfig& source, NativeOverrideMap& output)
{
    output.clear();
    if (source.size() > 512)
        return false;
    NativeOverrideMap captured;
    for (auto entry = source.cbegin(); entry != source.cend(); ++entry) {
        const std::string& key = entry->first;
        if (key.empty() || key.size() > 128 ||
            !std::all_of(key.begin(), key.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
            }))
            return false;
        const std::string value = source.opt_serialize(key);
        if (value.size() > 16 * 1024 || value.find('\0') != std::string::npos)
            return false;
        captured.emplace(key, value);
    }
    output = std::move(captured);
    return true;
}

bool capture_layer_profile(const Slic3r::LayerHeightProfile& source, std::vector<double>& output)
{
    const std::vector<double> values = source.get();
    if (values.size() > 4096 || values.size() % 2 != 0 || values.size() == 2)
        return false;
    double previous_z = -1.0;
    for (std::size_t index = 0; index < values.size(); index += 2) {
        if (!std::isfinite(values[index]) || !std::isfinite(values[index + 1]) || values[index] < 0.0 ||
            values[index] > 1.0e6 || values[index] < previous_z || values[index + 1] <= 0.0 ||
            values[index + 1] > 1.0e6)
            return false;
        previous_z = values[index];
    }
    if (!values.empty() && values.front() != 0.0)
        return false;
    output.assign(values.begin(), values.end());
    return true;
}

ModelObjectState object_state(const Slic3r::ModelObject& object, const ModelObjectState* existing,
                              bool file_visible)
{
    ModelObjectState state;
    state.name = existing == nullptr || existing->name.empty() ? object.name : existing->name;
    state.instance_count = static_cast<std::uint32_t>(
        std::min<std::size_t>(object.instances.size(), std::numeric_limits<std::uint32_t>::max()));
    state.visible = existing == nullptr ? file_visible : existing->visible;
    state.printable = object.instances.empty() ? object.printable : false;
    state.instances.reserve(state.instance_count);
    for (std::size_t instance_index = 0; instance_index < state.instance_count; ++instance_index) {
        const Slic3r::ModelInstance* instance = object.instances[instance_index];
        ModelInstanceState instance_state;
        if (existing != nullptr && instance_index < existing->instances.size()) {
            instance_state = existing->instances[instance_index];
        } else {
            instance_state.visible = existing == nullptr ? file_visible : existing->visible;
            instance_state.printable = instance != nullptr && instance->printable;
        }
        state.printable = state.printable || instance_state.printable;
        state.instances.push_back(instance_state);
    }
    if (!state.instances.empty()) {
        state.visible = std::any_of(state.instances.begin(), state.instances.end(),
                                    [](const ModelInstanceState& instance) { return instance.visible; });
    }
    if (existing != nullptr && existing->config_resolved) {
        state.config_resolved = true;
        state.config = existing->config;
    } else {
        state.config_resolved = capture_model_config(object.config, state.config);
    }
    if (existing != nullptr && existing->layer_profile_resolved) {
        state.layer_profile_resolved = true;
        state.layer_height_profile = existing->layer_height_profile;
    } else {
        state.layer_profile_resolved = capture_layer_profile(object.layer_height_profile, state.layer_height_profile);
    }
    if (existing != nullptr && existing->brim_ears_resolved) {
        state.brim_ears_resolved = true;
        state.brim_ears = existing->brim_ears;
    } else {
        state.brim_ears_resolved = true;
        state.brim_ears.reserve(std::min(object.brim_points.size(), max_model_brim_ears));
        for (std::size_t index = 0; index < object.brim_points.size() && index < max_model_brim_ears; ++index) {
            const Slic3r::BrimPoint& point = object.brim_points[index];
            ModelBrimEarState ear;
            ear.position = {point.pos.x(), point.pos.y(), point.pos.z()};
            ear.radius = point.head_front_radius;
            if (valid_model_brim_ear(ear))
                state.brim_ears.push_back(ear);
        }
    }
    state.parts.reserve(object.volumes.size());
    for (std::size_t part_index = 0; part_index < object.volumes.size(); ++part_index) {
        const Slic3r::ModelVolume* volume = object.volumes[part_index];
        if (volume == nullptr)
            continue;
        ModelPartState part;
        part.name = volume->name;
        if (existing != nullptr && part_index < existing->parts.size()) {
            if (!existing->parts[part_index].name.empty())
                part.name = existing->parts[part_index].name;
            part.visible = existing->parts[part_index].visible;
            part.primitive_shape = existing->parts[part_index].primitive_shape;
            part.primitive_size = existing->parts[part_index].primitive_size;
            part.primitive_offset = existing->parts[part_index].primitive_offset;
            part.primitive_rotation = existing->parts[part_index].primitive_rotation;
            if (existing->parts[part_index].config_resolved) {
                part.config_resolved = true;
                part.config = existing->parts[part_index].config;
            } else {
                part.config_resolved = capture_model_config(volume->config, part.config);
            }
        } else {
            part.config_resolved = capture_model_config(volume->config, part.config);
        }
        part.kind = volume_kind(*volume);
        state.parts.push_back(std::move(part));
    }
    return state;
}

} // namespace

ModelPreviewResult read_model_preview(const std::vector<ModelFile>& inputs,
                                      const std::vector<std::array<double, 2>>& printable_area)
{
    if (inputs.empty())
        return preview_failure("Add a model to show it on the build plate.");

    try {
        ModelPreviewResult result;
        Slic3r::Vec3f      minimum = Slic3r::Vec3f::Constant(std::numeric_limits<float>::max());
        Slic3r::Vec3f      maximum = Slic3r::Vec3f::Constant(std::numeric_limits<float>::lowest());
        Slic3r::Vec3f      bed_minimum = Slic3r::Vec3f::Constant(std::numeric_limits<float>::max());
        Slic3r::Vec3f      bed_maximum = Slic3r::Vec3f::Constant(std::numeric_limits<float>::lowest());
        bool bed_valid = printable_area.size() >= 3;
        for (const auto& point : printable_area)
            bed_valid = bed_valid && std::isfinite(point[0]) && std::isfinite(point[1]);
        if (bed_valid) {
            for (const auto& point : printable_area) {
                const Slic3r::Vec3f vertex(static_cast<float>(point[0]), static_cast<float>(point[1]), 0.0f);
                minimum = minimum.cwiseMin(vertex);
                maximum = maximum.cwiseMax(vertex);
                bed_minimum = bed_minimum.cwiseMin(vertex);
                bed_maximum = bed_maximum.cwiseMax(vertex);
            }
            result.data.bed_center[0] = (bed_minimum.x() + bed_maximum.x()) * 0.5f;
            result.data.bed_center[1] = (bed_minimum.y() + bed_maximum.y()) * 0.5f;
            result.data.bed_minimum[0] = bed_minimum.x();
            result.data.bed_minimum[1] = bed_minimum.y();
            result.data.bed_maximum[0] = bed_maximum.x();
            result.data.bed_maximum[1] = bed_maximum.y();
            if (printable_area.size() == 4) {
                bool corners[4]{false, false, false, false};
                bool rectangle = true;
                for (const auto& point : printable_area) {
                    const bool on_min_x = std::abs(point[0] - bed_minimum.x()) < 1.0e-4;
                    const bool on_max_x = std::abs(point[0] - bed_maximum.x()) < 1.0e-4;
                    const bool on_min_y = std::abs(point[1] - bed_minimum.y()) < 1.0e-4;
                    const bool on_max_y = std::abs(point[1] - bed_maximum.y()) < 1.0e-4;
                    if ((!on_min_x && !on_max_x) || (!on_min_y && !on_max_y)) {
                        rectangle = false;
                        break;
                    }
                    corners[(on_max_x ? 1 : 0) + (on_max_y ? 2 : 0)] = true;
                }
                result.data.bed_rectangular = rectangle && corners[0] && corners[1] && corners[2] && corners[3];
            }
        }

        for (const ModelFile& input : inputs) {
            Slic3r::Model imported = read_model_file(input.stored_path.string());
            apply_model_primitives(imported, input);
            apply_model_transform(imported, input.transform);
            apply_model_structure(imported, input);

            ModelPreviewStructure structure;
            structure.model_id = input.id;
            structure.objects.reserve(imported.objects.size());
            for (std::size_t object_index = 0; object_index < imported.objects.size(); ++object_index) {
                const Slic3r::ModelObject* object = imported.objects[object_index];
                if (object == nullptr)
                    continue;
                const ModelObjectState* existing = object_index < input.objects.size()
                                                       ? &input.objects[object_index]
                                                       : nullptr;
                structure.objects.push_back(object_state(*object, existing, input.visible));
            }
            result.structures.push_back(std::move(structure));

            for (std::size_t object_index = 0; object_index < imported.objects.size(); ++object_index) {
                const Slic3r::ModelObject* object = imported.objects[object_index];
                if (object == nullptr)
                    continue;
                for (std::size_t instance_index = 0; instance_index < object->instances.size(); ++instance_index) {
                    const Slic3r::ModelInstance* instance = object->instances[instance_index];
                    if (instance == nullptr)
                        continue;
                    const Slic3r::Transform3d forward = instance->get_matrix();
                    const Slic3r::Transform3d inverse = forward.inverse();
                    ModelPreviewInstanceTransform transform;
                    transform.model_id = input.id;
                    transform.object_index = object_index;
                    transform.instance_index = instance_index;
                    for (std::size_t row = 0; row < 4; ++row) {
                        for (std::size_t column = 0; column < 4; ++column) {
                            transform.local_to_world[row * 4 + column] = forward(row, column);
                            transform.world_to_local[row * 4 + column] = inverse(row, column);
                        }
                    }
                    result.data.instance_transforms.push_back(transform);
                }
            }

            std::size_t input_triangles = 0;
            for (std::size_t object_index = 0; object_index < imported.objects.size(); ++object_index) {
                const Slic3r::ModelObject* object = imported.objects[object_index];
                if (object == nullptr || object_index >= result.structures.back().objects.size())
                    continue;
                const ModelObjectState& state = result.structures.back().objects[object_index];
                if (!state.visible)
                    continue;
                std::size_t visible_instance_count = 0;
                for (std::size_t instance_index = 0; instance_index < object->instances.size(); ++instance_index) {
                    if (instance_index >= state.instances.size() || state.instances[instance_index].visible)
                        ++visible_instance_count;
                }
                for (std::size_t part_index = 0; part_index < object->volumes.size(); ++part_index) {
                    const Slic3r::ModelVolume* volume = object->volumes[part_index];
                    if (volume == nullptr || part_index >= state.parts.size() ||
                        !state.parts[part_index].visible ||
                        (!volume->is_model_part() && modifier_kind(*volume) == 0))
                        continue;
                    input_triangles += volume->mesh().its.indices.size() * visible_instance_count;
                }
            }
            if (result.data.triangles + input_triangles > max_preview_triangles) {
                result.error = "The model is too complex for the interactive web preview. It can still be sliced.";
                return result;
            }

            const std::size_t first_vertex = result.data.vertices.size() / 6;
            result.data.model_ranges.push_back({});
            ModelPreviewRange& model_range = result.data.model_ranges.back();
            model_range.model_id = input.id;
            model_range.first_vertex = first_vertex;
            model_range.first_triangle = result.data.triangle_sources.size();
            result.data.triangles += input_triangles;
            Slic3r::Vec3f input_minimum = Slic3r::Vec3f::Constant(std::numeric_limits<float>::max());
            Slic3r::Vec3f input_maximum = Slic3r::Vec3f::Constant(std::numeric_limits<float>::lowest());

            for (std::size_t object_index = 0; object_index < imported.objects.size(); ++object_index) {
                const Slic3r::ModelObject* object = imported.objects[object_index];
                if (object == nullptr || object_index >= result.structures.back().objects.size())
                    continue;
                const ModelObjectState& state = result.structures.back().objects[object_index];
                if (!state.visible)
                    continue;
                for (std::size_t instance_index = 0; instance_index < object->instances.size(); ++instance_index) {
                    const Slic3r::ModelInstance* instance = object->instances[instance_index];
                    if (instance == nullptr)
                        continue;
                    if (instance_index < state.instances.size() && !state.instances[instance_index].visible)
                        continue;
                    for (std::size_t part_index = 0; part_index < object->volumes.size(); ++part_index) {
                        const Slic3r::ModelVolume* volume = object->volumes[part_index];
                        if (volume == nullptr || !volume->is_model_part() || part_index >= state.parts.size() ||
                            !state.parts[part_index].visible)
                            continue;
                        Slic3r::TriangleMesh mesh(volume->mesh());
                        mesh.transform(volume->get_matrix());
                        instance->transform_mesh(&mesh);
                        const std::size_t triangle_count =
                            append_mesh_triangles(result.data.vertices, mesh, input_minimum, input_maximum);
                        minimum = minimum.cwiseMin(input_minimum);
                        maximum = maximum.cwiseMax(input_maximum);
                        for (std::size_t triangle_index = 0; triangle_index < triangle_count; ++triangle_index) {
                            result.data.triangle_sources.push_back(
                                {input.id, object_index, part_index, instance_index, triangle_index});
                        }
                    }
                }
            }
            model_range.vertex_count = result.data.vertices.size() / 6 - first_vertex;

            std::size_t overlay_triangles = 0;
            const auto append_paint_facets = [&](const Slic3r::FacetsAnnotation& annotation,
                                                 Slic3r::EnforcerBlockerType facet_state,
                                                 ModelPaintKind kind, std::uint8_t paint_state,
                                                 std::uint8_t filament_slot, const Slic3r::ModelVolume& volume,
                                                 const Slic3r::ModelInstance& instance) {
                if (annotation.empty())
                    return;
                indexed_triangle_set facets = annotation.get_facets(volume, facet_state);
                if (facets.indices.empty() || overlay_triangles + facets.indices.size() > 150000)
                    return;
                Slic3r::TriangleMesh mesh(std::move(facets));
                mesh.transform(volume.get_matrix());
                instance.transform_mesh(&mesh);
                const std::size_t first_overlay = result.data.vertices.size() / 6;
                Slic3r::Vec3f overlay_min = Slic3r::Vec3f::Constant(std::numeric_limits<float>::max());
                Slic3r::Vec3f overlay_max = Slic3r::Vec3f::Constant(std::numeric_limits<float>::lowest());
                overlay_triangles +=
                    append_mesh_triangles(result.data.vertices, mesh, overlay_min, overlay_max);
                result.data.paint_ranges.push_back({first_overlay,
                                                    result.data.vertices.size() / 6 - first_overlay,
                                                    kind, paint_state, filament_slot, input.id});
            };

            for (std::size_t object_index = 0; object_index < imported.objects.size(); ++object_index) {
                const Slic3r::ModelObject* object = imported.objects[object_index];
                if (object == nullptr || object_index >= result.structures.back().objects.size())
                    continue;
                const ModelObjectState& state = result.structures.back().objects[object_index];
                if (!state.visible)
                    continue;
                for (std::size_t instance_index = 0; instance_index < object->instances.size(); ++instance_index) {
                    const Slic3r::ModelInstance* instance = object->instances[instance_index];
                    if (instance == nullptr ||
                        (instance_index < state.instances.size() && !state.instances[instance_index].visible))
                        continue;
                    for (std::size_t part_index = 0; part_index < object->volumes.size(); ++part_index) {
                        const Slic3r::ModelVolume* volume = object->volumes[part_index];
                        if (volume == nullptr || !volume->is_model_part() || part_index >= state.parts.size() ||
                            !state.parts[part_index].visible)
                            continue;
                        append_paint_facets(volume->supported_facets, Slic3r::EnforcerBlockerType::ENFORCER,
                                            ModelPaintKind::support, 1, 0, *volume, *instance);
                        append_paint_facets(volume->supported_facets, Slic3r::EnforcerBlockerType::BLOCKER,
                                            ModelPaintKind::support, 2, 0, *volume, *instance);
                        append_paint_facets(volume->seam_facets, Slic3r::EnforcerBlockerType::ENFORCER,
                                            ModelPaintKind::seam, 1, 0, *volume, *instance);
                        append_paint_facets(volume->seam_facets, Slic3r::EnforcerBlockerType::BLOCKER,
                                            ModelPaintKind::seam, 2, 0, *volume, *instance);
                        append_paint_facets(volume->fuzzy_skin_facets, Slic3r::EnforcerBlockerType::FUZZY_SKIN,
                                            ModelPaintKind::fuzzy_skin, 1, 0, *volume, *instance);
                        if (!volume->mmu_segmentation_facets.empty()) {
                            std::vector<indexed_triangle_set> per_type;
                            volume->mmu_segmentation_facets.get_facets(*volume, per_type);
                            for (std::size_t state_index = 1; state_index < per_type.size(); ++state_index) {
                                if (per_type[state_index].indices.empty() || state_index > 32 ||
                                    overlay_triangles + per_type[state_index].indices.size() > 150000)
                                    continue;
                                Slic3r::TriangleMesh mesh(std::move(per_type[state_index]));
                                mesh.transform(volume->get_matrix());
                                instance->transform_mesh(&mesh);
                                const std::size_t first_overlay = result.data.vertices.size() / 6;
                                Slic3r::Vec3f overlay_min =
                                    Slic3r::Vec3f::Constant(std::numeric_limits<float>::max());
                                Slic3r::Vec3f overlay_max =
                                    Slic3r::Vec3f::Constant(std::numeric_limits<float>::lowest());
                                overlay_triangles += append_mesh_triangles(result.data.vertices, mesh,
                                                                           overlay_min, overlay_max);
                                result.data.paint_ranges.push_back(
                                    {first_overlay, result.data.vertices.size() / 6 - first_overlay,
                                     ModelPaintKind::filament, static_cast<std::uint8_t>(state_index),
                                     static_cast<std::uint8_t>(state_index), input.id});
                            }
                        }
                    }
                }
            }

            for (std::size_t object_index = 0; object_index < imported.objects.size(); ++object_index) {
                const Slic3r::ModelObject* object = imported.objects[object_index];
                if (object == nullptr || object_index >= result.structures.back().objects.size())
                    continue;
                const ModelObjectState& state = result.structures.back().objects[object_index];
                if (!state.visible)
                    continue;
                for (std::size_t instance_index = 0; instance_index < object->instances.size(); ++instance_index) {
                    const Slic3r::ModelInstance* instance = object->instances[instance_index];
                    if (instance == nullptr ||
                        (instance_index < state.instances.size() && !state.instances[instance_index].visible))
                        continue;
                    for (std::size_t part_index = 0; part_index < object->volumes.size(); ++part_index) {
                        const Slic3r::ModelVolume* volume = object->volumes[part_index];
                        if (volume == nullptr || part_index >= state.parts.size() ||
                            !state.parts[part_index].visible)
                            continue;
                        const std::uint8_t kind = modifier_kind(*volume);
                        if (kind == 0)
                            continue;
                        Slic3r::TriangleMesh mesh(volume->mesh());
                        mesh.transform(volume->get_matrix());
                        instance->transform_mesh(&mesh);
                        const std::size_t first_modifier_vertex = result.data.vertices.size() / 6;
                        for (const auto& triangle : mesh.its.indices) {
                            const Slic3r::Vec3f& p0 = mesh.its.vertices[triangle[0]];
                            const Slic3r::Vec3f& p1 = mesh.its.vertices[triangle[1]];
                            const Slic3r::Vec3f& p2 = mesh.its.vertices[triangle[2]];
                            Slic3r::Vec3f normal = (p1 - p0).cross(p2 - p0);
                            const float length = normal.norm();
                            if (length > 1.0e-8f)
                                normal /= length;
                            else
                                normal.setZero();
                            add_vertex(result.data.vertices, p0, normal);
                            add_vertex(result.data.vertices, p1, normal);
                            add_vertex(result.data.vertices, p2, normal);
                            minimum = minimum.cwiseMin(p0).cwiseMin(p1).cwiseMin(p2);
                            maximum = maximum.cwiseMax(p0).cwiseMax(p1).cwiseMax(p2);
                            input_minimum = input_minimum.cwiseMin(p0).cwiseMin(p1).cwiseMin(p2);
                            input_maximum = input_maximum.cwiseMax(p0).cwiseMax(p1).cwiseMax(p2);
                        }
                        if (!mesh.empty()) {
                            result.data.modifier_ranges.push_back(
                                {first_modifier_vertex,
                                 result.data.vertices.size() / 6 - first_modifier_vertex,
                                 static_cast<std::uint8_t>(kind), input.id, object_index,
                                 part_index, instance_index});
                        }
                    }
                }
            }
            if (input_triangles > 0) {
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    result.data.model_ranges.back().minimum[axis] = input_minimum[axis];
                    result.data.model_ranges.back().maximum[axis] = input_maximum[axis];
                }
            }
        }
        if (result.data.triangles == 0) {
            const bool hidden = std::any_of(result.structures.begin(), result.structures.end(),
                                            [](const ModelPreviewStructure& structure) {
                                                return std::any_of(structure.objects.begin(), structure.objects.end(),
                                                                   [](const ModelObjectState& object) {
                                                                       return !object.visible ||
                                                                              std::any_of(object.parts.begin(),
                                                                                          object.parts.end(),
                                                                                          [](const ModelPartState& part) {
                                                                                              return !part.visible;
                                                                                          });
                                                                   });
                                            });
            result.error = hidden ? "All visible model parts are hidden. Enable an object or part to display it."
                                  : "The selected files did not contain displayable geometry.";
            return result;
        }

        if (bed_valid) {
            const Slic3r::Vec3f normal(0.0f, 0.0f, 1.0f);
            result.data.bed_first_vertex = result.data.vertices.size() / 6;
            auto bed_vertex = [&](const std::array<double, 2>& point) {
                return Slic3r::Vec3f(static_cast<float>(point[0]), static_cast<float>(point[1]), -0.05f);
            };
            for (std::size_t index = 1; index + 1 < printable_area.size(); ++index) {
                add_vertex(result.data.vertices, bed_vertex(printable_area.front()), normal);
                add_vertex(result.data.vertices, bed_vertex(printable_area[index]), normal);
                add_vertex(result.data.vertices, bed_vertex(printable_area[index + 1]), normal);
            }
            result.data.bed_vertex_count = result.data.vertices.size() / 6 - result.data.bed_first_vertex;
        }

        const Slic3r::Vec3f center = (minimum + maximum) * 0.5f;
        const Slic3r::Vec3f extent = maximum - minimum;
        result.data.center[0] = center.x();
        result.data.center[1] = center.y();
        result.data.center[2] = center.z();
        result.data.radius  = std::max(extent.norm() * 0.5f, 1.0f);
        result.success = true;
        return result;
    } catch (const std::exception& error) {
        return preview_failure(error.what());
    }
}

} // namespace detail

} // namespace orca::web
