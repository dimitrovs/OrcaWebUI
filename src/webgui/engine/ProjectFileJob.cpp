#include "ProjectFileJob.hpp"

#include "ProjectFileInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

ProjectFileJob::ProjectFileJob() = default;

ProjectFileJob::~ProjectFileJob()
{
    cancel_and_wait();
}

bool ProjectFileJob::start_save(const std::vector<ModelFile>& inputs,
                                const std::vector<ModelPlate>& plates,
                                std::uint64_t                 active_plate_id,
                                ProfileSelection               profiles,
                                const std::filesystem::path&  project_path,
                                ProjectFileCallback           complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    std::vector<ModelFile> inputs_copy = inputs;
    std::vector<ModelPlate> plates_copy = plates;
    m_operation.store(Operation::save, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, inputs = std::move(inputs_copy), plates = std::move(plates_copy),
                            active_plate_id, profiles = std::move(profiles),
                            project_path, complete = std::move(complete)]() mutable {
        ProjectFileResult result;
        try {
            result = detail::save_project_file(inputs, plates, active_plate_id, profiles, project_path);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The project could not be saved.";
        }
        m_operation.store(Operation::none, std::memory_order_release);
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

bool ProjectFileJob::start_inspection(const std::filesystem::path& project_path, ProjectFileCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_operation.store(Operation::inspect, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, project_path, complete = std::move(complete)]() mutable {
        ProjectFileResult result;
        try {
            result = detail::inspect_project_file(project_path);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The project file could not be read.";
        }
        m_operation.store(Operation::none, std::memory_order_release);
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void ProjectFileJob::cancel_and_wait()
{
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool ProjectFileJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

ProjectFileJob::Operation ProjectFileJob::operation() const
{
    return m_operation.load(std::memory_order_acquire);
}

} // namespace orca::web
