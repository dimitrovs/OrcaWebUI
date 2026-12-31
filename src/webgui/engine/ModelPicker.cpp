#include "ModelPicker.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace orca::web {
namespace {

using Vec3 = std::array<double, 3>;

struct Ray
{
    Vec3 origin{};
    Vec3 direction{};
    double maximum_distance{0.0};
};

Vec3 subtract(const Vec3& left, const Vec3& right)
{
    return {left[0] - right[0], left[1] - right[1], left[2] - right[2]};
}

Vec3 cross(const Vec3& left, const Vec3& right)
{
    return {left[1] * right[2] - left[2] * right[1], left[2] * right[0] - left[0] * right[2],
            left[0] * right[1] - left[1] * right[0]};
}

double dot(const Vec3& left, const Vec3& right)
{
    return left[0] * right[0] + left[1] * right[1] + left[2] * right[2];
}

bool finite_matrix(const ModelPickMatrix4& matrix)
{
    return std::all_of(matrix.begin(), matrix.end(), [](double value) { return std::isfinite(value); });
}

bool invert4(const ModelPickMatrix4& matrix, ModelPickMatrix4& inverse)
{
    if (!finite_matrix(matrix))
        return false;

    double rows[4][8]{};
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            rows[row][column] = matrix[column * 4 + row];
            rows[row][column + 4] = row == column ? 1.0 : 0.0;
        }
    }

    for (std::size_t column = 0; column < 4; ++column) {
        std::size_t pivot = column;
        for (std::size_t row = column + 1; row < 4; ++row) {
            if (std::abs(rows[row][column]) > std::abs(rows[pivot][column]))
                pivot = row;
        }
        if (std::abs(rows[pivot][column]) < 1.0e-12)
            return false;
        if (pivot != column) {
            for (std::size_t index = 0; index < 8; ++index)
                std::swap(rows[pivot][index], rows[column][index]);
        }
        const double divisor = rows[column][column];
        for (double& value : rows[column])
            value /= divisor;
        for (std::size_t row = 0; row < 4; ++row) {
            if (row == column)
                continue;
            const double factor = rows[row][column];
            for (std::size_t index = 0; index < 8; ++index)
                rows[row][index] -= factor * rows[column][index];
        }
    }

    for (std::size_t column = 0; column < 4; ++column) {
        for (std::size_t row = 0; row < 4; ++row) {
            inverse[column * 4 + row] = rows[row][column + 4];
            if (!std::isfinite(inverse[column * 4 + row]))
                return false;
        }
    }
    return true;
}

ModelPickMatrix4 multiply(const ModelPickMatrix4& left, const ModelPickMatrix4& right)
{
    ModelPickMatrix4 result{};
    for (std::size_t column = 0; column < 4; ++column) {
        for (std::size_t row = 0; row < 4; ++row) {
            for (std::size_t index = 0; index < 4; ++index)
                result[column * 4 + row] += left[index * 4 + row] * right[column * 4 + index];
        }
    }
    return result;
}

bool transform_and_divide(const ModelPickMatrix4& matrix, const double point[4], Vec3& output)
{
    double transformed[4]{};
    for (std::size_t row = 0; row < 4; ++row) {
        transformed[row] = matrix[row] * point[0] + matrix[4 + row] * point[1] + matrix[8 + row] * point[2] +
                           matrix[12 + row] * point[3];
    }
    if (!std::isfinite(transformed[3]) || std::abs(transformed[3]) < 1.0e-12)
        return false;
    output = {transformed[0] / transformed[3], transformed[1] / transformed[3],
              transformed[2] / transformed[3]};
    return std::all_of(output.begin(), output.end(), [](double value) { return std::isfinite(value); });
}

bool make_ray(const ModelPickMatrix4& camera, const ModelPickMatrix4& projection, double viewport_width,
              double viewport_height, double pixel_x, double pixel_y, Ray& ray)
{
    if (!std::isfinite(viewport_width) || !std::isfinite(viewport_height) || viewport_width <= 0.0 ||
        viewport_height <= 0.0 || !std::isfinite(pixel_x) || !std::isfinite(pixel_y) || pixel_x < 0.0 ||
        pixel_y < 0.0 || pixel_x >= viewport_width || pixel_y >= viewport_height)
        return false;

    const ModelPickMatrix4 clip = multiply(projection, camera);
    ModelPickMatrix4 inverse;
    if (!invert4(clip, inverse))
        return false;

    const double ndc_x = 2.0 * (pixel_x + 0.5) / viewport_width - 1.0;
    const double ndc_y = 1.0 - 2.0 * (pixel_y + 0.5) / viewport_height;
    const double near_clip[4]{ndc_x, ndc_y, -1.0, 1.0};
    const double far_clip[4]{ndc_x, ndc_y, 1.0, 1.0};
    Vec3 near_point;
    Vec3 far_point;
    if (!transform_and_divide(inverse, near_clip, near_point) ||
        !transform_and_divide(inverse, far_clip, far_point))
        return false;

    const Vec3 direction = subtract(far_point, near_point);
    const double length = std::sqrt(dot(direction, direction));
    if (!std::isfinite(length) || length < 1.0e-12)
        return false;
    ray.origin = near_point;
    ray.direction = {direction[0] / length, direction[1] / length, direction[2] / length};
    ray.maximum_distance = length;
    return true;
}

bool triangle_distance(const Vec3& origin, const Vec3& direction, const Vec3& first, const Vec3& second,
                       const Vec3& third, double& distance)
{
    const Vec3 edge1 = subtract(second, first);
    const Vec3 edge2 = subtract(third, first);
    const Vec3 perpendicular = cross(direction, edge2);
    const double determinant = dot(edge1, perpendicular);
    if (std::abs(determinant) < 1.0e-12)
        return false;

    const double inverse = 1.0 / determinant;
    const Vec3 origin_delta = subtract(origin, first);
    const double u = dot(origin_delta, perpendicular) * inverse;
    if (u < -1.0e-9 || u > 1.0 + 1.0e-9)
        return false;

    const Vec3 second_cross = cross(origin_delta, edge1);
    const double v = dot(direction, second_cross) * inverse;
    if (v < -1.0e-9 || u + v > 1.0 + 1.0e-9)
        return false;

    const double candidate = dot(edge2, second_cross) * inverse;
    if (candidate <= 1.0e-9 || !std::isfinite(candidate))
        return false;
    distance = candidate;
    return true;
}

Vec3 vertex_at(const ModelPreviewData& data, std::size_t vertex)
{
    const std::size_t offset = vertex * 6;
    return {data.vertices[offset], data.vertices[offset + 1], data.vertices[offset + 2]};
}

bool hit_range(const ModelPreviewData& data, const Ray& ray, std::size_t first_vertex, std::size_t vertex_count,
               double& distance, Vec3& position, Vec3& normal, std::size_t* triangle_index = nullptr)
{
    const std::size_t total_vertices = data.vertices.size() / 6;
    if (first_vertex > total_vertices || vertex_count > total_vertices - first_vertex)
        return false;
    const std::size_t end = first_vertex + vertex_count;
    double nearest = std::numeric_limits<double>::infinity();
    Vec3 nearest_first{};
    Vec3 nearest_second{};
    Vec3 nearest_third{};
    std::size_t nearest_triangle = 0;
    for (std::size_t vertex = first_vertex; vertex + 2 < end; vertex += 3) {
        const Vec3 first = vertex_at(data, vertex);
        const Vec3 second = vertex_at(data, vertex + 1);
        const Vec3 third = vertex_at(data, vertex + 2);
        double candidate = 0.0;
        if (!triangle_distance(ray.origin, ray.direction, first, second, third, candidate))
            continue;
        if (candidate > ray.maximum_distance + 1.0e-9)
            continue;
        if (candidate < nearest) {
            nearest = candidate;
            nearest_first = first;
            nearest_second = second;
            nearest_third = third;
            nearest_triangle = (vertex - first_vertex) / 3;
        }
    }
    if (!std::isfinite(nearest))
        return false;
    distance = nearest;
    position = {ray.origin[0] + ray.direction[0] * nearest, ray.origin[1] + ray.direction[1] * nearest,
                ray.origin[2] + ray.direction[2] * nearest};
    Vec3 geometric_normal = cross(subtract(nearest_second, nearest_first), subtract(nearest_third, nearest_first));
    const double length = std::sqrt(dot(geometric_normal, geometric_normal));
    normal = length > 1.0e-12 ? Vec3{geometric_normal[0] / length, geometric_normal[1] / length,
                                     geometric_normal[2] / length}
                              : Vec3{0.0, 0.0, 0.0};
    if (triangle_index)
        *triangle_index = nearest_triangle;
    return true;
}

} // namespace

std::optional<ModelPickHit> pick_model(const ModelPreviewData& data, const ModelPickMatrix4& camera,
                                       const ModelPickMatrix4& projection, double viewport_width,
                                       double viewport_height, double pixel_x, double pixel_y)
{
    Ray ray;
    if (!make_ray(camera, projection, viewport_width, viewport_height, pixel_x, pixel_y, ray))
        return std::nullopt;

    double best_distance = std::numeric_limits<double>::infinity();
    std::optional<ModelPickHit> modifier_hit;
    for (const ModelPreviewModifierRange& range : data.modifier_ranges) {
        double distance = 0.0;
        Vec3 position;
        Vec3 normal;
        if (!hit_range(data, ray, range.first_vertex, range.vertex_count, distance, position, normal) ||
            distance >= best_distance)
            continue;
        best_distance = distance;
        modifier_hit = ModelPickHit{range.model_id, range.object_index, range.part_index, range.instance_index,
                                    0, range.kind, distance};
        modifier_hit->position = position;
        modifier_hit->normal = normal;
        modifier_hit->camera_position = ray.origin;
    }
    if (modifier_hit)
        return modifier_hit;

    best_distance = std::numeric_limits<double>::infinity();
    std::optional<ModelPickHit> model_hit;
    for (const ModelPreviewRange& range : data.model_ranges) {
        double distance = 0.0;
        Vec3 position;
        Vec3 normal;
        std::size_t local_triangle = 0;
        if (!hit_range(data, ray, range.first_vertex, range.vertex_count, distance, position, normal,
                       &local_triangle) ||
            distance >= best_distance)
            continue;
        best_distance = distance;
        ModelPickHit hit{range.model_id, 0, 0, 0, local_triangle, 0, distance};
        if (range.first_triangle + local_triangle < data.triangle_sources.size()) {
            const ModelPreviewTriangleSource& source = data.triangle_sources[range.first_triangle + local_triangle];
            hit.object_index = source.object_index;
            hit.part_index = source.part_index;
            hit.instance_index = source.instance_index;
            hit.triangle_index = source.triangle_index;
        }
        model_hit = hit;
        model_hit->position = position;
        model_hit->normal = normal;
        model_hit->camera_position = ray.origin;
    }
    return model_hit;
}

std::optional<std::array<double, 3>> model_selection_center(
    const ModelPreviewData& data, const std::vector<std::uint64_t>& model_ids)
{
    std::array<double, 3> minimum{std::numeric_limits<double>::infinity(),
                                  std::numeric_limits<double>::infinity(),
                                  std::numeric_limits<double>::infinity()};
    std::array<double, 3> maximum{std::numeric_limits<double>::lowest(),
                                  std::numeric_limits<double>::lowest(),
                                  std::numeric_limits<double>::lowest()};
    bool found = false;
    for (const ModelPreviewRange& range : data.model_ranges) {
        if (range.vertex_count == 0 ||
            std::find(model_ids.begin(), model_ids.end(), range.model_id) == model_ids.end())
            continue;
        found = true;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            minimum[axis] = std::min(minimum[axis], static_cast<double>(range.minimum[axis]));
            maximum[axis] = std::max(maximum[axis], static_cast<double>(range.maximum[axis]));
        }
    }
    if (!found)
        return std::nullopt;
    return std::array<double, 3>{(minimum[0] + maximum[0]) * 0.5, (minimum[1] + maximum[1]) * 0.5,
                                 (minimum[2] + maximum[2]) * 0.5};
}

} // namespace orca::web
