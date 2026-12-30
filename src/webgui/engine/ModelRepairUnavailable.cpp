#include "ModelRepairInternal.hpp"

namespace orca::web {

bool ModelRepairJob::available()
{
    return false;
}

namespace detail {

ModelRepairResult repair_model(const ModelFile&, const ModelRepairRequest&,
                               const std::filesystem::path&, const std::string&)
{
    ModelRepairResult result;
    result.error = "This web build does not include OrcaSlicer mesh repair support.";
    return result;
}

} // namespace detail

} // namespace orca::web
