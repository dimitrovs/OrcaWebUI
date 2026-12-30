#include "GCodeImportInternal.hpp"

namespace orca::web {

bool GCodeImportJob::available()
{
    return false;
}

namespace detail {

SliceResult import_gcode_file(const std::filesystem::path&,
                              std::atomic<bool>&)
{
    SliceResult result;
    result.error = "This web build does not include the native G-code processor.";
    return result;
}

} // namespace detail

} // namespace orca::web
