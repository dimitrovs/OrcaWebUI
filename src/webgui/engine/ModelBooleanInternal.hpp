#pragma once

#include "ModelBooleanJob.hpp"

namespace orca::web::detail {

ModelBooleanResult run_boolean(const ModelFile& source, const ModelFile& tool,
                               const ModelBooleanRequest& request,
                               const std::filesystem::path& output_directory,
                               const std::string& output_prefix);

} // namespace orca::web::detail
