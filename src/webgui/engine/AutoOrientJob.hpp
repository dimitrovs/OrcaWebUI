#pragma once

#include "model/ModelTransform.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

struct AutoOrientMesh
{
    std::uint64_t      model_id{0};
    std::vector<float> vertices; // Flat world-space xyz triangle soup.
};

struct AutoOrientUpdate
{
    std::uint64_t       model_id{0};
    ModelRotationMatrix world_rotation{};
};

struct AutoOrientResult
{
    bool                        success{false};
    std::string                 error;
    std::vector<AutoOrientUpdate> updates;
};

using AutoOrientCallback = std::function<void(AutoOrientResult)>;

class AutoOrientJob
{
public:
    AutoOrientJob();
    ~AutoOrientJob();

    AutoOrientJob(const AutoOrientJob&)            = delete;
    AutoOrientJob& operator=(const AutoOrientJob&) = delete;

    static bool available();

    bool start(std::vector<AutoOrientMesh> meshes, AutoOrientCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
