#pragma once

#include "model/PlateSettings.hpp"
#include "model/ProjectSettings.hpp"
#include "model/SessionStore.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

enum class LayerProfileOperation
{
    adaptive,
    smooth,
};

struct LayerProfileRequest
{
    std::vector<ModelFile>      models;
    std::uint64_t               target_model_id{0};
    std::size_t                 target_object_index{0};
    ProfileSelection            profiles;
    PlateSettings               plate_settings;
    LayerProfileOperation       operation{LayerProfileOperation::adaptive};
    float                       adaptive_quality{0.5f};
    unsigned int                smoothing_radius{5};
    bool                        smoothing_keep_min{false};
};

struct LayerProfileResult
{
    bool                   success{false};
    std::string            error;
    LayerProfileOperation  operation{LayerProfileOperation::adaptive};
    std::vector<double>    profile;
    std::size_t            control_points{0};
    std::size_t            layers{0};
    double                 minimum_layer_height{0.0};
    double                 maximum_layer_height{0.0};
    double                 object_height{0.0};
};

using LayerProfileCallback = std::function<void(LayerProfileResult)>;

class LayerHeightProfileJob
{
public:
    LayerHeightProfileJob();
    ~LayerHeightProfileJob();

    LayerHeightProfileJob(const LayerHeightProfileJob&)            = delete;
    LayerHeightProfileJob& operator=(const LayerHeightProfileJob&) = delete;

    static bool available();

    bool start(LayerProfileRequest request, LayerProfileCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
