#include "ToolpathPreview.hpp"

#include <libslic3r/GCode/GCodeProcessor.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <vector>

namespace orca::web::detail {
namespace {

std::array<float, 3> role_color(Slic3r::ExtrusionRole role)
{
    switch (role) {
    case Slic3r::erExternalPerimeter: return {1.00f, 0.80f, 0.15f};
    case Slic3r::erPerimeter:
    case Slic3r::erOverhangPerimeter: return {1.00f, 0.46f, 0.16f};
    case Slic3r::erInternalInfill:
    case Slic3r::erSolidInfill:
    case Slic3r::erTopSolidInfill:
    case Slic3r::erBottomSurface:
    case Slic3r::erInternalBridgeInfill: return {0.30f, 0.66f, 1.00f};
    case Slic3r::erBridgeInfill: return {0.95f, 0.32f, 0.58f};
    case Slic3r::erSkirt:
    case Slic3r::erBrim: return {0.55f, 0.82f, 0.36f};
    case Slic3r::erSupportMaterial:
    case Slic3r::erSupportMaterialInterface:
    case Slic3r::erSupportTransition: return {0.25f, 0.82f, 0.76f};
    case Slic3r::erWipeTower: return {0.72f, 0.48f, 0.95f};
    default: return {0.82f, 0.86f, 0.90f};
    }
}

void append_toolpath_vertex(std::vector<float>& output, const Slic3r::Vec3f& position,
                            const std::array<float, 3>& color, unsigned int layer, float path_kind,
                            float feature_kind, float speed, float flow,
                            float acceleration, float temperature, float layer_time)
{
    output.insert(output.end(), {position.x(), position.y(), position.z(),
                                 color[0], color[1], color[2], static_cast<float>(layer), path_kind,
                                 feature_kind, speed, flow, acceleration, temperature, layer_time});
}

float feature_kind(Slic3r::ExtrusionRole role)
{
    switch (role) {
    case Slic3r::erPerimeter:
    case Slic3r::erExternalPerimeter:
    case Slic3r::erOverhangPerimeter: return 0.0f;
    case Slic3r::erInternalInfill:
    case Slic3r::erSolidInfill:
    case Slic3r::erTopSolidInfill:
    case Slic3r::erBottomSurface:
    case Slic3r::erIroning:
    case Slic3r::erBridgeInfill:
    case Slic3r::erInternalBridgeInfill:
    case Slic3r::erGapFill: return 1.0f;
    case Slic3r::erSupportMaterial:
    case Slic3r::erSupportMaterialInterface:
    case Slic3r::erSupportTransition: return 2.0f;
    case Slic3r::erSkirt:
    case Slic3r::erBrim: return 3.0f;
    default: return 4.0f;
    }
}

} // namespace

std::vector<std::uint32_t> build_used_filaments(const Slic3r::GCodeProcessorResult& processed)
{
    std::set<std::uint32_t> used;
    for (const auto& entry : processed.layer_filaments)
        for (const unsigned int filament : entry.first)
            used.insert(filament);
    if (used.empty()) {
        for (const Slic3r::GCodeProcessorResult::MoveVertex& move : processed.moves) {
            if (move.type != Slic3r::EMoveType::Noop)
                used.insert(move.extruder_id);
        }
    }
    return {used.begin(), used.end()};
}

std::shared_ptr<ToolpathPreviewData> build_toolpath_preview(const Slic3r::GCodeProcessorResult& processed)
{
    constexpr std::size_t max_segments = 500000;
    constexpr std::size_t max_ribbon_segments = 250000;
    auto data = std::make_shared<ToolpathPreviewData>();
    bool has_previous = false;
    Slic3r::Vec3f previous = Slic3r::Vec3f::Zero();
    Slic3r::Vec3f minimum = Slic3r::Vec3f::Constant(std::numeric_limits<float>::max());
    Slic3r::Vec3f maximum = Slic3r::Vec3f::Constant(std::numeric_limits<float>::lowest());

    for (const auto& move : processed.moves) {
        const bool extrusion = move.type == Slic3r::EMoveType::Extrude;
        const bool travel = move.type == Slic3r::EMoveType::Travel || move.type == Slic3r::EMoveType::Wipe;
        if ((extrusion || travel) && has_previous) {
            data->max_layer = std::max(data->max_layer, move.layer_id);
            if (data->segment_count < max_segments) {
                const auto color = extrusion ? role_color(move.extrusion_role) : std::array<float, 3>{0.30f, 0.38f, 0.46f};
                const float path_kind = extrusion ? 0.0f : 1.0f;
                const float feature = extrusion ? feature_kind(move.extrusion_role) : 4.0f;
                const float speed = move.actual_feedrate > 0.0f ? move.actual_feedrate : move.feedrate;
                const float flow = extrusion ? move.volumetric_rate() : 0.0f;
                const float acceleration = move.acceleration;
                const float temperature = move.temperature;
                const float layer_time = move.layer_duration > 0.0f ? move.layer_duration
                                                                     : move.time[static_cast<std::size_t>(
                                                                           Slic3r::PrintEstimatedStatistics::ETimeMode::Normal)];
                data->max_speed = std::max(data->max_speed, speed);
                data->max_flow = std::max(data->max_flow, flow);
                data->max_acceleration = std::max(data->max_acceleration, acceleration);
                data->max_temperature = std::max(data->max_temperature, temperature);
                data->max_layer_time = std::max(data->max_layer_time, layer_time);
                append_toolpath_vertex(data->segments, previous, color, move.layer_id, path_kind, feature, speed, flow,
                                       acceleration, temperature, layer_time);
                append_toolpath_vertex(data->segments, move.position, color, move.layer_id, path_kind, feature, speed,
                                       flow, acceleration, temperature, layer_time);
                ++data->segment_count;
                if (extrusion)
                    ++data->extrusion_segments;
                else
                    ++data->travel_segments;
                if (feature < 0.5f)
                    ++data->wall_segments;
                else if (feature < 1.5f)
                    ++data->infill_segments;
                else if (feature < 2.5f)
                    ++data->support_segments;
                else if (feature < 3.5f)
                    ++data->adhesion_segments;
                if (extrusion && move.width > 0.0f && data->ribbon_segments >= max_ribbon_segments)
                    data->truncated = true;
                if (extrusion && data->ribbon_segments < max_ribbon_segments && move.width > 0.0f) {
                    const float dx = move.position.x() - previous.x();
                    const float dy = move.position.y() - previous.y();
                    const float length = std::sqrt(dx * dx + dy * dy);
                    if (length > 1.0e-5f) {
                        const float half_width = std::max(move.width * 0.5f, 0.01f);
                        const float px = -dy / length * half_width;
                        const float py = dx / length * half_width;
                        const float half_height = std::max(move.height * 0.5f, 0.025f);
                        const Slic3r::Vec3f p0(previous.x() + px, previous.y() + py, previous.z() + half_height);
                        const Slic3r::Vec3f p1(move.position.x() + px, move.position.y() + py, move.position.z() + half_height);
                        const Slic3r::Vec3f p2(move.position.x() - px, move.position.y() - py, move.position.z() + half_height);
                        const Slic3r::Vec3f p3(previous.x() - px, previous.y() - py, previous.z() + half_height);
                        for (const Slic3r::Vec3f& point : {p0, p1, p2, p0, p2, p3})
                            append_toolpath_vertex(data->extrusion_triangles, point, color, move.layer_id, 0.0f,
                                                   feature, speed, flow, acceleration, temperature, layer_time);
                        ++data->ribbon_segments;
                    }
                }
                minimum = minimum.cwiseMin(previous).cwiseMin(move.position);
                maximum = maximum.cwiseMax(previous).cwiseMax(move.position);
            } else {
                data->truncated = true;
            }
        }
        if (move.type != Slic3r::EMoveType::Noop) {
            previous = move.position;
            has_previous = true;
        }
    }

    if (data->segment_count > 0) {
        const Slic3r::Vec3f center = (minimum + maximum) * 0.5f;
        const Slic3r::Vec3f extent = maximum - minimum;
        data->center[0] = center.x();
        data->center[1] = center.y();
        data->center[2] = center.z();
        data->radius = std::max(extent.norm() * 0.5f, 1.0f);
        data->min_height = minimum.z();
        data->max_height = maximum.z();
    }
    return data;
}

} // namespace orca::web::detail
