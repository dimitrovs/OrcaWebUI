#include "ModelReplaceInternal.hpp"

namespace orca::web {

bool ModelReplaceJob::available()
{
    return false;
}

namespace detail {

ModelReplaceResult replace_model(const ModelFile&, const ModelReplaceRequest&,
                                 const std::filesystem::path&, const std::string&)
{
    ModelReplaceResult result;
    result.error = "This web build does not include OrcaSlicer model replacement support.";
    return result;
}

} // namespace detail

} // namespace orca::web
