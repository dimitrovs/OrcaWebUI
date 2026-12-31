#pragma once

#include "SliceJob.hpp"

#include <memory>
#include <cstdint>
#include <vector>

namespace Slic3r {
struct GCodeProcessorResult;
}

namespace orca::web::detail {

std::shared_ptr<ToolpathPreviewData> build_toolpath_preview(const Slic3r::GCodeProcessorResult& processed);
std::vector<std::uint32_t> build_used_filaments(const Slic3r::GCodeProcessorResult& processed);

} // namespace orca::web::detail
