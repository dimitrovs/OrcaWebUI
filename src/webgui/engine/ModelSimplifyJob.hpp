#pragma once

#include "model/SessionStore.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace orca::web {

struct ModelSimplifyRequest
{
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    std::size_t   part_index{0};
    double        decimate_ratio_percent{50.0};
};

struct ModelSimplifyResult
{
    bool                  success{false};
    std::string           error;
    std::filesystem::path path;
    std::string           client_name;
    std::uint64_t         bytes{0};
    std::uint64_t         original_triangles{0};
    std::uint64_t         simplified_triangles{0};
};

using ModelSimplifyCallback = std::function<void(ModelSimplifyResult)>;

class ModelSimplifyJob
{
public:
    ModelSimplifyJob();
    ~ModelSimplifyJob();

    ModelSimplifyJob(const ModelSimplifyJob&)            = delete;
    ModelSimplifyJob& operator=(const ModelSimplifyJob&) = delete;

    static bool available();

    bool start(const ModelFile& input, const ModelSimplifyRequest& request,
               std::filesystem::path output_directory, std::string output_prefix,
               ModelSimplifyCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
