#include "AutoOrientJob.hpp"

#include "AutoOrientInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

AutoOrientJob::AutoOrientJob() = default;

AutoOrientJob::~AutoOrientJob()
{
    cancel_and_wait();
}

bool AutoOrientJob::start(std::vector<AutoOrientMesh> meshes, AutoOrientCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, meshes = std::move(meshes), complete = std::move(complete)]() mutable {
        AutoOrientResult result;
        try {
            result = detail::orient_models(meshes);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The selected models could not be auto-oriented.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void AutoOrientJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool AutoOrientJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
