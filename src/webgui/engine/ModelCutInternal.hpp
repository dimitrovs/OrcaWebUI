#pragma once

#include "ModelCutJob.hpp"

namespace orca::web::detail {

ModelCutResult cut_model(const ModelFile& input, const ModelCutRequest& request,
                         const std::filesystem::path& output_directory,
                         const std::string& output_prefix);

} // namespace orca::web::detail
