#pragma once

#include "ModelPreviewJob.hpp"

#include <filesystem>
#include <array>
#include <vector>

namespace orca::web::detail {

ModelPreviewResult read_model_preview(const std::vector<ModelFile>& inputs,
                                      const std::vector<std::array<double, 2>>& printable_area);

} // namespace orca::web::detail
