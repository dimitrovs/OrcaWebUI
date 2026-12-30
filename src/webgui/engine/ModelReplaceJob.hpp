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

struct ModelReplaceRequest
{
    std::uint64_t         model_id{0};
    std::size_t           object_index{0};
    std::size_t           part_index{0};
    std::filesystem::path replacement_path;
    std::string           replacement_client_name;
};

struct ModelReplaceResult
{
    bool                  success{false};
    std::string           error;
    std::filesystem::path path;
    std::string           client_name;
    std::uint64_t         bytes{0};
};

using ModelReplaceCallback = std::function<void(ModelReplaceResult)>;

class ModelReplaceJob
{
public:
    ModelReplaceJob();
    ~ModelReplaceJob();

    ModelReplaceJob(const ModelReplaceJob&)            = delete;
    ModelReplaceJob& operator=(const ModelReplaceJob&) = delete;

    static bool available();

    bool start(const ModelFile& input, const ModelReplaceRequest& request,
               std::filesystem::path output_directory, std::string output_prefix,
               ModelReplaceCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
