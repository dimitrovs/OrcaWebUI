#pragma once

#include "ModelPreviewJob.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace orca::web {

using ModelPickMatrix4 = std::array<double, 16>;

struct ModelPickHit
{
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    std::size_t   part_index{0};
    std::size_t   instance_index{0};
    std::size_t   triangle_index{0};
    std::uint8_t  modifier_kind{0};
    double        distance{0.0};
    std::array<double, 3> position{};
    std::array<double, 3> normal{};
    std::array<double, 3> camera_position{};
};

// Casts a ray through a top-left-origin viewport pixel. Both matrices are
// column-major OpenGL matrices. Modifier volumes are tested before ordinary
// model triangles because the WebGL preview draws them as depth-independent
// overlays on top of the model.
std::optional<ModelPickHit> pick_model(const ModelPreviewData& data, const ModelPickMatrix4& camera,
                                       const ModelPickMatrix4& projection, double viewport_width,
                                       double viewport_height, double pixel_x, double pixel_y);

// Union of the visible model bounds for the selected identifiers. The center
// is the pivot used by direct viewport rotation and scaling.
std::optional<std::array<double, 3>> model_selection_center(
    const ModelPreviewData& data, const std::vector<std::uint64_t>& model_ids);

} // namespace orca::web
