#include "GCodeImportJob.hpp"

#include "GCodeImportInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

GCodeImportJob::GCodeImportJob() = default;

GCodeImportJob::~GCodeImportJob()
{
    cancel_and_wait();
}

bool GCodeImportJob::start(const std::filesystem::path& path, GCodeImportCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, path, complete = std::move(complete)]() mutable {
        SliceResult result;
        try {
            result = detail::import_gcode_file(path, m_canceled);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The G-code file could not be parsed.";
        }
        if (complete)
            complete(std::move(result));
        m_running.store(false, std::memory_order_release);
    });
    return true;
}

void GCodeImportJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void GCodeImportJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool GCodeImportJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
