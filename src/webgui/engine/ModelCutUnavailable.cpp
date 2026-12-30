#include "ModelCutInternal.hpp"

namespace orca::web {

bool ModelCutJob::available()
{
    return false;
}

namespace detail {

ModelCutResult cut_model(const ModelFile&, const ModelCutRequest&,
                         const std::filesystem::path&, const std::string&)
{
    ModelCutResult result;
    result.error = "This web build does not include OrcaSlicer plane-cut support.";
    return result;
}

} // namespace detail

} // namespace orca::web
