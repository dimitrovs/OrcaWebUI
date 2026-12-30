#include "ModelSimplifyInternal.hpp"

namespace orca::web {

bool ModelSimplifyJob::available()
{
    return false;
}

namespace detail {

ModelSimplifyResult simplify_model(const ModelFile&, const ModelSimplifyRequest&,
                                   const std::filesystem::path&, const std::string&)
{
    ModelSimplifyResult result;
    result.error = "This web build does not include OrcaSlicer mesh simplification support.";
    return result;
}

} // namespace detail

} // namespace orca::web
