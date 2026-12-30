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

struct ModelExportResult
{
    bool                    success{false};
    std::string             error;
    std::filesystem::path   path;
    std::uint64_t           bytes{0};
};

using ModelExportCallback = std::function<void(ModelExportResult)>;

class ModelExportJob
{
public:
    ModelExportJob();
    ~ModelExportJob();

    ModelExportJob(const ModelExportJob&)            = delete;
    ModelExportJob& operator=(const ModelExportJob&) = delete;

    static bool available();

    bool start(const ModelFile& input, const std::filesystem::path& output, ModelExportCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
