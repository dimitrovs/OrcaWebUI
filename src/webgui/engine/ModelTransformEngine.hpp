#pragma once

#include "model/ModelTransform.hpp"

namespace Slic3r {
class Model;
}

namespace orca::web {
struct ModelFile;
}

namespace orca::web::detail {

void apply_model_transform(Slic3r::Model& model, const ModelTransform& transform);
void apply_model_primitives(Slic3r::Model& model, const ModelFile& input);
void apply_model_structure(Slic3r::Model& model, const ModelFile& input);

} // namespace orca::web::detail
