#include "ModelPaintInternal.hpp"

namespace orca::web {

bool ModelPaintJob::available()
{
    return false;
}

namespace detail {

ModelPaintResult paint_model_facets(const ModelFile&, const ModelPaintRequest&,
                                    const std::filesystem::path&, const std::string&)
{
    ModelPaintResult result;
    result.error = "This web build does not include OrcaSlicer facet painting support.";
    return result;
}

} // namespace detail

} // namespace orca::web
