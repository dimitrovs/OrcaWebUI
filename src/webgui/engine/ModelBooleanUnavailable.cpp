#include "ModelBooleanInternal.hpp"

namespace orca::web {

bool ModelBooleanJob::available()
{
    return false;
}

namespace detail {

ModelBooleanResult run_boolean(const ModelFile&, const ModelFile&, const ModelBooleanRequest&,
                               const std::filesystem::path&, const std::string&)
{
    ModelBooleanResult result;
    result.error = "This web build does not include OrcaSlicer mesh boolean support.";
    return result;
}

} // namespace detail

} // namespace orca::web
