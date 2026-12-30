#include "LayerHeightProfileInternal.hpp"

namespace orca::web {

bool LayerHeightProfileJob::available()
{
    return false;
}

namespace detail {

LayerProfileResult read_layer_profile(const LayerProfileRequest& request)
{
    LayerProfileResult result;
    result.operation = request.operation;
    result.error = "This web build does not include the native variable layer height engine.";
    return result;
}

} // namespace detail

} // namespace orca::web
