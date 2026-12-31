#include "CalibrationEngineInternal.hpp"

#include <cmath>

namespace orca::web {

bool CalibrationJob::available()
{
    return false;
}

bool calibration_default_params(const ProfileSelection&, CalibrationKind kind, CalibrationParameters& params)
{
    params = {};
    params.kind = kind;
    return false;
}

double calibration_round_temperature(double temperature)
{
    return std::floor(temperature / 5.0) * 5.0;
}

namespace detail {

SliceResult run_calibration(const CalibrationRequest&,
                            std::atomic<bool>&,
                            const SliceProgressCallback&)
{
    SliceResult result;
    result.error = "This web build does not include the native calibration engine.";
    return result;
}

} // namespace detail

} // namespace orca::web
