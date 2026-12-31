#pragma once

#include "SliceJob.hpp"
#include "model/ProjectSettings.hpp"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace orca::web {

enum class CalibrationKind
{
    temperature_tower,
    max_volumetric_speed,
    pressure_advance_line,
    pressure_advance_tower,
    pressure_advance_pattern,
    flow_rate,
    retraction_tower,
    vfa_tower,
    cornering,
    input_shaping_frequency,
    input_shaping_damping,
};

struct CalibrationParameters
{
    CalibrationKind kind{CalibrationKind::temperature_tower};
    int             filament_id{0};
    int             extruder_id{0};
    double          start{0.0};
    double          end{1.0};
    double          step{0.1};
    double          auxiliary_start{0.0};
    double          auxiliary_end{0.0};
    double          input_shaping_damping{0.15};
    std::string     shaper_type;
    std::vector<std::string> shaper_types;
    bool            print_numbers{false};
    bool            nozzle_based_resize{true};
    bool            input_shaping_single_axis{false};
    bool            cornering_junction_deviation{false};
    bool            vfa_auto_adjust{true};
    std::vector<double> accelerations;
    std::vector<double> speeds;
    bool            flow_linear{true};
    int             flow_pass{1};
    bool            flow_monotonic{false};
};

struct CalibrationRequest
{
    CalibrationParameters params;
    ProfileSelection    profiles;
    std::filesystem::path gcode_path;
    std::string           display_name;
};

struct CalibrationResultSpec
{
    std::string label;
    double      minimum{0.0};
    double      maximum{1000.0};
};

struct CalibrationApplyResult
{
    bool        ok{false};
    std::string error;
    std::string summary;
};

bool calibration_default_params(const ProfileSelection& profiles, CalibrationKind kind,
                                CalibrationParameters& params);
double calibration_round_temperature(double temperature);
CalibrationResultSpec calibration_result_spec(const CalibrationParameters& params);
CalibrationApplyResult apply_calibration_result(ProfileSelection& selection,
                                                const CalibrationParameters& params,
                                                double measured);

// Runs the native calibration G-code generators and the real libslic3r print
// pipeline on a worker thread. The browser supplies only validated parameters;
// model preparation, slicing, cancellation and output stay in this process.
class CalibrationJob
{
public:
    using ProgressCallback   = SliceProgressCallback;
    using CompletionCallback = SliceCompletionCallback;

    CalibrationJob();
    ~CalibrationJob();

    CalibrationJob(const CalibrationJob&) = delete;
    CalibrationJob& operator=(const CalibrationJob&) = delete;

    static bool available();

    bool start(CalibrationRequest request, ProgressCallback progress, CompletionCallback complete);
    void cancel();
    void cancel_and_wait();
    bool running() const;

private:
    std::thread       m_worker;
    std::mutex        m_worker_mutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_canceled{false};
};

} // namespace orca::web
