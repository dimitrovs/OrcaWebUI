#pragma once

#include "ProjectFileJob.hpp"

#include <filesystem>
#include <vector>

namespace orca::web::detail {

ProjectFileResult save_project_file(const std::vector<ModelFile>& inputs,
                                    const std::vector<ModelPlate>& plates,
                                    std::uint64_t                 active_plate_id,
                                    const ProfileSelection&                     profiles,
                                    const std::filesystem::path&                project_path);
ProjectFileResult inspect_project_file(const std::filesystem::path& project_path);

} // namespace orca::web::detail
