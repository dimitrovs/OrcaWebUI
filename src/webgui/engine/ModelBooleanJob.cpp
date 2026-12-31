#include "ModelBooleanJob.hpp"

#include "ModelBooleanInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

ModelBooleanJob::ModelBooleanJob() = default;

ModelBooleanJob::~ModelBooleanJob()
{
    cancel_and_wait();
}

bool ModelBooleanJob::start(const ModelFile& source, const ModelFile& tool, const ModelBooleanRequest& request,
                            std::filesystem::path output_directory, std::string output_prefix,
                            ModelBooleanCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, source, tool, request, output_directory = std::move(output_directory),
                            output_prefix = std::move(output_prefix), complete = std::move(complete)]() mutable {
        ModelBooleanResult result;
        try {
            result = detail::run_boolean(source, tool, request, output_directory, output_prefix);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The selected models could not be combined.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void ModelBooleanJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool ModelBooleanJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
