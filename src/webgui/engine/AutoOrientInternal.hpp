#pragma once

#include "AutoOrientJob.hpp"

namespace orca::web::detail {

AutoOrientResult orient_models(const std::vector<AutoOrientMesh>& meshes);

} // namespace orca::web::detail
