#pragma once

#include "CalibrationJob.hpp"

namespace orca::web::detail {

SliceResult run_calibration(const CalibrationRequest& request,
                            std::atomic<bool>& canceled,
                            const SliceProgressCallback& progress);

} // namespace orca::web::detail
