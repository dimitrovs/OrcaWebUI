#include "LayerHeightProfileJob.hpp"

#include "LayerHeightProfileInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

LayerHeightProfileJob::LayerHeightProfileJob() = default;

LayerHeightProfileJob::~LayerHeightProfileJob()
{
    cancel_and_wait();
}

bool LayerHeightProfileJob::start(LayerProfileRequest request, LayerProfileCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, request = std::move(request), complete = std::move(complete)]() mutable {
        LayerProfileResult result;
        result.operation = request.operation;
        try {
            result = detail::read_layer_profile(request);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The variable layer height profile could not be calculated.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void LayerHeightProfileJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool LayerHeightProfileJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
