#pragma once

#include "ModelPaintJob.hpp"

namespace orca::web::detail {

ModelPaintResult paint_model_facets(const ModelFile& input, const ModelPaintRequest& request,
                                    const std::filesystem::path& output_directory,
                                    const std::string& output_prefix);

} // namespace orca::web::detail
