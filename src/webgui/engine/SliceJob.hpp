#pragma once

#include "model/SessionStore.hpp"
#include "model/ProjectSettings.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

struct SliceProgress
{
    int         percent{0};
    std::string message;
};

struct SliceStatistics
{
    std::string   estimated_print_time;
    double        used_filament_mm{0.0};
    double        filament_weight_g{0.0};
    std::uint64_t gcode_bytes{0};
    bool          imported_gcode{false};
};

struct ToolpathPreviewData
{
    // A vertex is vx, vy, vz, r, g, b, layer_id, path_kind, feature_kind,
    // speed, flow, acceleration, temperature, layer_time.
    // path_kind is 0 for extrusion and 1 for travel/wipe motion.
    std::vector<float> segments;
    // Two triangles per bead, using the same vertex layout and path_kind 0.
    std::vector<float> extrusion_triangles;
    float              center[3]{0.0f, 0.0f, 0.0f};
    float              radius{1.0f};
    unsigned int       max_layer{0};
    std::size_t        segment_count{0};
    std::size_t        extrusion_segments{0};
    std::size_t        travel_segments{0};
    std::size_t        ribbon_segments{0};
    std::size_t        support_segments{0};
    std::size_t        wall_segments{0};
    std::size_t        infill_segments{0};
    std::size_t        adhesion_segments{0};
    float              max_speed{0.0f};
    float              max_flow{0.0f};
    float              max_acceleration{0.0f};
    float              max_temperature{0.0f};
    float              max_layer_time{0.0f};
    float              min_height{0.0f};
    float              max_height{0.0f};
    bool               truncated{false};
};

struct SliceResult
{
    bool                    success{false};
    bool                    canceled{false};
    std::string             error;
    std::filesystem::path   gcode_path;
    SliceStatistics         statistics;
    std::shared_ptr<ToolpathPreviewData> toolpaths;
    std::vector<std::uint32_t> used_filaments;
    std::uint64_t           plate_id{0};
    std::uint64_t           project_fingerprint{0};
    std::uint64_t           settings_revision{0};
    std::string             display_name;
    bool                    calibration{false};
};

using SliceProgressCallback   = std::function<void(const SliceProgress&)>;
using SliceCompletionCallback = std::function<void(SliceResult)>;

// Runs libslic3r away from the Wt session thread. One job is allowed at a
// time. cancel_and_wait() is used before mutating the project that supplies
// the input files, and the destructor makes session teardown wait as well.
class SliceJob
{
public:
    SliceJob();
    ~SliceJob();

    SliceJob(const SliceJob&)            = delete;
    SliceJob& operator=(const SliceJob&) = delete;

    static bool slicing_available();

    bool start(const std::vector<ModelFile>& inputs,
               const std::filesystem::path&  gcode_path,
               ProfileSelection               profiles,
               SliceProgressCallback         progress,
               SliceCompletionCallback       complete);
    bool start(const std::vector<ModelFile>& inputs,
               const std::filesystem::path&  gcode_path,
               ProfileSelection               profiles,
               PlateSettings                 plate_settings,
               SliceProgressCallback         progress,
               SliceCompletionCallback       complete);
    void cancel();
    void cancel_and_wait();
    bool running() const;

private:
    std::thread                  m_worker;
    std::mutex                   m_worker_mutex;
    std::atomic<bool>            m_running{false};
    std::atomic<bool>            m_canceled{false};
};

} // namespace orca::web
