#pragma once

#include "model/PlateSettings.hpp"
#include "model/ProjectSettings.hpp"
#include "model/SessionStore.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

struct ModelArrangeRequest
{
    std::uint64_t plate_id{0};
    std::vector<std::uint64_t> model_ids;
    ProfileSelection profiles;
    PlateSettings plate_settings;
};

struct ModelArrangePlacement
{
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    std::size_t   instance_index{0};
    double        offset_x_mm{0.0};
    double        offset_y_mm{0.0};
    double        rotation_z_degrees{0.0};
};

struct ModelArrangeResult
{
    bool success{false};
    std::string error;
    std::vector<ModelArrangePlacement> placements;
};

using ModelArrangeCallback = std::function<void(ModelArrangeResult)>;

class ModelArrangeJob
{
public:
    ModelArrangeJob();
    ~ModelArrangeJob();

    ModelArrangeJob(const ModelArrangeJob&) = delete;
    ModelArrangeJob& operator=(const ModelArrangeJob&) = delete;

    static bool available();

    bool start(const std::vector<ModelFile>& inputs, const ModelArrangeRequest& request,
               ModelArrangeCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
