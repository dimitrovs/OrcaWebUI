#include "ModelArrangeJob.hpp"

#include "ModelArrangeInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

ModelArrangeJob::ModelArrangeJob() = default;

ModelArrangeJob::~ModelArrangeJob()
{
    cancel_and_wait();
}

bool ModelArrangeJob::start(const std::vector<ModelFile>& inputs, const ModelArrangeRequest& request,
                            ModelArrangeCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, inputs, request, complete = std::move(complete)]() mutable {
        ModelArrangeResult result;
        try {
            result = detail::arrange_models(inputs, request);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The models could not be arranged on the build plate.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

bool ModelArrangeJob::start_fill_bed(const std::vector<ModelFile>& inputs, const ModelFillBedRequest& request,
                                     ModelFillBedCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, inputs, request, complete = std::move(complete)]() mutable {
        ModelFillBedResult result;
        try {
            result = detail::fill_bed_models(inputs, request);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The selected model could not fill the build plate.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void ModelArrangeJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool ModelArrangeJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
