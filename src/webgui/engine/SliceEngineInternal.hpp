#pragma once

#include "SliceJob.hpp"

#include <filesystem>
#include <vector>

namespace orca::web::detail {

SliceResult slice_files(const std::vector<ModelFile>& inputs,
                        const std::filesystem::path&                gcode_path,
                        const ProfileSelection&                     profiles,
                        const PlateSettings&                        plate_settings,
                        std::atomic<bool>&                          canceled,
                        const SliceProgressCallback&                progress);

} // namespace orca::web::detail
