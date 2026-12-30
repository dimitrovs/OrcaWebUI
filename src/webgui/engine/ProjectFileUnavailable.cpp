#include "ProjectFileInternal.hpp"

namespace orca::web {

bool ProjectFileJob::projects_available()
{
    return false;
}

namespace detail {

ProjectFileResult save_project_file(const std::vector<ModelFile>&,
                                    const std::vector<ModelPlate>&,
                                    std::uint64_t,
                                    const ProfileSelection&,
                                    const std::filesystem::path&)
{
    ProjectFileResult result;
    result.error = "This web build does not include OrcaSlicer project support.";
    return result;
}

ProjectFileResult inspect_project_file(const std::filesystem::path&)
{
    ProjectFileResult result;
    result.inspecting = true;
    result.error       = "This web build does not include OrcaSlicer project support.";
    return result;
}

} // namespace detail

} // namespace orca::web
