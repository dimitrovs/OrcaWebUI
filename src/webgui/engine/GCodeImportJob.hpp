#pragma once

#include "SliceJob.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>

namespace orca::web {

using GCodeImportCallback = std::function<void(SliceResult)>;

// Parses an existing G-code file on a worker thread using Orca's standalone
// GCodeProcessor and converts its moves into the same preview buffers used by
// sliced output.
class GCodeImportJob
{
public:
    static constexpr std::uint64_t max_file_size = 256ULL * 1024ULL * 1024ULL;

    GCodeImportJob();
    ~GCodeImportJob();

    GCodeImportJob(const GCodeImportJob&) = delete;
    GCodeImportJob& operator=(const GCodeImportJob&) = delete;

    static bool available();

    bool start(const std::filesystem::path& path, GCodeImportCallback complete);
    void cancel();
    void cancel_and_wait();
    bool running() const;

private:
    std::thread           m_worker;
    std::mutex            m_worker_mutex;
    std::atomic<bool>     m_running{false};
    std::atomic<bool>     m_canceled{false};
};

} // namespace orca::web
