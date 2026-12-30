#pragma once

#include "GCodeImportJob.hpp"

#include <atomic>
#include <filesystem>

namespace orca::web::detail {

SliceResult import_gcode_file(const std::filesystem::path& path, std::atomic<bool>& canceled);

} // namespace orca::web::detail
