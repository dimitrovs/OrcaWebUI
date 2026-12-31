#pragma once

#include "../model/PrinterConnection.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace orca::web {

struct PrinterHostRequest
{
    PrinterHostType host{PrinterHostType::moonraker};
    std::string     endpoint;
    std::string     api_key;
    std::string     serial_number;
};

struct PrinterHostResult
{
    bool        ok{false};
    std::string message;
};

using PrinterHostProgressCallback = std::function<void(std::size_t sent, std::size_t total)>;

// Runs OrcaSlicer's upstream PrintHost clients. The synchronous curl calls
// belong on a worker thread; DevicePanel marshals their results back to its Wt
// session with WServer::post.
PrinterHostResult test_printer_host(const PrinterHostRequest& request);

PrinterHostResult upload_printer_file(const PrinterHostRequest& request,
                                      const std::filesystem::path& source_path,
                                      const std::string& upload_name,
                                      PrinterHostProgressCallback progress = {},
                                      std::atomic_bool* canceled = nullptr);

class PrinterHostJob
{
public:
    using CompleteCallback = std::function<void(PrinterHostResult)>;

    PrinterHostJob();
    ~PrinterHostJob();

    PrinterHostJob(const PrinterHostJob&) = delete;
    PrinterHostJob& operator=(const PrinterHostJob&) = delete;

    static bool available();

    bool start_test(const PrinterHostRequest& request, CompleteCallback complete);
    bool start_upload(const PrinterHostRequest& request,
                      const std::filesystem::path& source_path,
                      const std::string& upload_name,
                      PrinterHostProgressCallback progress,
                      CompleteCallback complete);

    void cancel();
    void cancel_and_wait();
    bool running() const;

private:
    using Work = std::function<PrinterHostResult(std::atomic_bool&)>;

    bool start(Work work, CompleteCallback complete);

    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_canceled{false};
};

} // namespace orca::web
