#pragma once

#include "model/SessionStore.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

enum class ModelCutAxis
{
    x,
    y,
    z,
};

struct ModelCutRequest
{
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    ModelCutAxis  axis{ModelCutAxis::z};
    double        position{0.5}; // 0 = minimum bound, 1 = maximum bound along `axis`.
    bool          keep_upper{true};
    bool          keep_lower{true};
    bool          keep_as_parts{false};
};

struct ModelCutOutput
{
    std::filesystem::path path;
    std::string           client_name;
    std::uint64_t         bytes{0};
};

struct ModelCutResult
{
    bool                       success{false};
    std::string                error;
    std::vector<ModelCutOutput> outputs;
};

using ModelCutCallback = std::function<void(ModelCutResult)>;

// Performs a native libslic3r plane cut on a worker so large meshes do not
// block the Wt session thread. Output files are written below output_directory
// with unique output_prefix-based names; the session commits them only after
// checking that the project still matches the input.
class ModelCutJob
{
public:
    ModelCutJob();
    ~ModelCutJob();

    ModelCutJob(const ModelCutJob&)            = delete;
    ModelCutJob& operator=(const ModelCutJob&) = delete;

    static bool available();

    bool start(const ModelFile& input, const ModelCutRequest& request,
               std::filesystem::path output_directory, std::string output_prefix,
               ModelCutCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
