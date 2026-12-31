#include "CalibrationEngineInternal.hpp"

#include "ModelTransformEngine.hpp"
#include "ProfileBundleInternal.hpp"
#include "ToolpathPreview.hpp"

#include <libslic3r/Arrange.hpp>
#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Config.hpp>
#include <libslic3r/CustomGCode.hpp>
#include <libslic3r/CutUtils.hpp>
#include <libslic3r/Flow.hpp>
#include <libslic3r/GCode/GCodeProcessor.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/Print.hpp>
#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <libslic3r/calib.hpp>

#include <Eigen/Geometry>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <filesystem>
#include <limits>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace Slic3r {
std::vector<std::string> get_shaper_type_values_for_flavor(GCodeFlavor flavor);
}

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
    case CalibrationKind::pressure_advance_tower: return Slic3r::CalibMode::Calib_PA_Tower;
    case CalibrationKind::pressure_advance_pattern: return Slic3r::CalibMode::Calib_PA_Pattern;
    case CalibrationKind::flow_rate: return Slic3r::CalibMode::Calib_Flow_Rate;
    case CalibrationKind::retraction_tower: return Slic3r::CalibMode::Calib_Retraction_tower;
    case CalibrationKind::vfa_tower: return Slic3r::CalibMode::Calib_VFA_Tower;
    case CalibrationKind::cornering: return Slic3r::CalibMode::Calib_Cornering;
    case CalibrationKind::input_shaping_frequency: return Slic3r::CalibMode::Calib_Input_shaping_freq;
    case CalibrationKind::input_shaping_damping: return Slic3r::CalibMode::Calib_Input_shaping_damp;
    }
    return Slic3r::CalibMode::Calib_None;
}

bool calibration_default_params(const ProfileSelection& profiles, CalibrationKind kind,
                                CalibrationParameters& params)
{
    std::string error;
    Slic3r::DynamicPrintConfig config = detail::profile_config(profiles, error);
    if (!error.empty() || config.empty())
        return false;
    const Slic3r::CalibMode mode = calibration_mode(kind);
    const Slic3r::Calib_Params defaults = Slic3r::calib_default_params(mode, config);
    params = {};
    params.kind = kind;
    params.start = defaults.start;
    params.end = defaults.end;
    params.step = kind == CalibrationKind::temperature_tower ? 5.0 : defaults.step;
    params.auxiliary_start = defaults.start;
    params.auxiliary_end = defaults.end;
    params.print_numbers = defaults.print_numbers;
    params.nozzle_based_resize = defaults.nozzle_based_resize;
    params.flow_linear = defaults.is_linear;
    params.flow_pass = defaults.pass;
    params.flow_monotonic = defaults.pattern == Slic3r::InfillPattern::ipMonotonic;
    params.cornering_junction_deviation = Slic3r::has_junction_deviation(config);
    if (mode == Slic3r::CalibMode::Calib_Input_shaping_freq) {
        params.start = defaults.freqStartX;
        params.end = defaults.freqEndX;
        params.auxiliary_start = defaults.freqStartY;
        params.auxiliary_end = defaults.freqEndY;
        params.input_shaping_damping = defaults.start;
    } else if (mode == Slic3r::CalibMode::Calib_Input_shaping_damp) {
        params.start = defaults.start;
        params.end = defaults.end;
        params.auxiliary_start = defaults.freqStartX;
        params.auxiliary_end = defaults.freqStartY;
    }
    const auto* flavor_option = config.option<Slic3r::ConfigOptionEnum<Slic3r::GCodeFlavor>>("gcode_flavor");
    const Slic3r::GCodeFlavor flavor = flavor_option == nullptr ? Slic3r::GCodeFlavor::gcfMarlinLegacy
                                                                 : flavor_option->value;
    if (mode == Slic3r::CalibMode::Calib_Input_shaping_freq ||
        mode == Slic3r::CalibMode::Calib_Input_shaping_damp) {
        params.shaper_types = Slic3r::get_shaper_type_values_for_flavor(flavor);
        params.shaper_type = params.shaper_types.empty() ? std::string{} : params.shaper_types.front();
        params.input_shaping_single_axis = flavor == Slic3r::GCodeFlavor::gcfRepRapFirmware;
    }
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
        return mode == Slic3r::CalibMode::Calib_PA_Line ||
                       mode == Slic3r::CalibMode::Calib_PA_Pattern
                   ? "PA line and PA pattern calibrations are not enabled for belt printers; use the PA tower instead."
                   : "This calibration method is not available on a belt printer.";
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
        case Slic3r::CalibMode::Calib_VFA_Tower:
            return "Use a VFA speed range above 10 mm/s with a positive step and an end above the start.";
        case Slic3r::CalibMode::Calib_Cornering:
            return "Use a cornering range within the printer's allowed junction-deviation or jerk limit.";
        case Slic3r::CalibMode::Calib_Input_shaping_freq:
            return "Use a frequency range from 0 to 500 Hz with the start below the end.";
        case Slic3r::CalibMode::Calib_Input_shaping_damp:
            return "Use a damping range from 0 to 1 with the start below the end.";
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

bool belt_calib_rotation_params(const Slic3r::DynamicPrintConfig& config,
                                double& angle_rad, Slic3r::Vec3d& axis)
{
    const auto* belt = config.option<Slic3r::ConfigOptionBool>("belt_printer");
    if (belt == nullptr || !belt->value)
        return false;
    const auto* axis_option =
        config.option<Slic3r::ConfigOptionEnum<Slic3r::BeltRotationAxis>>("belt_slice_rotation");
    const auto* angle_option = config.option<Slic3r::ConfigOptionFloat>("belt_slice_rotation_angle");
    if (axis_option == nullptr || angle_option == nullptr)
        return false;
    switch (axis_option->value) {
    case Slic3r::BeltRotationAxis::X: axis = Slic3r::Vec3d::UnitX(); break;
    case Slic3r::BeltRotationAxis::Y: axis = Slic3r::Vec3d::UnitY(); break;
    default: return false;
    }
    angle_rad = -Slic3r::Geometry::deg2rad(angle_option->value);
    return std::abs(angle_rad) > epsilon;
}

void belt_calib_flip_ringing_tower(Slic3r::Model& model,
                                   const Slic3r::DynamicPrintConfig& config)
{
    double angle_rad = 0.0;
    Slic3r::Vec3d axis = Slic3r::Vec3d::UnitX();
    if (belt_calib_rotation_params(config, angle_rad, axis) && !model.objects.empty())
        model.objects.front()->rotate(M_PI, Slic3r::Vec3d::UnitZ());
}

bool build_belt_temperature_sectioned(Slic3r::DynamicPrintConfig& config,
                                      const Slic3r::Calib_Params& params,
                                      Slic3r::Model& model, double belt_angle_rad,
                                      std::string& error)
{
    constexpr double base_nozzle = 0.4;
    constexpr double block_height = 10.0;
    constexpr int temperature_step = 5;
    const long start_temperature = std::lround(params.start);
    const long end_temperature = std::lround(params.end);
    const int block_count =
        std::max(1, static_cast<int>((start_temperature - end_temperature) / temperature_step) + 1);
    const double nozzle = nozzle_diameter(config, params.extruder_id);
    const double nozzle_scale = nozzle / base_nozzle;
    const std::filesystem::path asset =
        std::filesystem::path(Slic3r::resources_dir()) / "calib/temperature_tower/temperature_tower.drc";

    model.objects.clear();
    for (int index = 0; index < block_count; ++index) {
        Slic3r::Model source = read_model_file(asset.string());
        if (source.objects.empty() || source.objects.front() == nullptr) {
            error = "The bundled temperature tower could not be loaded for the belt test.";
            return false;
        }
        const long temperature = start_temperature - static_cast<long>(index) * temperature_step;
        const double block_bottom =
            static_cast<double>(std::lround(static_cast<double>(500 - temperature) / temperature_step)) *
            block_height;
        const double object_height = source.objects.front()->bounding_box_exact().size().z();
        if (block_bottom + block_height < object_height &&
            !cut_horizontal(source, 0, block_bottom + block_height - epsilon,
                            Slic3r::ModelObjectCutAttribute::KeepLower, error))
            return false;
        if (block_bottom > 0.0 &&
            !cut_horizontal(source, 0, block_bottom + epsilon,
                            Slic3r::ModelObjectCutAttribute::KeepUpper, error))
            return false;
        if (source.objects.empty() || source.objects.front() == nullptr) {
            error = "A belt temperature block could not be extracted.";
            return false;
        }

        Slic3r::ModelObject* object = source.objects.front();
        if (std::abs(nozzle_scale - 1.0) > epsilon)
            object->scale(nozzle_scale, nozzle_scale, nozzle_scale);
        object->name = "temp_" + std::to_string(temperature);
        object->config.set_key_value("layer_height", new Slic3r::ConfigOptionFloat(nozzle / 2.0));
        object->config.set_key_value("alternate_extra_wall", new Slic3r::ConfigOptionBool(false));
        object->config.set_key_value(
            "seam_slope_type",
            new Slic3r::ConfigOptionEnum<Slic3r::SeamScarfType>(Slic3r::SeamScarfType::None));
        object->config.set_key_value("overhang_reverse", new Slic3r::ConfigOptionBool(false));
        object->config.set_key_value("precise_z_height", new Slic3r::ConfigOptionBool(false));
        object->ensure_on_bed();
        if (model.add_object(*object) == nullptr) {
            error = "The belt temperature block could not be assembled.";
            return false;
        }
    }

    const double cotangent = 1.0 / std::max(0.1, std::tan(std::abs(belt_angle_rad)));
    double cursor = 20.0;
    for (Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr || object->instances.empty())
            continue;
        Slic3r::ModelInstance* instance = object->instances.front();
        const Slic3r::BoundingBoxf3 bounds = object->instance_bounding_box(0);
        instance->set_offset(Slic3r::Y,
                             instance->get_offset(Slic3r::Y) + (cursor - bounds.min.y()));
        object->invalidate_bounding_box();
        cursor += bounds.size().y() + bounds.size().z() * cotangent + 5.0;
    }

    set_config_values<int, Slic3r::ConfigOptionInts>(
        config, "nozzle_temperature_initial_layer", static_cast<int>(start_temperature));
    set_config_values<int, Slic3r::ConfigOptionInts>(
        config, "nozzle_temperature", static_cast<int>(start_temperature));
    config.set_key_value("resonance_avoidance", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("enable_wrapping_detection", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("initial_layer_print_height", new Slic3r::ConfigOptionFloat(nozzle / 2.0));
    config.set_key_value("skirt_loops", new Slic3r::ConfigOptionInt(0));
    return true;
}

void apply_belt_calibration_mode(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config)
{
    double angle_rad = 0.0;
    Slic3r::Vec3d axis = Slic3r::Vec3d::UnitX();
    if (!belt_calib_rotation_params(config, angle_rad, axis))
        return;
    config.set_key_value("skirt_loops", new Slic3r::ConfigOptionInt(0));
    const Eigen::Matrix3d cancel_rotation = Eigen::AngleAxisd(angle_rad, axis).toRotationMatrix();
    std::vector<Slic3r::ModelObject*> rotated;
    for (Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr || object->instances.size() != 1)
            continue;
        rotated.push_back(object);
        object->config.set_key_value("enable_support", new Slic3r::ConfigOptionBool(true));
        object->config.set_key_value(
            "support_type",
            new Slic3r::ConfigOptionEnum<Slic3r::SupportType>(Slic3r::SupportType::stTree));
        object->config.set_key_value(
            "support_style",
            new Slic3r::ConfigOptionEnum<Slic3r::SupportMaterialStyle>(
                Slic3r::SupportMaterialStyle::smsTreeHybrid));
        object->config.set_key_value("support_on_build_plate_only", new Slic3r::ConfigOptionBool(false));
        object->config.set_key_value(
            "support_base_pattern",
            new Slic3r::ConfigOptionEnum<Slic3r::SupportMaterialPattern>(
                Slic3r::SupportMaterialPattern::smpRectilinear));
        object->instances.front()->rotate(cancel_rotation);
        object->invalidate_bounding_box();
        object->ensure_on_bed();
    }
    if (rotated.size() <= 1)
        return;

    std::sort(rotated.begin(), rotated.end(), [](const Slic3r::ModelObject* left,
                                                 const Slic3r::ModelObject* right) {
        return left->instances.front()->get_offset(Slic3r::Y) <
               right->instances.front()->get_offset(Slic3r::Y);
    });
    std::vector<std::vector<Slic3r::ModelObject*>> rows;
    double row_y = std::numeric_limits<double>::quiet_NaN();
    for (Slic3r::ModelObject* object : rotated) {
        const double y = object->instances.front()->get_offset(Slic3r::Y);
        if (rows.empty() || y - row_y > 1.0)
            rows.emplace_back();
        rows.back().push_back(object);
        row_y = y;
    }
    const double wedge_factor = std::abs(std::tan(angle_rad));
    double cursor = std::numeric_limits<double>::quiet_NaN();
    for (std::vector<Slic3r::ModelObject*>& row : rows) {
        double minimum_y = std::numeric_limits<double>::max();
        double maximum_y = std::numeric_limits<double>::lowest();
        for (Slic3r::ModelObject* object : row) {
            const Slic3r::BoundingBoxf3 bounds = object->instance_bounding_box(0);
            minimum_y = std::min(minimum_y, bounds.min.y());
            maximum_y = std::max(maximum_y, bounds.max.y());
        }
        if (std::isnan(cursor))
            cursor = minimum_y;
        const double shift = cursor - minimum_y;
        for (Slic3r::ModelObject* object : row) {
            Slic3r::ModelInstance* instance = object->instances.front();
            instance->set_offset(Slic3r::Y, instance->get_offset(Slic3r::Y) + shift);
            object->invalidate_bounding_box();
        }
        cursor += (maximum_y - minimum_y) * (1.0 + wedge_factor) + 5.0;
    }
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

void zero_pressure_advance_where_disabled(Slic3r::DynamicPrintConfig& config)
{
    auto* enabled = config.option<Slic3r::ConfigOptionBools>("enable_pressure_advance");
    auto* pa = config.option<Slic3r::ConfigOptionFloats>("pressure_advance");
    auto* adaptive = config.option<Slic3r::ConfigOptionBools>("adaptive_pressure_advance");
    if (enabled == nullptr || pa == nullptr || adaptive == nullptr || pa->empty() || adaptive->empty())
        return;
    if (pa->size() < enabled->size())
        pa->resize(enabled->size());
    if (adaptive->size() < enabled->size())
        adaptive->resize(enabled->size());
    for (std::size_t index = 0; index < enabled->size(); ++index) {
        if (enabled->get_at(index))
            continue;
        enabled->values[index] = true;
        pa->values[index] = 0.0;
        adaptive->values[index] = false;
    }
}

double first_config_float(const Slic3r::DynamicPrintConfig& config, const char* key, double fallback = 0.0)
{
    const auto* option = config.option<Slic3r::ConfigOptionFloats>(key);
    return option == nullptr || option->values.empty() ? fallback : option->values.front();
}

double config_float_at(const Slic3r::DynamicPrintConfig& config, const char* key, int index,
                       double fallback = 0.0)
{
    const auto* option = config.option<Slic3r::ConfigOptionFloats>(key);
    return option == nullptr || option->values.empty()
               ? fallback
               : option->get_at(static_cast<std::size_t>(std::max(index, 0)));
}

double nullable_config_float_at(const Slic3r::DynamicPrintConfig& config, const char* key, int index,
                                double fallback = 0.0)
{
    const auto* option = config.option<Slic3r::ConfigOptionFloatsNullable>(key);
    return option == nullptr || option->values.empty()
               ? fallback
               : option->get_at(static_cast<std::size_t>(std::max(index, 0)));
}

void limit_speed_to_filament_limit(Slic3r::DynamicPrintConfig& config, const std::string& key,
                                   const Slic3r::Calib_Params& params)
{
    const double nozzle = nozzle_diameter(config, params.extruder_id);
    double line_width = config.get_abs_value("line_width", nozzle);
    if (!std::isfinite(line_width) || line_width <= 0.0)
        line_width = nozzle * 1.05;
    const double layer_height = config.opt_float("layer_height");
    if (!std::isfinite(layer_height) || layer_height <= 0.0)
        return;
    const double maximum_volumetric_speed =
        config_float_at(config, "filament_max_volumetric_speed", params.filament_id);
    const Slic3r::Flow flow(line_width, layer_height, nozzle);
    if (!std::isfinite(maximum_volumetric_speed) || maximum_volumetric_speed <= 0.0 ||
        !std::isfinite(flow.mm3_per_mm()) || flow.mm3_per_mm() <= 0.0)
        return;
    set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(
        config, key, maximum_volumetric_speed / flow.mm3_per_mm());
}

void setup_pressure_advance_tower(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
                                  const Slic3r::Calib_Params& params, std::string& error)
{
    Slic3r::ModelObject* object = model.objects.front();
    if (object == nullptr || object->instances.empty()) {
        error = "The pressure-advance tower model has no printable object.";
        return;
    }

    config.set_key_value("enable_wrapping_detection", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("max_volumetric_extrusion_rate_slope", new Slic3r::ConfigOptionFloat(0.0));
    set_config_values<double, Slic3r::ConfigOptionFloats>(config, "slow_down_layer_time", 1.0);
    limit_speed_to_filament_limit(config, "outer_wall_speed", params);
    limit_speed_to_filament_limit(config, "inner_wall_speed", params);

    Slic3r::ModelConfig& object_config = object->config;
    object_config.set_key_value("alternate_extra_wall", new Slic3r::ConfigOptionBool(false));
    object_config.set_key_value("seam_position",
                                new Slic3r::ConfigOptionEnum<Slic3r::SeamPosition>(Slic3r::SeamPosition::spRear));
    object_config.set_key_value("wall_loops", new Slic3r::ConfigOptionInt(2));
    object_config.set_key_value("top_shell_layers", new Slic3r::ConfigOptionInt(0));
    object_config.set_key_value("bottom_shell_layers", new Slic3r::ConfigOptionInt(0));
    object_config.set_key_value("sparse_infill_density", new Slic3r::ConfigOptionPercent(0));
    object_config.set_key_value("brim_type",
                                new Slic3r::ConfigOptionEnum<Slic3r::BrimType>(Slic3r::BrimType::btEar));
    object_config.set_key_value("brim_object_gap", new Slic3r::ConfigOptionFloat(0.0));
    object_config.set_key_value("brim_ears_max_angle", new Slic3r::ConfigOptionFloat(135.0));
    object_config.set_key_value("brim_width", new Slic3r::ConfigOptionFloat(6.0));
    object_config.set_key_value("seam_slope_type",
                                new Slic3r::ConfigOptionEnum<Slic3r::SeamScarfType>(Slic3r::SeamScarfType::None));

    const double height = std::ceil((params.end - params.start) / params.step) + 1.0;
    if (height < object->bounding_box_exact().size().z() &&
        !cut_horizontal(model, 0, height, Slic3r::ModelObjectCutAttribute::KeepLower, error))
        return;
}

void setup_pressure_advance_pattern(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
                                    const Slic3r::Calib_Params& params, bool is_bbl_machine,
                                    std::string& error)
{
    std::vector<double> speeds = params.speeds;
    std::vector<double> accelerations = params.accelerations;
    const double nozzle = nozzle_diameter(config, params.extruder_id);

    set_config_values<bool, Slic3r::ConfigOptionBoolsNullable>(
        config, "filament_retract_when_changing_layer", false);
    set_config_values<bool, Slic3r::ConfigOptionBoolsNullable>(config, "filament_wipe", false);
    set_config_values<bool, Slic3r::ConfigOptionBools>(config, "wipe", false);
    set_config_values<bool, Slic3r::ConfigOptionBools>(config, "retract_when_changing_layer", false);
    config.set_key_value("resonance_avoidance", new Slic3r::ConfigOptionBool(false));

    double acceleration = config.get_abs_value_at("outer_wall_acceleration", params.extruder_id);
    if (acceleration == 0.0)
        acceleration = config.get_abs_value_at("inner_wall_acceleration", params.extruder_id);
    if (acceleration == 0.0)
        acceleration = config.get_abs_value_at("default_acceleration", params.extruder_id);
    if (accelerations.empty()) {
        accelerations.assign({acceleration});
    } else {
        acceleration = *std::max_element(accelerations.begin(), accelerations.end());
    }
    set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(
        config, "outer_wall_acceleration", acceleration);
    config.set_key_value("print_sequence",
                         new Slic3r::ConfigOptionEnum<Slic3r::PrintSequence>(Slic3r::PrintSequence::ByLayer));

    if (!Slic3r::has_junction_deviation(config) &&
        config.get_abs_value_at("default_jerk", params.extruder_id) > 0.0) {
        double jerk = config.get_abs_value_at("outer_wall_jerk", params.extruder_id);
        if (jerk == 0.0)
            jerk = config.get_abs_value_at("inner_wall_jerk", params.extruder_id);
        if (jerk == 0.0)
            jerk = config.get_abs_value_at("default_jerk", params.extruder_id);
        for (const char* key : {"default_jerk", "outer_wall_jerk", "inner_wall_jerk", "top_surface_jerk",
                               "infill_jerk", "travel_jerk"})
            set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, key, jerk);
    }
    if (Slic3r::has_junction_deviation(config))
        set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(
            config, "default_junction_deviation", 0.0);

    const Slic3r::SuggestedConfigCalibPAPattern suggested;
    for (const auto& option : suggested.floats_pairs)
        set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(
            config, option.first, option.second.front());
    for (const auto& option : suggested.nozzle_ratio_pairs)
        config.set_key_value(
            option.first,
            new Slic3r::ConfigOptionFloatOrPercent(nozzle * option.second / 100.0, false));
    for (const auto& option : suggested.int_pairs)
        config.set_key_value(option.first, new Slic3r::ConfigOptionInt(option.second));
    config.set_key_value(suggested.brim_pair.first,
                         new Slic3r::ConfigOptionEnum<Slic3r::BrimType>(suggested.brim_pair.second));
    config.set_key_value("enable_wrapping_detection", new Slic3r::ConfigOptionBool(false));

    if (speeds.empty()) {
        const double line_width = config.get_abs_value("line_width", nozzle);
        const double layer_height = config.get_abs_value("layer_height");
        const double speed = Slic3r::CalibPressureAdvance::find_optimal_PA_speed(
            config, line_width, layer_height, params.extruder_id, params.filament_id);
        speeds.assign({speed});
        set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(
            config, "outer_wall_speed", speed);
    } else if (speeds.size() == 1) {
        set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(
            config, "outer_wall_speed", speeds.front());
    }

    Slic3r::ModelObject* cube = model.add_object("Cube", "", Slic3r::make_cube(1.0, 1.0, 1.0));
    if (cube == nullptr) {
        error = "The pressure-advance pattern handle could not be created.";
        return;
    }
    cube->add_instance();
    cube->translate(-cube->raw_bounding_box().center());
    cube->config.set_key_value("extruder", new Slic3r::ConfigOptionInt(1));

    Slic3r::CalibPressureAdvancePattern pattern(
        params, config, is_bbl_machine, *cube, Slic3r::Vec3d::Zero());
    const Slic3r::BoundingBoxf3 cube_bounds = cube->raw_bounding_box();
    cube->scale((pattern.print_size_x() + 4.0) / cube_bounds.size().x(),
                (pattern.print_size_y() + 4.0) / cube_bounds.size().y(),
                pattern.max_layer_z() / cube_bounds.size().z());

    Slic3r::arrangement::ArrangePolygons arranged;
    const std::size_t test_count = speeds.size() * accelerations.size();
    arranged.reserve(test_count);
    Slic3r::arrangement::ArrangeParams arrange_params;
    arrange_params.progressind = [](unsigned, const std::string&) {};
    const Slic3r::Points bed_points = Slic3r::arrangement::get_shrink_bedpts(&config, arrange_params);
    for (std::size_t index = 0; index < test_count; ++index) {
        Slic3r::arrangement::ArrangePolygon polygon;
        cube->instances.front()->get_arrange_polygon(&polygon);
        polygon.bed_idx = 0;
        arranged.emplace_back(std::move(polygon));
    }
    Slic3r::arrangement::arrange(arranged, bed_points, arrange_params);
    for (const Slic3r::arrangement::ArrangePolygon& item : arranged) {
        if (item.bed_idx != 0) {
            error = "The pressure-advance pattern batch does not fit on one build plate.";
            return;
        }
    }

    const Slic3r::BoundingBoxf3 arranged_bounds = cube->raw_bounding_box();
    cube->scale(pattern.handle_xy_size() / arranged_bounds.size().x(),
                pattern.handle_xy_size() / arranged_bounds.size().y(),
                pattern.max_layer_z() / arranged_bounds.size().z());

    for (std::size_t index = 0; index < arranged.size(); ++index) {
        Slic3r::ModelObject* object = index == 0 ? cube : model.add_object(*cube);
        if (object == nullptr || object->instances.empty()) {
            error = "A pressure-advance pattern handle could not be created.";
            return;
        }
        const double speed = speeds[index % speeds.size()];
        const double accel = accelerations[index / speeds.size()];
        object->name = "pa_pattern_" + std::to_string(static_cast<int>(speed)) + "_" +
                       std::to_string(static_cast<int>(accel));
        if (speeds.size() > 1)
            object->config.set_key_value("outer_wall_speed",
                                         new Slic3r::ConfigOptionFloatsNullable(1, speed));
        if (accelerations.size() > 1)
            object->config.set_key_value("outer_wall_acceleration",
                                         new Slic3r::ConfigOptionFloatsNullable(1, accel));

        const Slic3r::Vec3d offset(Slic3r::unscale<double>(arranged[index].translation.x()),
                                   Slic3r::unscale<double>(arranged[index].translation.y()), 0.0);
        object->instances.front()->set_offset(offset + pattern.handle_pos_offset());
        object->ensure_on_bed();
    }

    model.plates_custom_gcodes.clear();
    model.calib_pa_pattern = std::make_unique<Slic3r::CalibPressureAdvancePattern>(pattern);
}

bool generate_pressure_advance_pattern_gcodes(Slic3r::Model& model,
                                              const Slic3r::DynamicPrintConfig& config,
                                              bool is_bbl_machine,
                                              std::string& error)
{
    if (!model.calib_pa_pattern) {
        error = "The native pressure-advance pattern generator is unavailable.";
        return false;
    }
    std::vector<Slic3r::CustomGCode::Info> generated;
    generated.reserve(model.objects.size());
    for (Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr)
            continue;
        generated.emplace_back(model.calib_pa_pattern->generate_custom_gcodes(
            config, is_bbl_machine, *object, Slic3r::Vec3d::Zero()));
    }
    if (generated.empty()) {
        error = "No pressure-advance pattern handles were available for G-code generation.";
        return false;
    }
    Slic3r::CustomGCode::Info combined = std::move(generated.front());
    for (std::size_t object_index = 1; object_index < generated.size(); ++object_index) {
        if (generated[object_index].gcodes.size() != combined.gcodes.size()) {
            error = "The pressure-advance pattern G-code layers did not align across handles.";
            return false;
        }
        for (std::size_t layer = 0; layer < combined.gcodes.size(); ++layer)
            combined.gcodes[layer].extra += generated[object_index].gcodes[layer].extra;
    }
    model.plates_custom_gcodes[0] = std::move(combined);
    return true;
}

std::vector<double> flow_rate_speeds(const Slic3r::DynamicPrintConfig& config, const char* key,
                                     double line_width, double layer_height,
                                     const Slic3r::Calib_Params& params)
{
    const auto* configured = config.option<Slic3r::ConfigOptionFloatsNullable>(key);
    const std::size_t count = configured == nullptr || configured->values.empty()
                                  ? 1
                                  : configured->values.size();
    const double nozzle = nozzle_diameter(config, params.extruder_id);
    const double maximum_volumetric_speed =
        config_float_at(config, "filament_max_volumetric_speed", params.filament_id);
    const double current_flow =
        nullable_config_float_at(config, "filament_flow_ratio", params.filament_id, 1.0);
    const Slic3r::Flow flow(line_width, layer_height, nozzle);
    if (!std::isfinite(maximum_volumetric_speed) || maximum_volumetric_speed <= 0.0 ||
        !std::isfinite(current_flow) || current_flow <= 0.0 ||
        !std::isfinite(flow.mm3_per_mm()) || flow.mm3_per_mm() <= 0.0)
        return std::vector<double>(count, 0.0);

    const double flow_multiplier = params.is_linear
                                       ? (current_flow + (params.pass == 2 ? 0.035 : 0.05)) / current_flow
                                       : (params.pass == 1 ? 1.2 : 1.0);
    const double speed_limit = maximum_volumetric_speed / (flow.mm3_per_mm() * flow_multiplier);
    std::vector<double> speeds(count, std::floor(speed_limit));
    for (std::size_t index = 0; index < count; ++index) {
        const double profile_speed = configured == nullptr ? speed_limit : configured->get_at(index);
        if (profile_speed > 0.0)
            speeds[index] = std::floor(std::min(profile_speed, speed_limit));
    }
    return speeds;
}

void setup_flow_rate(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
                     const Slic3r::Calib_Params& params, std::string& error)
{
    if (params.pass != 1 && params.pass != 2) {
        error = "The flow calibration pass must be 1 or 2.";
        return;
    }
    if (model.objects.empty()) {
        error = "The flow-rate calibration model has no printable objects.";
        return;
    }

    const double nozzle = nozzle_diameter(config, params.extruder_id);
    const double layer_height = nozzle / 2.0;
    const double configured_first_layer = config.opt_float("initial_layer_print_height");
    const double first_layer_height =
        std::max(std::isfinite(configured_first_layer) ? configured_first_layer : 0.0, layer_height);
    const double xy_scale = nozzle / 0.6;
    const double z_scale = (first_layer_height + 9.0 * layer_height) / 2.0;
    const double current_flow =
        nullable_config_float_at(config, "filament_flow_ratio", params.filament_id, 1.0);
    if (!std::isfinite(current_flow) || current_flow <= 0.0) {
        error = "The selected filament flow ratio cannot be used for flow calibration.";
        return;
    }

    const double infill_line_width = nozzle * 1.2;
    const std::vector<double> internal_solid_speeds =
        flow_rate_speeds(config, "internal_solid_infill_speed", infill_line_width,
                         layer_height, params);
    const std::vector<double> top_surface_speeds =
        flow_rate_speeds(config, "top_surface_speed", infill_line_width,
                         layer_height, params);
    const Slic3r::InfillPattern pattern = params.pattern == Slic3r::InfillPattern::ipMonotonic
                                              ? Slic3r::InfillPattern::ipMonotonic
                                              : Slic3r::InfillPattern::ipArchimedeanChords;

    for (Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr || object->volumes.empty())
            continue;
        object->ensure_on_bed();
        if (xy_scale > 1.2)
            object->scale(xy_scale, xy_scale, z_scale);
        else
            object->scale(1.0, 1.0, z_scale);
        object->ensure_on_bed();

        Slic3r::ModelConfig& object_config = object->config;
        object_config.set_key_value("wall_loops", new Slic3r::ConfigOptionInt(1));
        object_config.set_key_value("only_one_wall_top", new Slic3r::ConfigOptionBool(true));
        object_config.set_key_value("thick_internal_bridges", new Slic3r::ConfigOptionBool(false));
        object_config.set_key_value(
            "enable_extra_bridge_layer",
            new Slic3r::ConfigOptionEnum<Slic3r::EnableExtraBridgeLayer>(Slic3r::eblDisabled));
        object_config.set_key_value("internal_bridge_density", new Slic3r::ConfigOptionPercent(100));
        object_config.set_key_value("sparse_infill_density", new Slic3r::ConfigOptionPercent(35));
        object_config.set_key_value("min_width_top_surface",
                                    new Slic3r::ConfigOptionFloatOrPercent(100.0, true));
        object_config.set_key_value("bottom_shell_layers", new Slic3r::ConfigOptionInt(2));
        object_config.set_key_value("top_shell_layers", new Slic3r::ConfigOptionInt(5));
        object_config.set_key_value("top_shell_thickness", new Slic3r::ConfigOptionFloat(0.0));
        object_config.set_key_value("bottom_shell_thickness", new Slic3r::ConfigOptionFloat(0.0));
        object_config.set_key_value("detect_thin_wall", new Slic3r::ConfigOptionBool(true));
        object_config.set_key_value("filter_out_gap_fill", new Slic3r::ConfigOptionFloat(0.0));
        object_config.set_key_value("sparse_infill_pattern",
                                    new Slic3r::ConfigOptionEnum<Slic3r::InfillPattern>(
                                        Slic3r::InfillPattern::ipRectilinear));
        object_config.set_key_value("fill_multiline", new Slic3r::ConfigOptionInt(1));
        object_config.set_key_value("top_surface_line_width",
                                    new Slic3r::ConfigOptionFloatOrPercent(infill_line_width, false));
        object_config.set_key_value("internal_solid_infill_line_width",
                                    new Slic3r::ConfigOptionFloatOrPercent(infill_line_width, false));
        object_config.set_key_value("top_surface_pattern",
                                    new Slic3r::ConfigOptionEnum<Slic3r::InfillPattern>(pattern));
        const auto* top_solid_flow = dynamic_cast<const Slic3r::ConfigOptionFloatsNullable*>(
            object_config.option("top_solid_infill_flow_ratio"));
        object_config.set_key_value(
            "top_solid_infill_flow_ratio",
            new Slic3r::ConfigOptionFloatsNullable(
                top_solid_flow == nullptr || top_solid_flow->values.empty() ? 1 : top_solid_flow->values.size(),
                1.0));
        object_config.set_key_value("infill_direction", new Slic3r::ConfigOptionFloat(45.0));
        object_config.set_key_value("solid_infill_direction", new Slic3r::ConfigOptionFloat(135.0));
        object_config.set_key_value(
            "center_of_surface_pattern",
            new Slic3r::ConfigOptionEnum<Slic3r::CenterOfSurfacePattern>(
                Slic3r::CenterOfSurfacePattern::Each_Surface));
        object_config.set_key_value("separated_infills", new Slic3r::ConfigOptionBool(false));
        object_config.set_key_value("align_infill_direction_to_model", new Slic3r::ConfigOptionBool(true));
        object_config.set_key_value("ironing_type",
                                    new Slic3r::ConfigOptionEnum<Slic3r::IroningType>(Slic3r::IroningType::NoIroning));
        object_config.set_key_value(
            "internal_solid_infill_speed",
            new Slic3r::ConfigOptionFloatsNullable(internal_solid_speeds));
        object_config.set_key_value("top_surface_speed",
                                    new Slic3r::ConfigOptionFloatsNullable(top_surface_speeds));
        object_config.set_key_value("seam_slope_type",
                                    new Slic3r::ConfigOptionEnum<Slic3r::SeamScarfType>(
                                        Slic3r::SeamScarfType::None));
        object_config.set_key_value("gap_fill_target",
                                    new Slic3r::ConfigOptionEnum<Slic3r::GapFillTarget>(
                                        Slic3r::gftNowhere));
        object_config.set_key_value("calib_flowrate_topinfill_special_order",
                                    new Slic3r::ConfigOptionBool(true));
        object_config.set_key_value("top_surface_fill_order",
                                    new Slic3r::ConfigOptionEnum<Slic3r::SurfaceFillOrder>(
                                        Slic3r::SurfaceFillOrder::Default));
        object_config.set_key_value("top_surface_global_fill", new Slic3r::ConfigOptionBool(false));

        static const std::string prefix = "flowrate_";
        if (object->name.size() <= prefix.size() || object->name.compare(0, prefix.size(), prefix) != 0) {
            error = "A flow-rate calibration object has an unrecognized name.";
            return;
        }
        std::string modifier_text = object->name.substr(prefix.size());
        if (!modifier_text.empty() && modifier_text.front() == 'm')
            modifier_text.front() = '-';
        double modifier = 0.0;
        try {
            std::size_t consumed = 0;
            modifier = std::stod(modifier_text, &consumed);
            if (consumed != modifier_text.size())
                throw std::invalid_argument("trailing characters");
        } catch (...) {
            error = "A flow-rate calibration object has an invalid flow modifier.";
            return;
        }
        const double print_flow_ratio = params.is_linear
                                            ? (current_flow + modifier) / current_flow
                                            : 1.0 + modifier / 100.0;
        object_config.set_key_value("print_flow_ratio",
                                    new Slic3r::ConfigOptionFloat(print_flow_ratio));
    }

    config.set_key_value("layer_height", new Slic3r::ConfigOptionFloat(layer_height));
    config.set_key_value("initial_layer_print_height", new Slic3r::ConfigOptionFloat(first_layer_height));
    config.set_key_value("alternate_extra_wall", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("reduce_crossing_wall", new Slic3r::ConfigOptionBool(true));
    config.set_key_value("enable_wrapping_detection", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("max_volumetric_extrusion_rate_slope", new Slic3r::ConfigOptionFloat(0.0));
    config.set_key_value("enable_volumetric_speeds", new Slic3r::ConfigOptionBool(false));
}

void configure_machine_limits_for_ringing(Slic3r::DynamicPrintConfig& config)
{
    const auto* flavor_option = config.option<Slic3r::ConfigOptionEnum<Slic3r::GCodeFlavor>>("gcode_flavor");
    const Slic3r::GCodeFlavor flavor = flavor_option == nullptr ? Slic3r::GCodeFlavor::gcfMarlinLegacy
                                                                 : flavor_option->value;
    if (Slic3r::has_junction_deviation(config)) {
        const double maximum = std::max(first_config_float(config, "machine_max_junction_deviation"), 0.25);
        config.set_key_value("machine_max_junction_deviation",
                             new Slic3r::ConfigOptionFloats{maximum});
        set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(
            config, "default_junction_deviation", 0.0);
    } else {
        const double jerk = flavor == Slic3r::GCodeFlavor::gcfKlipper ? 5.0 : 10.0;
        config.set_key_value("machine_max_jerk_x",
                             new Slic3r::ConfigOptionFloats{std::max(first_config_float(config, "machine_max_jerk_x"), jerk)});
        config.set_key_value("machine_max_jerk_y",
                             new Slic3r::ConfigOptionFloats{std::max(first_config_float(config, "machine_max_jerk_y"), jerk)});
        set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, "default_jerk", 0.0);
    }
}

void configure_ringing_common(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config)
{
    configure_machine_limits_for_ringing(config);
    zero_pressure_advance_where_disabled(config);
    config.set_key_value("resonance_avoidance", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("input_shaping_emit", new Slic3r::ConfigOptionBool(false));
    set_config_values<double, Slic3r::ConfigOptionFloats>(config, "slow_down_layer_time", 0.0);
    set_config_values<double, Slic3r::ConfigOptionFloats>(config, "slow_down_min_speed", 0.0);
    set_config_values<bool, Slic3r::ConfigOptionBools>(config, "slow_down_for_layer_cooling", false);
    set_config_values<bool, Slic3r::ConfigOptionBools>(config, "enable_overhang_speed", false);
    config.set_key_value("accel_to_decel_enable", new Slic3r::ConfigOptionBool(true));
    config.set_key_value("accel_to_decel_factor", new Slic3r::ConfigOptionPercent(100));
    config.set_key_value("timelapse_type",
                         new Slic3r::ConfigOptionEnum<Slic3r::TimelapseType>(Slic3r::TimelapseType::tlTraditional));
    config.set_key_value("wall_loops", new Slic3r::ConfigOptionInt(1));
    config.set_key_value("top_shell_layers", new Slic3r::ConfigOptionInt(0));
    config.set_key_value("bottom_shell_layers", new Slic3r::ConfigOptionInt(1));
    config.set_key_value("sparse_infill_density", new Slic3r::ConfigOptionPercent(0));
    config.set_key_value("detect_thin_wall", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("spiral_mode", new Slic3r::ConfigOptionBool(true));
    config.set_key_value("spiral_mode_smooth", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("bottom_surface_pattern",
                         new Slic3r::ConfigOptionEnum<Slic3r::InfillPattern>(Slic3r::InfillPattern::ipRectilinear));
    const double maximum_speed = std::min(first_config_float(config, "machine_max_speed_x"),
                                          first_config_float(config, "machine_max_speed_y"));
    const double maximum_acceleration =
        first_config_float(config, "machine_max_acceleration_extruding");
    set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, "outer_wall_speed", maximum_speed);
    set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, "default_acceleration",
                                                                 maximum_acceleration);
    set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, "outer_wall_acceleration",
                                                                 maximum_acceleration);
    config.set_key_value("precise_z_height", new Slic3r::ConfigOptionBool(false));
    for (Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr)
            continue;
        object->config.set_key_value("brim_type",
                                     new Slic3r::ConfigOptionEnum<Slic3r::BrimType>(Slic3r::BrimType::btOuterOnly));
        object->config.set_key_value("brim_width", new Slic3r::ConfigOptionFloat(3.0));
        object->config.set_key_value("brim_object_gap", new Slic3r::ConfigOptionFloat(0.0));
    }
}

void setup_vfa(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
               Slic3r::Calib_Params& params, std::string& error)
{
    Slic3r::ModelObject* object = model.objects.front();
    if (object == nullptr || object->instances.empty()) {
        error = "The VFA test model has no printable object.";
        return;
    }
    const double nozzle = nozzle_diameter(config, params.extruder_id);
    const double layer_height = params.vfa_layer_height > 0.0 ? params.vfa_layer_height : nozzle / 2.0;
    const double height = Slic3r::vfa_base_block_height * ((params.end - params.start) / params.step + 1.0) - epsilon;
    if (height < object->bounding_box_exact().size().z() &&
        !cut_horizontal(model, 0, height, Slic3r::ModelObjectCutAttribute::KeepLower, error))
        return;
    object = model.objects.front();
    if (object == nullptr) {
        error = "The VFA tower range did not leave a printable model.";
        return;
    }
    if (params.nozzle_based_resize) {
        const double xy_scale = nozzle / Slic3r::vfa_base_nozzle_diameter;
        const double z_scale = (Slic3r::vfa_layers_per_block * layer_height) / Slic3r::vfa_base_block_height;
        if (std::abs(xy_scale - 1.0) > epsilon || std::abs(z_scale - 1.0) > epsilon)
            object->scale(xy_scale, xy_scale, z_scale);
    }
    config.set_key_value("resonance_avoidance", new Slic3r::ConfigOptionBool(false));
    set_config_values<double, Slic3r::ConfigOptionFloats>(config, "slow_down_layer_time", 0.0);
    set_config_values<bool, Slic3r::ConfigOptionBoolsNullable>(config, "enable_overhang_speed", false);
    config.set_key_value("timelapse_type",
                         new Slic3r::ConfigOptionEnum<Slic3r::TimelapseType>(Slic3r::TimelapseType::tlTraditional));
    config.set_key_value("wall_loops", new Slic3r::ConfigOptionInt(1));
    config.set_key_value("alternate_extra_wall", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("top_shell_layers", new Slic3r::ConfigOptionInt(0));
    config.set_key_value("bottom_shell_layers", new Slic3r::ConfigOptionInt(1));
    config.set_key_value("sparse_infill_density", new Slic3r::ConfigOptionPercent(0));
    config.set_key_value("detect_thin_wall", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("spiral_mode", new Slic3r::ConfigOptionBool(true));
    config.set_key_value("enable_wrapping_detection", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("precise_z_height", new Slic3r::ConfigOptionBool(false));
    if (params.nozzle_based_resize) {
        config.set_key_value("initial_layer_print_height", new Slic3r::ConfigOptionFloat(layer_height));
        object->config.set_key_value("layer_height", new Slic3r::ConfigOptionFloat(layer_height));
    }
    object->config.set_key_value("brim_type",
                                 new Slic3r::ConfigOptionEnum<Slic3r::BrimType>(Slic3r::BrimType::btOuterOnly));
    object->config.set_key_value("brim_width", new Slic3r::ConfigOptionFloat(3.0));
    object->config.set_key_value("brim_object_gap", new Slic3r::ConfigOptionFloat(0.0));
    params.vfa_layer_height = params.nozzle_based_resize ? layer_height : 0.0;
}

void setup_cornering(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
                     const Slic3r::Calib_Params& params, std::string& error)
{
    belt_calib_flip_ringing_tower(model, config);
    if (Slic3r::has_junction_deviation(config)) {
        config.set_key_value("machine_max_junction_deviation", new Slic3r::ConfigOptionFloats{params.end});
        set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(
            config, "default_junction_deviation", 0.0);
    } else {
        config.set_key_value("machine_max_jerk_x", new Slic3r::ConfigOptionFloats{params.end});
        config.set_key_value("machine_max_jerk_y", new Slic3r::ConfigOptionFloats{params.end});
        set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, "default_jerk", 0.0);
    }
    zero_pressure_advance_where_disabled(config);
    config.set_key_value("input_shaping_emit", new Slic3r::ConfigOptionBool(true));
    config.set_key_value("input_shaping_type",
                         new Slic3r::ConfigOptionEnum<Slic3r::InputShaperType>(Slic3r::InputShaperType::Disable));
    set_config_values<double, Slic3r::ConfigOptionFloats>(config, "slow_down_layer_time", 0.0);
    set_config_values<double, Slic3r::ConfigOptionFloats>(config, "slow_down_min_speed", 0.0);
    set_config_values<bool, Slic3r::ConfigOptionBools>(config, "slow_down_for_layer_cooling", false);
    double maximum_volumetric_speed = 0.0;
    if (const auto* option = config.option<Slic3r::ConfigOptionFloats>("filament_max_volumetric_speed");
        option != nullptr && !option->values.empty())
        maximum_volumetric_speed = option->get_at(0);
    set_config_values<double, Slic3r::ConfigOptionFloats>(
        config, "filament_max_volumetric_speed", std::max(maximum_volumetric_speed, 200.0));
    set_config_values<bool, Slic3r::ConfigOptionBools>(config, "enable_overhang_speed", false);
    config.set_key_value("timelapse_type",
                         new Slic3r::ConfigOptionEnum<Slic3r::TimelapseType>(Slic3r::TimelapseType::tlTraditional));
    config.set_key_value("wall_loops", new Slic3r::ConfigOptionInt(1));
    config.set_key_value("top_shell_layers", new Slic3r::ConfigOptionInt(0));
    config.set_key_value("bottom_shell_layers", new Slic3r::ConfigOptionInt(1));
    config.set_key_value("sparse_infill_density", new Slic3r::ConfigOptionPercent(0));
    config.set_key_value("detect_thin_wall", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("spiral_mode", new Slic3r::ConfigOptionBool(true));
    config.set_key_value("spiral_mode_smooth", new Slic3r::ConfigOptionBool(false));
    config.set_key_value("bottom_surface_pattern",
                         new Slic3r::ConfigOptionEnum<Slic3r::InfillPattern>(Slic3r::InfillPattern::ipRectilinear));
    const double maximum_speed = std::min(first_config_float(config, "machine_max_speed_x"),
                                          first_config_float(config, "machine_max_speed_y"));
    const double maximum_acceleration =
        first_config_float(config, "machine_max_acceleration_extruding");
    set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, "outer_wall_speed", maximum_speed);
    set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, "default_acceleration",
                                                                 maximum_acceleration);
    set_config_values<double, Slic3r::ConfigOptionFloatsNullable>(config, "outer_wall_acceleration",
                                                                 maximum_acceleration);
    config.set_key_value("precise_z_height", new Slic3r::ConfigOptionBool(false));
    for (Slic3r::ModelObject* object : model.objects) {
        if (object == nullptr)
            continue;
        object->config.set_key_value("brim_type",
                                     new Slic3r::ConfigOptionEnum<Slic3r::BrimType>(Slic3r::BrimType::btOuterOnly));
        object->config.set_key_value("brim_width", new Slic3r::ConfigOptionFloat(3.0));
        object->config.set_key_value("brim_object_gap", new Slic3r::ConfigOptionFloat(0.0));
    }
}

void setup_input_shaping(Slic3r::Model& model, Slic3r::DynamicPrintConfig& config,
                         Slic3r::Calib_Params& params, std::string& error)
{
    belt_calib_flip_ringing_tower(model, config);
    if (params.mode == Slic3r::CalibMode::Calib_Input_shaping_freq)
        config.set_key_value("layer_height", new Slic3r::ConfigOptionFloat(0.2));
    configure_ringing_common(model, config);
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
    params.accelerations = request.params.accelerations;
    params.speeds = request.params.speeds;
    params.shaper_type = request.params.shaper_type;
    params.is_linear = request.params.flow_linear;
    params.pass = request.params.flow_pass;
    params.pattern = request.params.flow_monotonic ? Slic3r::InfillPattern::ipMonotonic
                                                    : Slic3r::InfillPattern::ipArchimedeanChords;
    if (request.params.kind == CalibrationKind::input_shaping_frequency) {
        params.freqStartX = request.params.start;
        params.freqEndX = request.params.end;
        params.freqStartY = request.params.auxiliary_start;
        params.freqEndY = request.params.auxiliary_end;
        params.start = request.params.input_shaping_damping;
        params.end = 0.0;
    } else if (request.params.kind == CalibrationKind::input_shaping_damping) {
        params.freqStartX = request.params.auxiliary_start;
        params.freqStartY = request.params.auxiliary_end;
    }
    switch (params.mode) {
    case Slic3r::CalibMode::Calib_Temp_Tower:
    case Slic3r::CalibMode::Calib_Vol_speed_Tower:
    case Slic3r::CalibMode::Calib_PA_Line:
    case Slic3r::CalibMode::Calib_PA_Tower:
    case Slic3r::CalibMode::Calib_PA_Pattern:
    case Slic3r::CalibMode::Calib_Flow_Rate:
    case Slic3r::CalibMode::Calib_Retraction_tower:
    case Slic3r::CalibMode::Calib_VFA_Tower:
    case Slic3r::CalibMode::Calib_Cornering:
    case Slic3r::CalibMode::Calib_Input_shaping_freq:
    case Slic3r::CalibMode::Calib_Input_shaping_damp: break;
    default: return failure("This calibration mode is not available in the web interface.");
    }

    try {
        if (progress)
            progress({2, "Resolving project profiles"});
        std::string profile_error;
        Slic3r::DynamicPrintConfig config = profile_config(request.profiles, profile_error);
        if (!profile_error.empty() || config.empty())
            return failure(profile_error.empty() ? "The selected project profiles could not be resolved." : profile_error);

        if (params.mode == Slic3r::CalibMode::Calib_Input_shaping_freq ||
            params.mode == Slic3r::CalibMode::Calib_Input_shaping_damp) {
            const auto* flavor = config.option<Slic3r::ConfigOptionEnum<Slic3r::GCodeFlavor>>("gcode_flavor");
            const std::vector<std::string> supported = Slic3r::get_shaper_type_values_for_flavor(
                flavor == nullptr ? Slic3r::GCodeFlavor::gcfMarlinLegacy : flavor->value);
            if (supported.empty()) {
                if (!params.shaper_type.empty())
                    return failure("Input shaping is unavailable for the selected firmware flavor.");
            } else {
                if (params.shaper_type.empty())
                    params.shaper_type = supported.front();
                if (std::find(supported.begin(), supported.end(), params.shaper_type) == supported.end())
                    return failure("Select an input shaper type supported by the selected firmware flavor.");
            }
        }

        if (params.mode == Slic3r::CalibMode::Calib_Temp_Tower) {
            params.start = Slic3r::round_calib_temp(params.start);
            params.end = Slic3r::round_calib_temp(params.end);
        }
        if (const Slic3r::CalibParamsError error = Slic3r::check_calib_params(params, config);
            error != Slic3r::CalibParamsError::None)
            return failure(parameter_error_message(error, params.mode));

        if (params.mode == Slic3r::CalibMode::Calib_VFA_Tower) {
            Slic3r::DynamicPrintConfig filament_fit_config;
            filament_fit_config.set_key_value(
                "filament_max_volumetric_speed",
                new Slic3r::ConfigOptionFloats{
                    config_float_at(config, "filament_max_volumetric_speed", params.filament_id)});
            const std::vector<double> candidates =
                vfa_candidate_layer_heights_for_selection(request.profiles, params.extruder_id);
            const Slic3r::VfaSpeedFit fit = Slic3r::fit_vfa_speed(
                params, config, config, filament_fit_config,
                request.params.vfa_auto_adjust, candidates);
            if (fit.kind == Slic3r::VfaSpeedFit::ReducedLayerHeight) {
                params.vfa_layer_height = fit.layer_height;
            } else if (fit.kind == Slic3r::VfaSpeedFit::LoweredEnd) {
                params.end = fit.end;
                params.vfa_layer_height = fit.layer_height;
            }
        }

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
        case Slic3r::CalibMode::Calib_PA_Tower:
            asset = resources / "calib/pressure_advance/tower_with_seam.drc";
            break;
        case Slic3r::CalibMode::Calib_PA_Pattern:
            break;
        case Slic3r::CalibMode::Calib_Flow_Rate:
            asset = resources / "calib/filament_flow" /
                    (params.is_linear
                         ? (params.pass == 2 ? "Orca-LinearFlow_fine.3mf" : "Orca-LinearFlow.3mf")
                         : (params.pass == 2 ? "flowrate-test-pass2.3mf" : "flowrate-test-pass1.3mf"));
            break;
        case Slic3r::CalibMode::Calib_Retraction_tower:
            asset = resources / "calib/retraction/retraction_tower.drc";
            break;
        case Slic3r::CalibMode::Calib_VFA_Tower:
            asset = resources / "calib/vfa/vfa.drc";
            break;
        case Slic3r::CalibMode::Calib_Cornering:
        case Slic3r::CalibMode::Calib_Input_shaping_freq:
        case Slic3r::CalibMode::Calib_Input_shaping_damp:
            asset = resources / "calib/input_shaping/ringing_tower.drc";
            break;
        default: break;
        }
        const bool creates_pattern = params.mode == Slic3r::CalibMode::Calib_PA_Pattern;
        const bool belt_printer = config.opt_bool("belt_printer");
        const bool creates_belt_temperature =
            belt_printer && params.mode == Slic3r::CalibMode::Calib_Temp_Tower;
        Slic3r::Model model;
        if (!creates_pattern && !creates_belt_temperature) {
            std::error_code file_error;
            if (!std::filesystem::is_regular_file(asset, file_error) || file_error)
                return failure("The bundled calibration test model is missing.");

            if (progress)
                progress({8, "Loading the calibration test model"});
            model = read_model_file(asset.string());
            if (model.objects.empty())
                return failure("The bundled calibration model did not load.");
            for (Slic3r::ModelObject* object : model.objects)
                if (object != nullptr)
                    object->ensure_on_bed();
        } else if (progress) {
            progress({8, creates_pattern ? "Preparing the pressure-advance pattern"
                                         : "Preparing the belt temperature tower"});
        }

        std::string setup_error;
        switch (params.mode) {
        case Slic3r::CalibMode::Calib_Temp_Tower:
            if (creates_belt_temperature) {
                std::error_code file_error;
                if (!std::filesystem::is_regular_file(asset, file_error) || file_error)
                    return failure("The bundled temperature tower model is missing.");
                double belt_angle = 0.0;
                Slic3r::Vec3d belt_axis = Slic3r::Vec3d::UnitX();
                belt_calib_rotation_params(config, belt_angle, belt_axis);
                build_belt_temperature_sectioned(config, params, model, std::abs(belt_angle),
                                                 setup_error);
            } else {
                setup_temperature(model, config, params, setup_error);
            }
            break;
        case Slic3r::CalibMode::Calib_Vol_speed_Tower:
            setup_max_volumetric_speed(model, config, params, setup_error);
            break;
        case Slic3r::CalibMode::Calib_PA_Line:
            setup_pressure_advance_line(config);
            break;
        case Slic3r::CalibMode::Calib_PA_Tower:
            setup_pressure_advance_tower(model, config, params, setup_error);
            break;
        case Slic3r::CalibMode::Calib_PA_Pattern:
            setup_pressure_advance_pattern(
                model, config, params,
                request.profiles.vendor == "BBL" || request.profiles.vendor == "Bambu Lab", setup_error);
            break;
        case Slic3r::CalibMode::Calib_Flow_Rate:
            setup_flow_rate(model, config, params, setup_error);
            break;
        case Slic3r::CalibMode::Calib_Retraction_tower:
            setup_retraction(model, config, params, setup_error);
            break;
        case Slic3r::CalibMode::Calib_VFA_Tower:
            setup_vfa(model, config, params, setup_error);
            break;
        case Slic3r::CalibMode::Calib_Cornering:
            setup_cornering(model, config, params, setup_error);
            break;
        case Slic3r::CalibMode::Calib_Input_shaping_freq:
        case Slic3r::CalibMode::Calib_Input_shaping_damp:
            setup_input_shaping(model, config, params, setup_error);
            break;
        default: break;
        }
        if (!setup_error.empty())
            return failure(std::move(setup_error));

        assign_calibration_filament(model, params.filament_id);
        if (params.mode == Slic3r::CalibMode::Calib_PA_Pattern &&
            !generate_pressure_advance_pattern_gcodes(
                model, config,
                request.profiles.vendor == "BBL" || request.profiles.vendor == "Bambu Lab",
                setup_error))
            return failure(std::move(setup_error));
        if (belt_printer && !creates_belt_temperature)
            apply_belt_calibration_mode(model, config);
        if (params.mode != Slic3r::CalibMode::Calib_PA_Pattern && !belt_printer)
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
