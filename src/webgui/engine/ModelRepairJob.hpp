#pragma once

#include "model/SessionStore.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace orca::web {

struct ModelRepairRequest
{
    std::uint64_t     model_id{0};
    std::size_t       object_index{0};
    std::optional<std::size_t> part_index;
};

struct ModelRepairResult
{
    bool                  success{false};
    bool                  modified{false};
    std::string           error;
    std::filesystem::path path;
    std::string           client_name;
    std::uint64_t         bytes{0};
    std::size_t           volume_count{0};
    std::size_t           welded_vertices{0};
    std::size_t           removed_triangles{0};
    std::size_t           reversed_shells{0};
    std::size_t           filled_holes{0};
    std::size_t           removed_shells{0};
    std::size_t           self_intersections{0};
};

using ModelRepairCallback = std::function<void(ModelRepairResult)>;

class ModelRepairJob
{
public:
    ModelRepairJob();
    ~ModelRepairJob();

    ModelRepairJob(const ModelRepairJob&)            = delete;
    ModelRepairJob& operator=(const ModelRepairJob&) = delete;

    static bool available();

    bool start(const ModelFile& input, const ModelRepairRequest& request,
               std::filesystem::path output_directory, std::string output_prefix,
               ModelRepairCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
