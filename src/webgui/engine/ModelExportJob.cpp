#include "ModelExportJob.hpp"

#include "ModelExportInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

ModelExportJob::ModelExportJob() = default;

ModelExportJob::~ModelExportJob()
{
    cancel_and_wait();
}

bool ModelExportJob::start(const ModelFile& input, const std::filesystem::path& output,
                           ModelExportCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, input, output, complete = std::move(complete)]() mutable {
        ModelExportResult result;
        try {
            result = detail::export_model_stl(input, output);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The model could not be exported.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void ModelExportJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool ModelExportJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
