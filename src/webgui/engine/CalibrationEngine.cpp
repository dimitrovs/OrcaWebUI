#include "CalibrationEngineInternal.hpp"

#include "ModelTransformEngine.hpp"
#include "ProfileBundleInternal.hpp"
#include "ToolpathPreview.hpp"

#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/CutUtils.hpp>
#include <libslic3r/Flow.hpp>
#include <libslic3r/GCode/GCodeProcessor.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/Print.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/calib.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace orca::web {

bool CalibrationJob::available()
{
    return true;
}

Slic3r::CalibMode calibration_mode(CalibrationKind kind)
{
    switch (kind) {
    case CalibrationKind::temperature_tower: return Slic3r::CalibMode::Calib_Temp_Tower;
    case CalibrationKind::max_volumetric_speed: return Slic3r::CalibMode::Calib_Vol_speed_Tower;
    case CalibrationKind::pressure_advance_line: return Slic3r::CalibMode::Calib_PA_Line;
    case CalibrationKind::retraction_tower: return Slic3r::CalibMode::Calib_Retraction_tower;
    }
    return Slic3r::CalibMode::Calib_None;
}

bool calibration_default_params(CalibrationKind kind, CalibrationParameters& params)
{
    const Slic3r::Calib_Params defaults =
        Slic3r::calib_default_params(calibration_mode(kind), Slic3r::DynamicPrintConfig{});
    params = {};
    params.kind = kind;
    params.start = defaults.start;
    params.end = defaults.end;
    params.step = kind == CalibrationKind::temperature_tower ? 5.0 : defaults.step;
    params.print_numbers = defaults.print_numbers;
    params.nozzle_based_resize = defaults.nozzle_based_resize;
    return true;
}

double calibration_round_temperature(double temperature)
{
    return Slic3r::round_calib_temp(temperature);
}

namespace detail {
namespace {

constexpr double epsilon = 1.0e-6;

class PrintCancelMonitor
{
public:
    PrintCancelMonitor(Slic3r::Print& print, std::atomic<bool>& canceled)
        : m_print(print), m_canceled(canceled),
          m_worker([this]() {
              while (!m_stop.load(std::memory_order_acquire)) {
                  if (m_canceled.load(std::memory_order_acquire))
                      m_print.cancel();
                  std::this_thread::sleep_for(std::chrono::milliseconds(50));
              }
          })
    {}

    ~PrintCancelMonitor()
    {
        m_stop.store(true, std::memory_order_release);
        m_worker.join();
    }

private:
    Slic3r::Print&     m_print;
    std::atomic<bool>& m_canceled;
    std::atomic<bool>  m_stop{false};
    std::thread        m_worker;
};

template<typename Value, typename Option>
void set_config_values(Slic3r::DynamicPrintConfig& config, const std::string& key, Value value)
{
    auto* option = config.option<Option>(key);
    if (option == nullptr)
        return;
    for (auto& entry : option->values)
        entry = value;
}

SliceResult failure(std::string message)
{
    SliceResult result;
    result.calibration = true;
    result.error = std::move(message);
    return result;
}

const char* parameter_error_message(Slic3r::CalibParamsError error, Slic3r::CalibMode mode)
{
    switch (error) {
    case Slic3r::CalibParamsError::None: return "";
    case Slic3r::CalibParamsError::Damping:
        return "The damping ratio must be between 0 and 1, with the start below the end.";
    case Slic3r::CalibParamsError::AccelBelowSpeed:
        return "Each acceleration value must be greater than every speed value.";
    case Slic3r::CalibParamsError::BeltMethod:
        return "This calibration method is not available on a belt printer.";
    case Slic3r::CalibParamsError::Range:
        switch (mode) {
        case Slic3r::CalibMode::Calib_Temp_Tower:
            return "Use a descending temperature range within 155 to 500 C, separated by at least 5 C.";
        case Slic3r::CalibMode::Calib_Vol_speed_Tower:
            return "Use a positive volumetric-speed range with a positive step and an end above the start.";
        case Slic3r::CalibMode::Calib_Retraction_tower:
            return "Use a non-negative retraction length range with a positive step and an end above the start.";
        case Slic3r::CalibMode::Calib_PA_Line:
        case Slic3r::CalibMode::Calib_PA_Pattern:
        case Slic3r::CalibMode::Calib_PA_Tower:
            return "Use a non-negative pressure-advance range with a positive step and an end above the start.";
        default: return "The calibration range is invalid.";
        }
    }
    return "The calibration parameters are invalid.";
}

bool cut_horizontal(Slic3r::Model& model, std::size_t object_index, double z,
                    Slic3r::ModelObjectCutAttributes attributes, std::string& error)
{
    if (object_index >= model.objects.size() || model.objects[object_index] == nullptr ||
        model.objects[object_index]->instances.empty()) {
        error = "The calibration test model has no object to trim.";
        return false;
    }
    Slic3r::ModelObject* object = model.objects[object_index];
    const Slic3r::Vec3d instance_offset = object->instances.front()->get_offset();
    const Slic3r::Transform3d cut_matrix =
        Slic3r::Geometry::translation_transform(z * Slic3r::Vec3d::UnitZ() - instance_offset);
    Slic3r::Cut cut(object, 0, cut_matrix,
                    attributes | Slic3r::ModelObjectCutAttribute::KeepPaint |
                        Slic3r::ModelObjectCutAttribute::InvalidateCutInfo);
    const Slic3r::ModelObjectPtrs& pieces = cut.perform_with_plane();
    if (pieces.empty()) {
        error = "The calibration model could not be trimmed to the requested range.";
        return false;
    }
    model.delete_object(object_index);
    for (Slic3r::ModelObject* piece : pieces) {
        if (piece == nullptr || model.add_object(*piece) == nullptr) {
            error = "The trimmed calibration model could not be rebuilt.";
            return false;
        }
    }
    return true;
}

void center_model_on_bed(Slic3r::Model& model, const Slic3r::DynamicPrintConfig& config)
{
    const auto* area = config.option<Slic3r::ConfigOptionPoints>("printable_area");
    if (area == nullptr || area->values.empty() || model.objects.empty())
        return;
    const Slic3r::BoundingBoxf bed = Slic3r::get_extents(area->values);
    const Slic3r::BoundingBoxf3 bounds = model.bounding_box_exact();
    if (!bounds.defined)
        return;
    const Slic3r::Vec3d shift(bed.center().x() - bounds.center().x(),
                              bed.center().y() - bounds.center().y(),
                              -bounds.min.z());
    for (Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr)
            continue;
        for (Slic3r::ModelInstance* instance : object->instances) {
            if (instance != nullptr)
                instance->set_offset(instance->get_offset() + shift);
        }
        object->invalidate_bounding_box();
        object->ensure_on_bed();
    }
}

void assign_calibration_filament(Slic3r::Model& model, int filament_id)
{
    if (filament_id <= 0)
        return;
    for (Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr)
            continue;
        object->config.set_key_value("extruder", new Slic3r::ConfigOptionInt(filament_id + 1));
        for (Slic3r::ModelVolume* volume : object->volumes)
            if (volume != nullptr)
                volume->config.erase("extruder");
    }
}

double nozzle_diameter(const Slic3r::DynamicPrintConfig& config, int extruder_id)
{
    const auto* option = config.option<Slic3r::ConfigOptionFloats>("nozzle_diameter");
    if (option == nullptr || option->values.empty())
        return 0.4;
    const std::size_t index = std::min<std::size_t>(
        static_cast<std::size_t>(std::max(extruder_id, 0)), option->values.size() - 1);
    return option->values[index] > 0.0 ? option->values[index] : 0.4;
}

void setup_temperature(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
                       Slic3r::Calib_Params& params, std::string& error)
{
    constexpr double base_nozzle = 0.4;
    constexpr double block_height = 10.0;
    constexpr int temperature_step = 5;
    params.start = Slic3r::round_calib_temp(params.start);
    params.end = Slic3r::round_calib_temp(params.end);

    config.set_key_value("resonance_avoidance", new Slic3r::ConfigOptionBool(false));
    set_config_values<int, Slic3r::ConfigOptionInts>(config, "nozzle_temperature_initial_layer",
                                                     static_cast<int>(std::lround(params.start)));
    set_config_values<int, Slic3r::ConfigOptionInts>(config, "nozzle_temperature",
                                                     static_cast<int>(std::lround(params.start)));
    config.set_key_value("enable_wrapping_detection", new Slic3r::ConfigOptionBool(false));

    Slic3r::ModelObject* object = model.objects.front();
    if (object == nullptr || object->instances.empty()) {
        error = "The temperature tower model has no printable object.";
        return;
    }

    const double end_blocks = std::lround((500.0 - params.end) / temperature_step + 1.0);
    if (end_blocks > 0.0) {
        const double height = end_blocks * block_height - epsilon;
        if (height < object->bounding_box_exact().size().z() &&
            !cut_horizontal(model, 0, height, Slic3r::ModelObjectCutAttribute::KeepLower, error))
            return;
    }
    object = model.objects.front();
    const double start_blocks = std::lround((500.0 - params.start) / temperature_step);
    if (start_blocks > 0.0) {
        const double height = start_blocks * block_height + epsilon;
        if (height < object->bounding_box_exact().size().z() &&
            !cut_horizontal(model, 0, height, Slic3r::ModelObjectCutAttribute::KeepUpper, error))
            return;
    }
    object = model.objects.front();
    if (object == nullptr || object->instances.empty()) {
        error = "The temperature tower range did not leave a printable tower.";
        return;
    }

    const double nozzle = nozzle_diameter(config, params.extruder_id);
    const double scale = nozzle / base_nozzle;
    if (params.nozzle_based_resize && std::abs(scale - 1.0) > epsilon)
        object->scale(scale, scale, scale);

    if (params.nozzle_based_resize) {
        object->config.set_key_value("layer_height", new Slic3r::ConfigOptionFloat(nozzle / 2.0));
        config.set_key_value("initial_layer_print_height", new Slic3r::ConfigOptionFloat(nozzle / 2.0));
    }
    object->config.set_key_value("brim_type",
                                 new Slic3r::ConfigOptionEnum<Slic3r::BrimType>(Slic3r::BrimType::btOuterOnly));
    object->config.set_key_value("brim_width", new Slic3r::ConfigOptionFloat(5.0));
    object->config.set_key_value("brim_object_gap", new Slic3r::ConfigOptionFloat(0.0));
    object->config.set_key_value("alternate_extra_wall", new Slic3r::ConfigOptionBool(false));
    object->config.set_key_value("seam_slope_type",
                                 new Slic3r::ConfigOptionEnum<Slic3r::SeamScarfType>(Slic3r::SeamScarfType::None));
    object->config.set_key_value("overhang_reverse", new Slic3r::ConfigOptionBool(false));
    object->config.set_key_value("precise_z_height", new Slic3r::ConfigOptionBool(false));
}

void setup_max_volumetric_speed(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
                                Slic3r::Calib_Params& params, std::string& error)
{
    Slic3r::ModelObject* object = model.objects.front();
    if (object == nullptr || object->instances.empty()) {
        error = "The volumetric-speed test model has no printable object.";
        return;
    }
    const double nozzle = nozzle_diameter(config, params.extruder_id);
    const double line_width = nozzle * 1.75;
    const double layer_height = nozzle * 0.8;

    if (const auto* area = config.option<Slic3r::ConfigOptionPoints>("printable_area");
        area != nullptr && !area->values.empty()) {
        const Slic3r::BoundingBoxf bed = Slic3r::get_extents(area->values);
        const double width = object->bounding_box_exact().size().x();
        if (width > 0.0) {
            const double scale = (bed.size().x() - 10.0) / width;
            if (scale < 1.0)
                object->scale(scale, 1.0, 1.0);
        }
    }

    if (auto* max_layer = config.option<Slic3r::ConfigOptionFloats>("max_layer_height"); max_layer != nullptr) {
        for (double& value : max_layer->values)
            if (value < layer_height)
                value = layer_height;
    }
    double maximum_volumetric_speed = 0.0;
    if (const auto* option = config.option<Slic3r::ConfigOptionFloats>("filament_max_volumetric_speed");
        option != nullptr && !option->values.empty())
        maximum_volumetric_speed = option->get_at(0);
    set_config_values<double, Slic3r::ConfigOptionFloats>(
        config, "filament_max_volumetric_speed", std::max(maximum_volumetric_speed, 200.0));
    set_config_values<double, Slic3r::ConfigOptionFloats>(config, "slow_down_layer_time", 0.0);
    config.set_key_value("resonance_avoidance", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("timelapse_type",
                         new Slic3r::ConfigOptionEnum<Slic3r::TimelapseType>(Slic3r::TimelapseType::tlTraditional));
    config.set_key_value("spiral_mode", new Slic3r::ConfigOptionBool(true));
    config.set_key_value("spiral_starting_flow_ratio", new Slic3r::ConfigOptionFloat(1.0));
    config.set_key_value("max_volumetric_extrusion_rate_slope", new Slic3r::ConfigOptionFloat(0.0));
    config.set_key_value("enable_wrapping_detection", new Slic3r::ConfigOptionBool(false));

    Slic3r::ModelConfig& object_config = object->config;
    object_config.set_key_value("enable_overhang_speed", new Slic3r::ConfigOptionBoolsNullable(1, false));
    object_config.set_key_value("wall_loops", new Slic3r::ConfigOptionInt(1));
    object_config.set_key_value("alternate_extra_wall", new Slic3r::ConfigOptionBool(false));
    object_config.set_key_value("top_shell_layers", new Slic3r::ConfigOptionInt(0));
    object_config.set_key_value("bottom_shell_layers", new Slic3r::ConfigOptionInt(0));
    object_config.set_key_value("sparse_infill_density", new Slic3r::ConfigOptionPercent(0));
    object_config.set_key_value("outer_wall_line_width", new Slic3r::ConfigOptionFloatOrPercent(line_width, false));
    object_config.set_key_value("layer_height", new Slic3r::ConfigOptionFloat(layer_height));
    object_config.set_key_value("brim_type",
                                new Slic3r::ConfigOptionEnum<Slic3r::BrimType>(Slic3r::BrimType::btOuterAndInner));
    object_config.set_key_value("brim_width", new Slic3r::ConfigOptionFloat(5.0));
    object_config.set_key_value("brim_object_gap", new Slic3r::ConfigOptionFloat(0.0));
    object_config.set_key_value("precise_z_height", new Slic3r::ConfigOptionBool(false));

    const double height = (params.end - params.start + 1.0) / params.step;
    if (height < object->bounding_box_exact().size().z() &&
        !cut_horizontal(model, 0, height, Slic3r::ModelObjectCutAttribute::KeepLower, error))
        return;

    const auto* flow_option = config.option<Slic3r::ConfigOptionFloatsNullable>("filament_flow_ratio");
    const double flow_ratio = flow_option != nullptr && !flow_option->values.empty() ? flow_option->get_at(0) : 1.0;
    const double mm3_per_mm = Slic3r::Flow(line_width, layer_height, nozzle).mm3_per_mm() * flow_ratio;
    if (!std::isfinite(mm3_per_mm) || mm3_per_mm <= 0.0) {
        error = "The selected nozzle and filament settings cannot produce a volumetric-speed test.";
        return;
    }
    params.end /= mm3_per_mm;
    params.start /= mm3_per_mm;
    params.step /= mm3_per_mm;
}

void setup_retraction(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
                      Slic3r::Calib_Params& params, std::string& error)
{
    Slic3r::ModelObject* object = model.objects.front();
    if (object == nullptr || object->instances.empty()) {
        error = "The retraction tower model has no printable object.";
        return;
    }
    const double nozzle = nozzle_diameter(config, params.extruder_id);
    const double layer_height = nozzle <= 0.1 ? 0.05 : nozzle <= 0.2 ? 0.1 : 0.2;
    if (auto* max_layer = config.option<Slic3r::ConfigOptionFloats>("max_layer_height"); max_layer != nullptr) {
        for (double& value : max_layer->values)
            if (value < layer_height)
                value = layer_height;
    }

    config.set_key_value("enable_wrapping_detection", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("wipe_inward", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("retract_after_outer_wall", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("resonance_avoidance", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("use_firmware_retraction", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("initial_layer_print_height", new Slic3r::ConfigOptionFloat(layer_height));

    object->config.set_key_value("wall_loops", new Slic3r::ConfigOptionInt(2));
    object->config.set_key_value("top_shell_layers", new Slic3r::ConfigOptionInt(0));
    object->config.set_key_value("bottom_shell_layers", new Slic3r::ConfigOptionInt(3));
    object->config.set_key_value("sparse_infill_density", new Slic3r::ConfigOptionPercent(0));
    object->config.set_key_value("layer_height", new Slic3r::ConfigOptionFloat(layer_height));
    object->config.set_key_value("alternate_extra_wall", new Slic3r::ConfigOptionBool(false));
    object->config.set_key_value("seam_position",
                                 new Slic3r::ConfigOptionEnum<Slic3r::SeamPosition>(Slic3r::SeamPosition::spAligned));
    object->config.set_key_value("wall_sequence",
                                 new Slic3r::ConfigOptionEnum<Slic3r::WallSequence>(Slic3r::WallSequence::InnerOuter));
    object->config.set_key_value("overhang_reverse", new Slic3r::ConfigOptionBool(false));
    object->config.set_key_value("precise_z_height", new Slic3r::ConfigOptionBool(false));
    object->config.set_key_value("seam_slope_type",
                                 new Slic3r::ConfigOptionEnum<Slic3r::SeamScarfType>(Slic3r::SeamScarfType::None));

    const double height = 1.0 + 0.4 + (params.end - params.start) / params.step - epsilon;
    if (height < object->bounding_box_exact().size().z() &&
        !cut_horizontal(model, 0, height, Slic3r::ModelObjectCutAttribute::KeepLower, error))
        return;
}

void setup_pressure_advance_line(Slic3r::DynamicPrintConfig& config)
{
    config.set_key_value("overhang_reverse", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("precise_z_height", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("wipe_inward", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("retract_after_outer_wall", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("resonance_avoidance", new Slic3r::ConfigOptionBool(false));
}

} // namespace

SliceResult run_calibration(const CalibrationRequest& request,
                            std::atomic<bool>& canceled,
                            const SliceProgressCallback& progress)
{
    if (canceled.load(std::memory_order_acquire)) {
        SliceResult result;
        result.calibration = true;
        result.canceled = true;
        return result;
    }
    if (request.gcode_path.empty())
        return failure("No output path was provided for the calibration test.");

    Slic3r::Calib_Params params;
    params.mode = calibration_mode(request.params.kind);
    params.filament_id = request.params.filament_id;
    params.extruder_id = request.params.extruder_id;
    params.start = request.params.start;
    params.end = request.params.end;
    params.step = request.params.step;
    params.print_numbers = request.params.print_numbers;
    params.nozzle_based_resize = request.params.nozzle_based_resize;
    switch (params.mode) {
    case Slic3r::CalibMode::Calib_Temp_Tower:
    case Slic3r::CalibMode::Calib_Vol_speed_Tower:
    case Slic3r::CalibMode::Calib_PA_Line:
    case Slic3r::CalibMode::Calib_Retraction_tower: break;
    default: return failure("This calibration mode is not available in the web interface.");
    }

    try {
        if (progress)
            progress({2, "Resolving project profiles"});
        std::string profile_error;
        Slic3r::DynamicPrintConfig config = profile_config(request.profiles, profile_error);
        if (!profile_error.empty() || config.empty())
            return failure(profile_error.empty() ? "The selected project profiles could not be resolved." : profile_error);

        if (params.mode == Slic3r::CalibMode::Calib_Temp_Tower) {
            params.start = Slic3r::round_calib_temp(params.start);
            params.end = Slic3r::round_calib_temp(params.end);
        }
        if (const Slic3r::CalibParamsError error = Slic3r::check_calib_params(params, config);
            error != Slic3r::CalibParamsError::None)
            return failure(parameter_error_message(error, params.mode));

        const std::vector<std::string> selected = selected_filaments(request.profiles);
        if (params.filament_id < 0 || static_cast<std::size_t>(params.filament_id) >= selected.size())
            return failure("Select a filament profile for the calibration test.");
        if (params.extruder_id < 0)
            return failure("The calibration filament is not mapped to an extruder.");

        std::filesystem::path asset;
        const std::filesystem::path resources = Slic3r::resources_dir();
        switch (params.mode) {
        case Slic3r::CalibMode::Calib_Temp_Tower:
            asset = resources / "calib/temperature_tower/temperature_tower.drc";
            break;
        case Slic3r::CalibMode::Calib_Vol_speed_Tower:
            asset = resources / "calib/volumetric_speed/SpeedTestStructure.drc";
            break;
        case Slic3r::CalibMode::Calib_PA_Line:
            asset = resources / "calib/pressure_advance/pressure_advance_test.drc";
            break;
        case Slic3r::CalibMode::Calib_Retraction_tower:
            asset = resources / "calib/retraction/retraction_tower.drc";
            break;
        default: break;
        }
        std::error_code file_error;
        if (!std::filesystem::is_regular_file(asset, file_error) || file_error)
            return failure("The bundled calibration test model is missing.");

        if (progress)
            progress({8, "Loading the calibration test model"});
        Slic3r::Model model = read_model_file(asset.string());
        if (model.objects.empty())
            return failure("The bundled calibration model did not load.");
        for (Slic3r::ModelObject* object : model.objects)
            if (object != nullptr)
                object->ensure_on_bed();

        std::string setup_error;
        switch (params.mode) {
        case Slic3r::CalibMode::Calib_Temp_Tower:
            setup_temperature(model, config, params, setup_error);
            break;
        case Slic3r::CalibMode::Calib_Vol_speed_Tower:
            setup_max_volumetric_speed(model, config, params, setup_error);
            break;
        case Slic3r::CalibMode::Calib_PA_Line:
            setup_pressure_advance_line(config);
            break;
        case Slic3r::CalibMode::Calib_Retraction_tower:
            setup_retraction(model, config, params, setup_error);
            break;
        default: break;
        }
        if (!setup_error.empty())
            return failure(std::move(setup_error));

        assign_calibration_filament(model, params.filament_id);
        center_model_on_bed(model, config);
        config.set_key_value("gcode_comments", new Slic3r::ConfigOptionBool(true));

        if (canceled.load(std::memory_order_acquire)) {
            SliceResult result;
            result.calibration = true;
            result.canceled = true;
            return result;
        }
        if (progress)
            progress({15, "Preparing the calibration print"});

        Slic3r::Print print;
        for (Slic3r::ModelObject* object : model.objects) {
            if (object == nullptr)
                continue;
            object->ensure_on_bed();
            print.auto_assign_extruders(object);
        }
        print.apply(model, config);
        print.set_calib_params(params);
        PrintCancelMonitor cancel_monitor(print, canceled);
        int reported_percent = 15;
        print.set_status_callback([&](const Slic3r::PrintBase::SlicingStatus& status) {
            if (status.percent >= 0)
                reported_percent = std::max(reported_percent, std::clamp(status.percent, 15, 96));
            if (progress)
                progress({reported_percent, status.text.empty() ? "Slicing the calibration test" : status.text});
        });
        print.process();
        if (canceled.load(std::memory_order_acquire)) {
            SliceResult result;
            result.calibration = true;
            result.canceled = true;
            return result;
        }

        if (progress)
            progress({98, "Writing calibration G-code"});
        std::error_code remove_error;
        std::filesystem::create_directories(request.gcode_path.parent_path(), remove_error);
        remove_error.clear();
        std::filesystem::remove(request.gcode_path, remove_error);
        Slic3r::GCodeProcessorResult processed;
        const std::string exported = print.export_gcode(request.gcode_path.string(), &processed, nullptr);

        SliceResult result;
        result.calibration = true;
        result.success = true;
        result.gcode_path = exported.empty() ? request.gcode_path : std::filesystem::path(exported);
        result.display_name = request.display_name;
        result.statistics.estimated_print_time = print.print_statistics().estimated_normal_print_time;
        result.statistics.used_filament_mm = print.print_statistics().total_used_filament;
        result.statistics.filament_weight_g = print.print_statistics().total_weight;
        result.toolpaths = build_toolpath_preview(processed);
        result.used_filaments = build_used_filaments(processed);
        std::error_code size_error;
        const auto size = std::filesystem::file_size(result.gcode_path, size_error);
        if (!size_error)
            result.statistics.gcode_bytes = size;
        if (progress)
            progress({100, "Calibration test ready"});
        return result;
    } catch (const Slic3r::CanceledException&) {
        SliceResult result;
        result.calibration = true;
        result.canceled = true;
        return result;
    } catch (const std::exception& exception) {
        std::error_code remove_error;
        std::filesystem::remove(request.gcode_path, remove_error);
        return failure(exception.what());
    }
}

} // namespace detail

} // namespace orca::web
