#pragma once

#include "ModelSimplifyJob.hpp"

namespace orca::web::detail {

ModelSimplifyResult simplify_model(const ModelFile& input, const ModelSimplifyRequest& request,
                                   const std::filesystem::path& output_directory,
                                   const std::string& output_prefix);

} // namespace orca::web::detail
