#include "ModelCutJob.hpp"

#include "ModelCutInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

ModelCutJob::ModelCutJob() = default;

ModelCutJob::~ModelCutJob()
{
    cancel_and_wait();
}

bool ModelCutJob::start(const ModelFile& input, const ModelCutRequest& request,
                        std::filesystem::path output_directory, std::string output_prefix,
                        ModelCutCallback complete)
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
        ModelCutResult result;
        try {
            result = detail::cut_model(input, request, output_directory, output_prefix);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The model could not be cut.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void ModelCutJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool ModelCutJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
