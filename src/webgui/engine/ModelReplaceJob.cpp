#include "ModelReplaceJob.hpp"

#include "ModelReplaceInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

ModelReplaceJob::ModelReplaceJob() = default;

ModelReplaceJob::~ModelReplaceJob()
{
    cancel_and_wait();
}

bool ModelReplaceJob::start(const ModelFile& input, const ModelReplaceRequest& request,
                            std::filesystem::path output_directory, std::string output_prefix,
                            ModelReplaceCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, input, request, output_directory = std::move(output_directory),
                            output_prefix = std::move(output_prefix), complete = std::move(complete)]() mutable {
        ModelReplaceResult result;
        try {
            result = detail::replace_model(input, request, output_directory, output_prefix);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The selected model part could not be replaced.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void ModelReplaceJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool ModelReplaceJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
