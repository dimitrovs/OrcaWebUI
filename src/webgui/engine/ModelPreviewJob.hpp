#pragma once

#include "model/SessionStore.hpp"
#include "model/ModelStructure.hpp"
#include "model/ModelPaint.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

struct ModelPreviewRange
{
    std::uint64_t model_id{0};
    std::size_t   first_vertex{0};
    std::size_t   vertex_count{0};
    float         minimum[3]{0.0f, 0.0f, 0.0f};
    float         maximum[3]{0.0f, 0.0f, 0.0f};
    std::size_t   first_triangle{0};
};

struct ModelPreviewModifierRange
{
    std::size_t first_vertex{0};
    std::size_t vertex_count{0};
    std::uint8_t kind{0};
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    std::size_t   part_index{0};
    std::size_t   instance_index{0};
};

struct ModelPreviewTriangleSource
{
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    std::size_t   part_index{0};
    std::size_t   instance_index{0};
    std::size_t   triangle_index{0};
};

struct ModelPreviewPaintRange
{
    std::size_t    first_vertex{0};
    std::size_t    vertex_count{0};
    ModelPaintKind kind{ModelPaintKind::support};
    std::uint8_t   paint_state{1};
    std::uint8_t   filament_slot{0};
    std::uint64_t  model_id{0};
};

struct ModelPreviewInstanceTransform
{
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    std::size_t   instance_index{0};
    std::array<double, 16> local_to_world{}; // Row-major 4x4 matrix.
    std::array<double, 16> world_to_local{}; // Row-major 4x4 inverse matrix.
};

struct ModelPreviewData
{
    // Flat triangles: vx, vy, vz, nx, ny, nz for three vertices per face.
    std::vector<float>            vertices;
    std::vector<ModelPreviewRange> model_ranges;
    std::vector<ModelPreviewModifierRange> modifier_ranges;
    std::vector<ModelPreviewTriangleSource> triangle_sources;
    std::vector<ModelPreviewPaintRange> paint_ranges;
    std::vector<ModelPreviewInstanceTransform> instance_transforms;
    std::size_t                    bed_first_vertex{0};
    std::size_t                    bed_vertex_count{0};
    float                          bed_center[2]{0.0f, 0.0f};
    float                          bed_minimum[2]{0.0f, 0.0f};
    float                          bed_maximum[2]{0.0f, 0.0f};
    bool                           bed_rectangular{false};
    float                         center[3]{0.0f, 0.0f, 0.0f};
    float                         radius{1.0f};
    std::size_t                   triangles{0};
};

struct ModelPreviewStructure
{
    std::uint64_t                model_id{0};
    std::vector<ModelObjectState> objects;
};

struct ModelPreviewResult
{
    bool             success{false};
    std::string      error;
    ModelPreviewData data;
    std::vector<ModelPreviewStructure> structures;
};

using ModelPreviewCallback = std::function<void(ModelPreviewResult)>;

class ModelPreviewJob
{
public:
    ModelPreviewJob();
    ~ModelPreviewJob();

    ModelPreviewJob(const ModelPreviewJob&)            = delete;
    ModelPreviewJob& operator=(const ModelPreviewJob&) = delete;

    static bool available();

    bool start(const std::vector<ModelFile>& inputs, ModelPreviewCallback complete,
               const std::vector<std::array<double, 2>>& printable_area = {});
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
