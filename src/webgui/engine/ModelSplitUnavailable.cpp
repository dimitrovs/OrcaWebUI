#include "ModelSplitInternal.hpp"

namespace orca::web {

bool ModelSplitJob::available()
{
    return false;
}

namespace detail {

ModelSplitResult split_model(const ModelFile&, const ModelSplitRequest&,
                             const std::filesystem::path&, const std::string&)
{
    ModelSplitResult result;
    result.error = "This web build does not include OrcaSlicer mesh splitting support.";
    return result;
}

} // namespace detail

} // namespace orca::web
