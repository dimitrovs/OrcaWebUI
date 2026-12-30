#pragma once

#include "SliceJob.hpp"

#include <memory>

namespace Slic3r {
struct GCodeProcessorResult;
}

namespace orca::web::detail {

std::shared_ptr<ToolpathPreviewData> build_toolpath_preview(const Slic3r::GCodeProcessorResult& processed);

} // namespace orca::web::detail
