#pragma once

#include "ModelRepairJob.hpp"

namespace orca::web::detail {

ModelRepairResult repair_model(const ModelFile& input, const ModelRepairRequest& request,
                               const std::filesystem::path& output_directory,
                               const std::string& output_prefix);

} // namespace orca::web::detail
