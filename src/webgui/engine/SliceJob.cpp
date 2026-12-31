#include "SliceJob.hpp"

#include "SliceEngineInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

SliceJob::SliceJob() = default;

SliceJob::~SliceJob()
{
    cancel_and_wait();
}

bool SliceJob::start(const std::vector<ModelFile>& inputs,
                     const std::filesystem::path&  gcode_path,
                     ProfileSelection               profiles,
                     SliceProgressCallback         progress,
                     SliceCompletionCallback       complete)
{
    detail::ensure_native_environment();
    return start(inputs, gcode_path, std::move(profiles), PlateSettings{}, std::move(progress),
                 std::move(complete));
}

bool SliceJob::start(const std::vector<ModelFile>& inputs,
                     const std::filesystem::path&  gcode_path,
                     ProfileSelection               profiles,
                     PlateSettings                 plate_settings,
                     SliceProgressCallback         progress,
                     SliceCompletionCallback       complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    std::vector<ModelFile> inputs_copy = inputs;
    m_worker = std::thread([this, inputs = std::move(inputs_copy), gcode_path, profiles = std::move(profiles),
                            plate_settings,
                            progress = std::move(progress), complete = std::move(complete)]() mutable {
        SliceResult result;
        try {
            result = detail::slice_files(inputs, gcode_path, profiles, plate_settings, m_canceled, progress);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "Slicing failed with an unknown error.";
        }
        if (complete)
            complete(std::move(result));
        m_running.store(false, std::memory_order_release);
    });
    return true;
}

void SliceJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void SliceJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool SliceJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
