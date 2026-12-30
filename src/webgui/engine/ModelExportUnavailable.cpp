#include "ModelExportInternal.hpp"

namespace orca::web {

bool ModelExportJob::available()
{
    return false;
}

namespace detail {

ModelExportResult export_model_stl(const ModelFile&, const std::filesystem::path& output)
{
    ModelExportResult result;
    result.path  = output;
    result.error = "This web build does not include OrcaSlicer model export support.";
    return result;
}

} // namespace detail

} // namespace orca::web
