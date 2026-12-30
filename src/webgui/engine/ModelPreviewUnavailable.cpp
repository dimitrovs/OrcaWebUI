#include "ModelPreviewInternal.hpp"

namespace orca::web {

bool ModelPreviewJob::available()
{
    return false;
}

namespace detail {

ModelPreviewResult read_model_preview(const std::vector<ModelFile>&,
                                      const std::vector<std::array<double, 2>>&)
{
    ModelPreviewResult result;
    result.error = "This web build does not include the 3D model loader.";
    return result;
}

} // namespace detail

} // namespace orca::web
