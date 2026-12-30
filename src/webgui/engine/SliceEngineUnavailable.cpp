#include "SliceEngineInternal.hpp"

namespace orca::web {

bool SliceJob::slicing_available()
{
    return false;
}

namespace detail {

SliceResult slice_files(const std::vector<ModelFile>&,
                        const std::filesystem::path&,
                        const ProfileSelection&,
                        const PlateSettings&,
                        std::atomic<bool>&,
                        const SliceProgressCallback&)
{
    SliceResult result;
    result.error = "This web build does not include the OrcaSlicer slicing engine.";
    return result;
}

} // namespace detail

} // namespace orca::web
