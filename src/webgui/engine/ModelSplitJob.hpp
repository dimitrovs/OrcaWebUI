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

enum class ModelSplitMode
{
    objects,
    parts,
};

struct ModelSplitRequest
{
    std::uint64_t model_id{0};
    std::size_t   object_index{0};
    std::size_t   part_index{0};
    ModelSplitMode mode{ModelSplitMode::objects};
};

struct ModelSplitOutput
{
    std::filesystem::path path;
    std::string           client_name;
    std::uint64_t         bytes{0};
};

struct ModelSplitResult
{
    bool                         success{false};
    std::string                  error;
    std::vector<ModelSplitOutput> outputs;
    std::uint64_t                piece_count{0};
};

using ModelSplitCallback = std::function<void(ModelSplitResult)>;

class ModelSplitJob
{
public:
    ModelSplitJob();
    ~ModelSplitJob();

    ModelSplitJob(const ModelSplitJob&)            = delete;
    ModelSplitJob& operator=(const ModelSplitJob&) = delete;

    static bool available();

    bool start(const ModelFile& input, const ModelSplitRequest& request,
               std::filesystem::path output_directory, std::string output_prefix,
               ModelSplitCallback complete);
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
};

} // namespace orca::web
