#pragma once

#include "model/ProjectSettings.hpp"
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

struct RestoredModelFile
{
    std::filesystem::path path;
    std::string           client_name;
    std::string           media_type;
    std::uint64_t         bytes{0};
    ModelTransform        transform;
    std::size_t           plate_index{0};
    std::vector<ModelObjectState> objects;
};

struct ProjectFileResult
{
    bool             success{false};
    bool             inspecting{false};
    std::string      error;
    std::filesystem::path project_path;
    ProfileSelection profiles;
    std::uint64_t    bytes{0};
    std::vector<RestoredModelFile> restored_models;
    std::vector<ModelPlate>         restored_plates;
    std::size_t                    restored_active_plate_index{0};
    std::filesystem::path           restored_directory;
};

using ProjectFileCallback = std::function<void(ProjectFileResult)>;

// Project archives can contain large compressed geometry. They run through
// this one-at-a-time worker so a browser event never waits for archive I/O.
class ProjectFileJob
{
public:
    enum class Operation
    {
        none,
        save,
        inspect,
    };

    ProjectFileJob();
    ~ProjectFileJob();

    ProjectFileJob(const ProjectFileJob&)            = delete;
    ProjectFileJob& operator=(const ProjectFileJob&) = delete;

    static bool projects_available();

    bool start_save(const std::vector<ModelFile>& inputs,
                    const std::vector<ModelPlate>& plates,
                    std::uint64_t                 active_plate_id,
                    ProfileSelection               profiles,
                    const std::filesystem::path&  project_path,
                    ProjectFileCallback           complete);
    bool start_inspection(const std::filesystem::path& project_path, ProjectFileCallback complete);
    void cancel_and_wait();
    bool running() const;
    Operation operation() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<Operation> m_operation{Operation::none};
};

} // namespace orca::web
