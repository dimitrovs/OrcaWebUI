#pragma once

#include "model/SessionStore.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace orca::web {

enum class ModelBooleanOperation
{
    union_operation,
    difference,
    intersection,
};

struct ModelBooleanRequest
{
    std::uint64_t        source_id{0};
    std::uint64_t        tool_id{0};
    ModelBooleanOperation operation{ModelBooleanOperation::union_operation};
};

struct ModelBooleanResult
{
    bool                  success{false};
    std::string           error;
    std::filesystem::path path;
    std::string           client_name;
    std::uint64_t         bytes{0};
    std::uint64_t         triangles{0};
};

using ModelBooleanCallback = std::function<void(ModelBooleanResult)>;

class ModelBooleanJob
{
public:
    ModelBooleanJob();
    ~ModelBooleanJob();

    ModelBooleanJob(const ModelBooleanJob&)            = delete;
    ModelBooleanJob& operator=(const ModelBooleanJob&) = delete;

    static bool available();

    bool start(const ModelFile& source, const ModelFile& tool, const ModelBooleanRequest& request,
               std::filesystem::path output_directory, std::string output_prefix,
               ModelBooleanCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
