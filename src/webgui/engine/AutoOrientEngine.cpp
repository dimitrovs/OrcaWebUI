#include "AutoOrientInternal.hpp"

#include <libslic3r/Orient.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace orca::web {

bool AutoOrientJob::available()
{
    return true;
}

namespace detail {

AutoOrientResult orient_models(const std::vector<AutoOrientMesh>& meshes)
{
    AutoOrientResult result;
    if (meshes.empty()) {
        result.error = "Select one or more models to auto-orient.";
        return result;
    }
    std::vector<Slic3r::orientation::OrientMesh> items;
    items.reserve(meshes.size());
    for (const AutoOrientMesh& input : meshes) {
        if (input.vertices.empty() || input.vertices.size() % 9 != 0) {
            result.error = "A selected model does not have orientable preview geometry.";
            return result;
        }
        indexed_triangle_set its;
        const std::size_t triangles = input.vertices.size() / 9;
        its.vertices.reserve(triangles * 3);
        its.indices.reserve(triangles);
        for (std::size_t triangle = 0; triangle < triangles; ++triangle) {
            const std::size_t offset = triangle * 9;
            const int first = static_cast<int>(its.vertices.size());
            its.vertices.emplace_back(input.vertices[offset], input.vertices[offset + 1], input.vertices[offset + 2]);
            its.vertices.emplace_back(input.vertices[offset + 3], input.vertices[offset + 4], input.vertices[offset + 5]);
            its.vertices.emplace_back(input.vertices[offset + 6], input.vertices[offset + 7], input.vertices[offset + 8]);
            its.indices.emplace_back(first, first + 1, first + 2);
        }
        Slic3r::orientation::OrientMesh item;
        item.mesh = Slic3r::TriangleMesh(std::move(its));
        item.name = "model " + std::to_string(input.model_id);
        if (item.mesh.empty()) {
            result.error = "A selected model does not have orientable mesh geometry.";
            return result;
        }
        items.emplace_back(std::move(item));
    }

    Slic3r::orientation::OrientParams params;
    params.parallel = false;
    // The upstream solver invokes both callbacks unconditionally, although
    // OrientParams defaults them to empty std::function objects. The desktop
    // OrientJob always supplies implementations; the web worker runs without
    // progress reporting or cancellation for now.
    params.progressind = [](unsigned, std::string) {};
    params.stopcondition = [] { return false; };
    Slic3r::orientation::orient(items, {}, params);
    result.updates.reserve(items.size());
    for (std::size_t index = 0; index < items.size(); ++index) {
        ModelRotationMatrix rotation{};
        for (std::size_t row = 0; row < 3; ++row) {
            for (std::size_t column = 0; column < 3; ++column)
                rotation[row * 3 + column] = items[index].rotation_matrix(row, column);
        }
        if (!std::all_of(rotation.begin(), rotation.end(), [](double value) { return std::isfinite(value); })) {
            result.error = "The automatic orientation solver returned an invalid rotation.";
            result.updates.clear();
            return result;
        }
        result.updates.push_back({meshes[index].model_id, rotation});
    }
    result.success = true;
    return result;
}

} // namespace detail
} // namespace orca::web
