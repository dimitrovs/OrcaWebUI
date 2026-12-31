#include "ModelRepairJob.hpp"

#include "ModelRepairInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

ModelRepairJob::ModelRepairJob() = default;

ModelRepairJob::~ModelRepairJob()
{
    cancel_and_wait();
}

bool ModelRepairJob::start(const ModelFile& input, const ModelRepairRequest& request,
                           std::filesystem::path output_directory, std::string output_prefix,
                           ModelRepairCallback complete)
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
        ModelRepairResult result;
        try {
            result = detail::repair_model(input, request, output_directory, output_prefix);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The selected mesh could not be repaired.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void ModelRepairJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool ModelRepairJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
