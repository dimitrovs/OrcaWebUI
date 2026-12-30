#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace orca::web {

struct ModelTransform
{
    double x_mm{0.0};
    double y_mm{0.0};
    double z_mm{0.0};
    double rotation_x_degrees{0.0};
    double rotation_y_degrees{0.0};
    double rotation_z_degrees{0.0};
    double scale{1.0};
    bool   mirror_x{false};
    bool   mirror_y{false};
    bool   mirror_z{false};

    bool is_identity() const
    {
        return x_mm == 0.0 && y_mm == 0.0 && z_mm == 0.0 && rotation_x_degrees == 0.0 &&
               rotation_y_degrees == 0.0 && rotation_z_degrees == 0.0 && scale == 1.0 && !mirror_x &&
               !mirror_y && !mirror_z;
    }
};

using ModelRotationMatrix = std::array<double, 9>;

inline ModelRotationMatrix model_rotation_multiply(const ModelRotationMatrix& left,
                                                   const ModelRotationMatrix& right)
{
    ModelRotationMatrix result{};
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t column = 0; column < 3; ++column) {
            for (std::size_t index = 0; index < 3; ++index)
                result[row * 3 + column] += left[row * 3 + index] * right[index * 3 + column];
        }
    }
    return result;
}

inline std::array<double, 3> model_rotated_vector(const ModelRotationMatrix& rotation,
                                                  const std::array<double, 3>& vector)
{
    return {rotation[0] * vector[0] + rotation[1] * vector[1] + rotation[2] * vector[2],
            rotation[3] * vector[0] + rotation[4] * vector[1] + rotation[5] * vector[2],
            rotation[6] * vector[0] + rotation[7] * vector[1] + rotation[8] * vector[2]};
}

inline ModelRotationMatrix model_orientation_matrix(const ModelTransform& transform)
{
    constexpr double pi = 3.14159265358979323846;
    const double rx = transform.rotation_x_degrees * pi / 180.0;
    const double ry = transform.rotation_y_degrees * pi / 180.0;
    const double rz = transform.rotation_z_degrees * pi / 180.0;
    const double sx = std::sin(rx), cx = std::cos(rx);
    const double sy = std::sin(ry), cy = std::cos(ry);
    const double sz = std::sin(rz), cz = std::cos(rz);
    return {cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx,
            sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx,
            -sy,     cy * sx,                cy * cx};
}

inline double model_normalized_degrees(double degrees)
{
    double value = std::fmod(degrees, 360.0);
    if (value >= 180.0)
        value -= 360.0;
    else if (value < -180.0)
        value += 360.0;
    return value;
}

inline std::optional<std::array<double, 3>> model_extract_euler_angles(const ModelRotationMatrix& rotation)
{
    if (!std::all_of(rotation.begin(), rotation.end(), [](double value) { return std::isfinite(value); }))
        return std::nullopt;
    constexpr double radians_to_degrees = 180.0 / 3.14159265358979323846;
    const double cy = std::hypot(rotation[0], rotation[3]);
    const double ry = std::atan2(-rotation[6], cy);
    double rx = 0.0;
    double rz = 0.0;
    if (cy > 1.0e-9) {
        rx = std::atan2(rotation[7], rotation[8]);
        rz = std::atan2(rotation[3], rotation[0]);
    } else if (rotation[6] < 0.0) {
        rx = std::atan2(rotation[1], rotation[4]);
    } else {
        rx = std::atan2(-rotation[1], rotation[4]);
    }
    return std::array<double, 3>{model_normalized_degrees(rx * radians_to_degrees),
                                 model_normalized_degrees(ry * radians_to_degrees),
                                 model_normalized_degrees(rz * radians_to_degrees)};
}

inline std::optional<ModelRotationMatrix> model_face_down_rotation(const std::array<double, 3>& normal)
{
    const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
    if (!std::isfinite(length) || length < 1.0e-9)
        return std::nullopt;
    const std::array<double, 3> n{normal[0] / length, normal[1] / length, normal[2] / length};
    const double cosine = std::clamp(-n[2], -1.0, 1.0);
    const std::array<double, 3> cross{-n[1], n[0], 0.0};
    const double sine = std::sqrt(cross[0] * cross[0] + cross[1] * cross[1]);
    if (sine < 1.0e-9) {
        if (cosine > 0.0)
            return ModelRotationMatrix{1, 0, 0, 0, 1, 0, 0, 0, 1};
        return ModelRotationMatrix{1, 0, 0, 0, -1, 0, 0, 0, -1};
    }
    const double ax = cross[0] / sine;
    const double ay = cross[1] / sine;
    const double az = 0.0;
    const double one_minus = 1.0 - cosine;
    return ModelRotationMatrix{
        cosine + one_minus * ax * ax,       one_minus * ax * ay - sine * az, one_minus * ax * az + sine * ay,
        one_minus * ax * ay + sine * az,    cosine + one_minus * ay * ay,      one_minus * ay * az - sine * ax,
        one_minus * ax * az - sine * ay,    one_minus * ay * az + sine * ax,   cosine + one_minus * az * az};
}

inline std::optional<ModelTransform> with_model_world_rotation(const ModelTransform& transform,
                                                               const ModelRotationMatrix& world_rotation,
                                                               const std::array<double, 3>& pivot)
{
    const ModelRotationMatrix rotated = model_rotation_multiply(world_rotation, model_orientation_matrix(transform));
    const auto angles = model_extract_euler_angles(rotated);
    if (!angles)
        return std::nullopt;
    ModelTransform updated = transform;
    updated.rotation_x_degrees = (*angles)[0];
    updated.rotation_y_degrees = (*angles)[1];
    updated.rotation_z_degrees = model_normalized_degrees((*angles)[2]);
    const std::array<double, 3> offset = model_rotated_vector(
        world_rotation, {transform.x_mm - pivot[0], transform.y_mm - pivot[1], transform.z_mm - pivot[2]});
    updated.x_mm = pivot[0] + offset[0];
    updated.y_mm = pivot[1] + offset[1];
    updated.z_mm = pivot[2] + offset[2];
    return updated;
}

inline bool same_model_transform(const ModelTransform& left, const ModelTransform& right)
{
    return left.x_mm == right.x_mm && left.y_mm == right.y_mm && left.z_mm == right.z_mm &&
           left.rotation_x_degrees == right.rotation_x_degrees &&
           left.rotation_y_degrees == right.rotation_y_degrees &&
           left.rotation_z_degrees == right.rotation_z_degrees && left.scale == right.scale &&
           left.mirror_x == right.mirror_x && left.mirror_y == right.mirror_y && left.mirror_z == right.mirror_z;
}

inline std::optional<ModelTransform> with_model_rotation_on_bed(
    const ModelTransform& transform, const ModelRotationMatrix& world_rotation,
    const std::array<double, 3>& pivot, const std::vector<float>& preview_vertices,
    std::size_t first_vertex, std::size_t vertex_count)
{
    auto updated = with_model_world_rotation(transform, world_rotation, pivot);
    if (!updated)
        return std::nullopt;
    const std::size_t total_vertices = preview_vertices.size() / 6;
    if (first_vertex > total_vertices || vertex_count > total_vertices - first_vertex)
        return std::nullopt;
    const std::array<double, 3> old_origin{transform.x_mm, transform.y_mm, transform.z_mm};
    double minimum_z = std::numeric_limits<double>::infinity();
    const std::size_t end = first_vertex + vertex_count;
    for (std::size_t vertex = first_vertex; vertex < end; ++vertex) {
        const std::size_t offset = vertex * 6;
        const std::array<double, 3> relative{preview_vertices[offset] - old_origin[0],
                                              preview_vertices[offset + 1] - old_origin[1],
                                              preview_vertices[offset + 2] - old_origin[2]};
        minimum_z = std::min(minimum_z,
                             updated->z_mm + model_rotated_vector(world_rotation, relative)[2]);
    }
    if (!std::isfinite(minimum_z))
        return std::nullopt;
    updated->z_mm -= minimum_z;
    return updated;
}

inline ModelTransform with_model_bottom_on_bed(ModelTransform transform, double minimum_z)
{
    transform.z_mm -= minimum_z;
    return transform;
}

inline ModelTransform with_model_rotated_z(ModelTransform transform, double degrees)
{
    transform.rotation_z_degrees = std::fmod(transform.rotation_z_degrees + degrees, 360.0);
    if (transform.rotation_z_degrees < 0.0)
        transform.rotation_z_degrees += 360.0;
    return transform;
}

inline ModelTransform with_model_rotated_about_z(ModelTransform transform, double degrees,
                                                 const std::array<double, 3>& pivot)
{
    constexpr double pi = 3.14159265358979323846;
    const double radians = degrees * pi / 180.0;
    const double cosine = std::cos(radians);
    const double sine = std::sin(radians);
    const double dx = transform.x_mm - pivot[0];
    const double dy = transform.y_mm - pivot[1];
    transform.x_mm = pivot[0] + cosine * dx - sine * dy;
    transform.y_mm = pivot[1] + sine * dx + cosine * dy;
    return with_model_rotated_z(transform, degrees);
}

inline ModelTransform with_model_scaled_about(ModelTransform transform, double factor,
                                              const std::array<double, 3>& pivot)
{
    transform.x_mm = pivot[0] + factor * (transform.x_mm - pivot[0]);
    transform.y_mm = pivot[1] + factor * (transform.y_mm - pivot[1]);
    transform.z_mm = pivot[2] + factor * (transform.z_mm - pivot[2]);
    transform.scale *= factor;
    return transform;
}

inline ModelTransform with_model_centered_on_bed(ModelTransform transform, double minimum_x, double maximum_x,
                                                 double minimum_y, double maximum_y, double bed_center_x,
                                                 double bed_center_y)
{
    transform.x_mm += bed_center_x - (minimum_x + maximum_x) * 0.5;
    transform.y_mm += bed_center_y - (minimum_y + maximum_y) * 0.5;
    return transform;
}

inline std::optional<ModelTransform> with_model_fitted_on_bed(
    const ModelTransform& transform, double minimum_x, double maximum_x, double minimum_y, double maximum_y,
    double minimum_z, double bed_minimum_x, double bed_maximum_x, double bed_minimum_y, double bed_maximum_y)
{
    const double model_width = maximum_x - minimum_x;
    const double model_height = maximum_y - minimum_y;
    const double bed_width = bed_maximum_x - bed_minimum_x;
    const double bed_height = bed_maximum_y - bed_minimum_y;
    if (model_width <= 0.0 || model_height <= 0.0 || bed_width <= 0.0 || bed_height <= 0.0)
        return std::nullopt;
    const double factor = std::min(bed_width / model_width, bed_height / model_height);
    if (factor <= 0.0 || transform.scale * factor > 1000.0)
        return std::nullopt;

    ModelTransform fitted = transform;
    fitted.scale *= factor;
    fitted.x_mm = (bed_minimum_x + bed_maximum_x) * 0.5 -
                  factor * (((minimum_x + maximum_x) * 0.5) - transform.x_mm);
    fitted.y_mm = (bed_minimum_y + bed_maximum_y) * 0.5 -
                  factor * (((minimum_y + maximum_y) * 0.5) - transform.y_mm);
    fitted.z_mm = -factor * (minimum_z - transform.z_mm);
    return fitted;
}

struct ModelTransformInput
{
    std::string x;
    std::string y;
    std::string z;
    std::string rotation_z;
    std::string scale;
    std::string rotation_x{"0"};
    std::string rotation_y{"0"};
    std::string mirror_x{"false"};
    std::string mirror_y{"false"};
    std::string mirror_z{"false"};
};

struct ParsedModelTransform
{
    bool           ok{false};
    std::string    error;
    ModelTransform transform;
};

ParsedModelTransform parse_model_transform(const ModelTransformInput& input);

struct ModelTransformDeltaInput
{
    std::string x{"0"};
    std::string y{"0"};
    std::string z{"0"};
    std::string rotation_x{"0"};
    std::string rotation_y{"0"};
    std::string rotation_z{"0"};
    std::string scale{"1"};
    std::string mirror_x{"false"};
    std::string mirror_y{"false"};
    std::string mirror_z{"false"};
};

struct ModelTransformDelta
{
    double x_mm{0.0};
    double y_mm{0.0};
    double z_mm{0.0};
    double rotation_x_degrees{0.0};
    double rotation_y_degrees{0.0};
    double rotation_z_degrees{0.0};
    double scale{1.0};
    bool   mirror_x{false};
    bool   mirror_y{false};
    bool   mirror_z{false};
};

struct ParsedModelTransformDelta
{
    bool                 ok{false};
    std::string          error;
    ModelTransformDelta  delta;
};

ParsedModelTransformDelta parse_model_transform_delta(const ModelTransformDeltaInput& input);
std::optional<ModelTransform> with_model_transform_delta(const ModelTransform& transform,
                                                         const ModelTransformDelta& delta);

} // namespace orca::web
