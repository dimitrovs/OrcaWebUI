#include "CalibrationJob.hpp"

#include "CalibrationEngineInternal.hpp"
#include "NativeEnvironment.hpp"

#include <cmath>
#include <exception>
#include <iomanip>
#include <locale>
#include <sstream>
#include <utility>

namespace orca::web {

CalibrationJob::CalibrationJob() = default;

CalibrationJob::~CalibrationJob()
{
    cancel_and_wait();
}

bool CalibrationJob::start(CalibrationRequest request, ProgressCallback progress, CompletionCallback complete)
{
    detail::ensure_native_environment();
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, request = std::move(request), progress = std::move(progress),
                            complete = std::move(complete)]() mutable {
        SliceResult result;
        try {
            result = detail::run_calibration(request, m_canceled, progress);
        } catch (const std::exception& error) {
            result.error = error.what();
        } catch (...) {
            result.error = "The calibration test could not be generated.";
        }
        m_running.store(false, std::memory_order_release);
        if (complete)
            complete(std::move(result));
    });
    return true;
}

void CalibrationJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void CalibrationJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool CalibrationJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

namespace {

std::string format_override_number(double value)
{
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::setprecision(6) << value;
    return output.str();
}

} // namespace

CalibrationResultSpec calibration_result_spec(const CalibrationParameters& params)
{
    CalibrationResultSpec spec;
    switch (params.kind) {
    case CalibrationKind::temperature_tower:
        spec = {"Measured nozzle temperature (C)", 155.0, 500.0};
        break;
    case CalibrationKind::max_volumetric_speed:
        spec = {"Measured maximum volumetric speed (mm3/s)", 0.1, 1000.0};
        break;
    case CalibrationKind::pressure_advance_line:
    case CalibrationKind::pressure_advance_tower:
    case CalibrationKind::pressure_advance_pattern:
        spec = {"Measured pressure-advance value", 0.0, 2.0};
        break;
    case CalibrationKind::flow_rate:
        spec = {"Measured filament flow ratio", 0.01, 2.0};
        break;
    case CalibrationKind::retraction_tower:
        spec = {"Measured retraction length (mm)", 0.0, 20.0};
        break;
    case CalibrationKind::vfa_tower:
        spec = {"Measured outer-wall speed (mm/s)", 0.1, 1000.0};
        break;
    case CalibrationKind::cornering:
        spec = params.cornering_junction_deviation
                   ? CalibrationResultSpec{"Measured junction deviation (mm)", 0.001, 0.3}
                   : CalibrationResultSpec{"Measured cornering jerk (mm/s)", 0.001, 100.0};
        break;
    case CalibrationKind::input_shaping_frequency:
        spec = {"Measured input-shaping frequency (Hz)", 0.1, 500.0};
        break;
    case CalibrationKind::input_shaping_damping:
        spec = {"Measured input-shaping damping ratio", 0.0, 1.0};
        break;
    default:
        break;
    }
    return spec;
}

CalibrationApplyResult apply_calibration_result(ProfileSelection& selection,
                                                const CalibrationParameters& params,
                                                double measured)
{
    CalibrationApplyResult result;
    const CalibrationResultSpec spec = calibration_result_spec(params);
    if (spec.label.empty()) {
        result.error = "This calibration mode cannot be applied to project settings.";
        return result;
    }
    if (!std::isfinite(measured) || measured < spec.minimum || measured > spec.maximum) {
        result.error = "Enter a value within " + format_override_number(spec.minimum) + " to " +
                       format_override_number(spec.maximum) + ".";
        return result;
    }

    const std::string value = format_override_number(measured);
    switch (params.kind) {
    case CalibrationKind::temperature_tower: {
        const std::string temperature = std::to_string(std::lround(measured));
        selection.overrides["nozzle_temperature"] = temperature;
        selection.overrides["nozzle_temperature_initial_layer"] = temperature;
        break;
    }
    case CalibrationKind::max_volumetric_speed:
        selection.overrides["filament_max_volumetric_speed"] = value;
        break;
    case CalibrationKind::pressure_advance_line:
    case CalibrationKind::pressure_advance_tower:
    case CalibrationKind::pressure_advance_pattern:
        selection.overrides["enable_pressure_advance"] = "1";
        selection.overrides["pressure_advance"] = value;
        break;
    case CalibrationKind::flow_rate:
        selection.overrides["filament_flow_ratio"] = value;
        break;
    case CalibrationKind::retraction_tower:
        selection.overrides["retraction_length"] = value;
        break;
    case CalibrationKind::vfa_tower:
        selection.overrides["outer_wall_speed"] = value;
        break;
    case CalibrationKind::cornering:
        selection.overrides[params.cornering_junction_deviation
                                ? "default_junction_deviation"
                                : "default_jerk"] = value;
        break;
    case CalibrationKind::input_shaping_frequency:
    case CalibrationKind::input_shaping_damping: {
        if (!params.shaper_type.empty())
            selection.native_overrides["input_shaping_type"] = params.shaper_type;
        const bool frequency_test = params.kind == CalibrationKind::input_shaping_frequency;
        selection.native_overrides["input_shaping_freq_x"] =
            frequency_test ? value : format_override_number(params.auxiliary_start);
        selection.native_overrides["input_shaping_freq_y"] =
            frequency_test ? value : format_override_number(params.auxiliary_end);
        const std::string damping =
            frequency_test ? format_override_number(params.input_shaping_damping) : value;
        selection.native_overrides["input_shaping_damp_x"] = damping;
        selection.native_overrides["input_shaping_damp_y"] = damping;
        break;
    }
    default:
        break;
    }

    result.ok = true;
    result.summary = spec.label + ": " + value;
    return result;
}

} // namespace orca::web
