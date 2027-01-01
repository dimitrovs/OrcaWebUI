#include "ModelPreviewJob.hpp"

#include "ModelPreviewInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

ModelPreviewJob::ModelPreviewJob() = default;

ModelPreviewJob::~ModelPreviewJob()
{
    cancel_and_wait();
}

bool ModelPreviewJob::start(const std::vector<ModelFile>& inputs, ModelPreviewCallback complete,
                            const std::vector<std::array<double, 2>>& printable_area)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    std::vector<ModelFile> inputs_copy = inputs;
    std::vector<std::array<double, 2>> printable_area_copy = printable_area;
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, inputs = std::move(inputs_copy),
                            printable_area = std::move(printable_area_copy),
                            complete = std::move(complete)]() mutable {
        ModelPreviewResult result;
        try {
            result = detail::read_model_preview(inputs, printable_area);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The model preview could not be prepared.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void ModelPreviewJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool ModelPreviewJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
