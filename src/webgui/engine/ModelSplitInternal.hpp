#pragma once

#include "ModelSplitJob.hpp"

namespace orca::web::detail {

ModelSplitResult split_model(const ModelFile& input, const ModelSplitRequest& request,
                             const std::filesystem::path& output_directory,
                             const std::string& output_prefix);

} // namespace orca::web::detail
