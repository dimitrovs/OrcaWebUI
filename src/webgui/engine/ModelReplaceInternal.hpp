#pragma once

#include "ModelReplaceJob.hpp"

namespace orca::web::detail {

ModelReplaceResult replace_model(const ModelFile& input, const ModelReplaceRequest& request,
                                 const std::filesystem::path& output_directory,
                                 const std::string& output_prefix);

} // namespace orca::web::detail
