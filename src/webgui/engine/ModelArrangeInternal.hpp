#pragma once

#include "ModelArrangeJob.hpp"

#include <vector>

namespace orca::web::detail {

ModelArrangeResult arrange_models(const std::vector<ModelFile>& inputs, const ModelArrangeRequest& request);

} // namespace orca::web::detail
