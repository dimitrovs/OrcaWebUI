#include "AutoOrientInternal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace orca::web {

bool AutoOrientJob::available()
{
    return true;
}

namespace detail {
namespace {

using Vec3 = std::array<double, 3>;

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

Vec3 unit_normal(const Vec3& first, const Vec3& second, const Vec3& third, double& area)
{
    const Vec3 normal = cross(subtract(second, first), subtract(third, first));
    const double length = std::sqrt(dot(normal, normal));
    area = length * 0.5;
    if (!std::isfinite(length) || length < 1.0e-12)
        return {0.0, 0.0, 0.0};
    return {normal[0] / length, normal[1] / length, normal[2] / length};
}

Vec3 vertex(const std::vector<float>& vertices, std::size_t index)
{
    return {vertices[index * 3], vertices[index * 3 + 1], vertices[index * 3 + 2]};
}

ModelRotationMatrix identity_rotation()
{
    return {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
}

} // namespace

AutoOrientResult orient_models(const std::vector<AutoOrientMesh>& meshes)
{
    AutoOrientResult result;
    if (meshes.empty()) {
        result.error = "Select one or more models to auto-orient.";
        return result;
    }
    result.updates.reserve(meshes.size());
    for (const AutoOrientMesh& mesh : meshes) {
        if (mesh.vertices.size() < 9 || mesh.vertices.size() % 9 != 0 ||
            !std::all_of(mesh.vertices.begin(), mesh.vertices.end(), [](float value) { return std::isfinite(value); })) {
            result.error = "A selected model does not have orientable preview geometry.";
            result.updates.clear();
            return result;
        }

        struct Candidate
        {
            Vec3   normal{};
            double area{0.0};
        };
        std::map<std::array<int, 3>, Candidate> candidates;
        double current_height = 0.0;
        double current_footprint = 0.0;
        double current_contact = 0.0;
        Vec3 minimum{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                     std::numeric_limits<double>::infinity()};
        Vec3 maximum{std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(),
                     std::numeric_limits<double>::lowest()};
        const std::size_t vertex_count = mesh.vertices.size() / 3;
        for (std::size_t index = 0; index < vertex_count; index += 3) {
            const Vec3 first = vertex(mesh.vertices, index);
            const Vec3 second = vertex(mesh.vertices, index + 1);
            const Vec3 third = vertex(mesh.vertices, index + 2);
            for (const Vec3& point : {first, second, third}) {
                for (std::size_t axis = 0; axis < 3; ++axis) {
                    minimum[axis] = std::min(minimum[axis], point[axis]);
                    maximum[axis] = std::max(maximum[axis], point[axis]);
                }
            }
            double area = 0.0;
            const Vec3 normal = unit_normal(first, second, third, area);
            if (area <= 0.0)
                continue;
            if (normal[2] < -0.95)
                current_contact += area;
            const std::array<int, 3> key{static_cast<int>(std::lround(normal[0] * 500.0)),
                                         static_cast<int>(std::lround(normal[1] * 500.0)),
                                         static_cast<int>(std::lround(normal[2] * 500.0))};
            auto found = candidates.find(key);
            if (found == candidates.end())
                candidates.emplace(key, Candidate{normal, area});
            else {
                found->second.area += area;
                found->second.normal[0] += normal[0] * area;
                found->second.normal[1] += normal[1] * area;
                found->second.normal[2] += normal[2] * area;
            }
        }
        current_height = maximum[2] - minimum[2];
        current_footprint = (maximum[0] - minimum[0]) * (maximum[1] - minimum[1]);
        ModelRotationMatrix best_rotation = identity_rotation();
        double best_height = current_height;
        double best_footprint = current_footprint;
        double best_contact = current_contact;

        std::vector<Candidate> ranked;
        ranked.reserve(candidates.size());
        for (auto& entry : candidates) {
            Candidate candidate = entry.second;
            const double length = std::sqrt(dot(candidate.normal, candidate.normal));
            if (length < 1.0e-9)
                continue;
            candidate.normal = {candidate.normal[0] / length, candidate.normal[1] / length,
                                candidate.normal[2] / length};
            ranked.push_back(candidate);
        }
        std::sort(ranked.begin(), ranked.end(), [](const Candidate& left, const Candidate& right) {
            return left.area > right.area;
        });
        if (ranked.size() > 64)
            ranked.resize(64);

        for (const Candidate& candidate : ranked) {
            const auto rotation = model_face_down_rotation(candidate.normal);
            if (!rotation)
                continue;
            Vec3 rotated_min{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::infinity()};
            Vec3 rotated_max{std::numeric_limits<double>::lowest(), std::numeric_limits<double>::lowest(),
                             std::numeric_limits<double>::lowest()};
            double contact = 0.0;
            for (std::size_t index = 0; index < vertex_count; index += 3) {
                const Vec3 first = model_rotated_vector(*rotation, vertex(mesh.vertices, index));
                const Vec3 second = model_rotated_vector(*rotation, vertex(mesh.vertices, index + 1));
                const Vec3 third = model_rotated_vector(*rotation, vertex(mesh.vertices, index + 2));
                for (const Vec3& point : {first, second, third}) {
                    for (std::size_t axis = 0; axis < 3; ++axis) {
                        rotated_min[axis] = std::min(rotated_min[axis], point[axis]);
                        rotated_max[axis] = std::max(rotated_max[axis], point[axis]);
                    }
                }
                double area = 0.0;
                const Vec3 normal = unit_normal(first, second, third, area);
                if (area > 0.0 && normal[2] < -0.95)
                    contact += area;
            }
            const double height = rotated_max[2] - rotated_min[2];
            const double footprint = (rotated_max[0] - rotated_min[0]) * (rotated_max[1] - rotated_min[1]);
            const bool shorter = height < best_height - 1.0e-4;
            const bool same_height = std::abs(height - best_height) <= 1.0e-4;
            const bool more_contact = same_height && contact > best_contact + 1.0e-3;
            const bool smaller_footprint = same_height && std::abs(contact - best_contact) <= 1.0e-3 &&
                                           footprint < best_footprint - 1.0e-3;
            if (shorter || more_contact || smaller_footprint) {
                best_rotation = *rotation;
                best_height = height;
                best_footprint = footprint;
                best_contact = contact;
            }
        }
        result.updates.push_back({mesh.model_id, best_rotation});
    }
    result.success = true;
    return result;
}

} // namespace detail
} // namespace orca::web
