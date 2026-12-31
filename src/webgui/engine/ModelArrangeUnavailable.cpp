#include "ModelArrangeInternal.hpp"

namespace orca::web {

bool ModelArrangeJob::available()
{
    return false;
}

namespace detail {

ModelArrangeResult arrange_models(const std::vector<ModelFile>&, const ModelArrangeRequest&)
{
    ModelArrangeResult result;
    result.error = "This web build does not include OrcaSlicer model arrangement support.";
    return result;
}

ModelFillBedResult fill_bed_models(const std::vector<ModelFile>&, const ModelFillBedRequest&)
{
    ModelFillBedResult result;
    result.error = "This web build does not include OrcaSlicer model arrangement support.";
    return result;
}

} // namespace detail

} // namespace orca::web
