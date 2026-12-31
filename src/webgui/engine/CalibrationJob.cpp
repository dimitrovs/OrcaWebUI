#include "CalibrationJob.hpp"

#include "CalibrationEngineInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

CalibrationJob::CalibrationJob() = default;

CalibrationJob::~CalibrationJob()
{
    cancel_and_wait();
}

bool CalibrationJob::start(CalibrationRequest request, ProgressCallback progress, CompletionCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, request = std::move(request), progress = std::move(progress),
                            complete = std::move(complete)]() mutable {
        SliceResult result;
        try {
            result = detail::run_calibration(request, m_canceled, progress);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The calibration test could not be generated.";
        }
        if (complete)
            complete(std::move(result));
        m_running.store(false, std::memory_order_release);
    });
    return true;
}

void CalibrationJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void CalibrationJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool CalibrationJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
