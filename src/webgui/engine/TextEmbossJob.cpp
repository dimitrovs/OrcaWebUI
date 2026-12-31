#include "TextEmbossJob.hpp"

#include "TextEmbossInternal.hpp"
#include "NativeEnvironment.hpp"

#include <exception>
#include <utility>

namespace orca::web {

TextEmbossJob::TextEmbossJob() = default;

TextEmbossJob::~TextEmbossJob()
{
    cancel_and_wait();
}

bool TextEmbossJob::start(const TextEmbossRequest& request,
                          std::filesystem::path output_directory,
                          std::string output_prefix,
                          TextEmbossCallback complete)
{
    return start(request, std::nullopt, std::move(output_directory), std::move(output_prefix),
                 std::move(complete));
}

bool TextEmbossJob::start(const TextEmbossRequest& request,
                          std::optional<ModelFile> target_model,
                          std::filesystem::path output_directory,
                          std::string output_prefix,
                          TextEmbossCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, request, target_model = std::move(target_model),
                            output_directory = std::move(output_directory),
                            output_prefix = std::move(output_prefix), complete = std::move(complete)]() mutable {
        TextEmbossResult result;
        try {
            result = detail::generate_text_model(request, target_model, output_directory, output_prefix, m_canceled);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "OrcaSlicer could not create the text object.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void TextEmbossJob::cancel_and_wait()
{
    m_canceled.store(true, std::memory_order_release);
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool TextEmbossJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
