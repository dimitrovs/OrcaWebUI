#pragma once

#include "model/ModelPaint.hpp"
#include "model/SessionStore.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

struct ModelPaintRequest
{
    struct Sample
    {
        std::size_t           object_index{0};
        std::size_t           instance_index{0};
        std::size_t           part_index{0};
        std::size_t           triangle_index{0};
        std::array<double, 3> hit_position{0.0, 0.0, 0.0};
        std::array<double, 3> camera_position{0.0, 0.0, 0.0};
    };

    std::uint64_t       model_id{0};
    std::size_t         object_index{0};
    std::size_t         instance_index{0};
    std::size_t         part_index{0};
    std::size_t         triangle_index{0};
    std::array<double, 3> hit_position{0.0, 0.0, 0.0};
    std::array<double, 3> camera_position{0.0, 0.0, 0.0};
    ModelPaintKind      kind{ModelPaintKind::support};
    ModelPaintMode      mode{ModelPaintMode::fill};
    int                 paint_state{1};
    float               fill_angle_degrees{30.0f};
    float               planar_fill_offset_mm{0.0f};
    bool                planar_fill_connected{false};
    bool                overhang_only{false};
    float               overhang_threshold_degrees{45.0f};
    float               brush_radius_mm{2.0f};
    std::vector<Sample> samples;
};

struct ModelPaintResult
{
    bool                  success{false};
    bool                  modified{false};
    std::string           error;
    std::filesystem::path path;
    std::string           client_name;
    std::uint64_t         bytes{0};
};

using ModelPaintCallback = std::function<void(ModelPaintResult)>;

class ModelPaintJob
{
public:
    ModelPaintJob();
    ~ModelPaintJob();

    ModelPaintJob(const ModelPaintJob&)            = delete;
    ModelPaintJob& operator=(const ModelPaintJob&) = delete;

    static bool available();

    bool start(const ModelFile& input, const ModelPaintRequest& request,
               std::filesystem::path output_directory, std::string output_prefix,
               ModelPaintCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
