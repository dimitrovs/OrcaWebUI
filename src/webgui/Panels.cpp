#include "Panels.hpp"

#include "engine/ProfileCatalog.hpp"
#include "engine/GCodeImportJob.hpp"
#include "ModelViewport.hpp"
#include "ToolpathViewport.hpp"
#include "model/OverrideSetFile.hpp"
#include "model/PrintOverrides.hpp"
#include "model/ModelTransform.hpp"
#include "model/Localization.hpp"

#include <Wt/WAnchor.h>
#include <Wt/WApplication.h>
#include <Wt/WCheckBox.h>
#include <Wt/WComboBox.h>
#include <Wt/WFileUpload.h>
#include <Wt/WFileResource.h>
#include <Wt/Http/Message.h>
#include <Wt/Http/Request.h>
#include <Wt/Json/Object.h>
#include <Wt/Json/Array.h>
#include <Wt/Json/Parser.h>
#include <Wt/Json/Serializer.h>
#include <Wt/Json/Value.h>
#include <Wt/WLineEdit.h>
#include <Wt/WMemoryResource.h>
#include <Wt/WMessageBox.h>
#include <Wt/WPasswordEdit.h>
#include <Wt/WImage.h>
#include <Wt/WProgressBar.h>
#include <Wt/WPushButton.h>
#include <Wt/WServer.h>
#include <Wt/WSlider.h>
#include <Wt/WTimer.h>
#include <Wt/WText.h>
#include <Wt/WTextArea.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <string_view>
#include <system_error>
#include <utility>

namespace orca::web {
namespace {

Wt::WContainerWidget* add_container(Wt::WContainerWidget& parent, const char* style_class)
{
    auto* widget = parent.addNew<Wt::WContainerWidget>();
    widget->addStyleClass(style_class);
    return widget;
}

Wt::WText* add_text(Wt::WContainerWidget& parent, const std::string& text, const char* style_class)
{
    auto* widget = parent.addNew<Wt::WText>(text, Wt::TextFormat::Plain);
    widget->addStyleClass(style_class);
    return widget;
}

std::array<double, 4> transform_matrix_point(const std::array<double, 16>& matrix,
                                             const std::array<double, 3>& point)
{
    return {matrix[0] * point[0] + matrix[1] * point[1] + matrix[2] * point[2] + matrix[3],
            matrix[4] * point[0] + matrix[5] * point[1] + matrix[6] * point[2] + matrix[7],
            matrix[8] * point[0] + matrix[9] * point[1] + matrix[10] * point[2] + matrix[11],
            matrix[12] * point[0] + matrix[13] * point[1] + matrix[14] * point[2] + matrix[15]};
}

std::string format_number(double value);

struct SectionControlWidgets
{
    Wt::WCheckBox* toggle{nullptr};
    Wt::WSlider*   slider{nullptr};
    Wt::WText*     label{nullptr};
};

std::pair<double, double> preview_height_bounds(const ModelPreviewData& data)
{
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = std::numeric_limits<double>::lowest();
    for (const ModelPreviewRange& range : data.model_ranges) {
        if (range.vertex_count == 0)
            continue;
        minimum = std::min(minimum, static_cast<double>(range.minimum[2]));
        maximum = std::max(maximum, static_cast<double>(range.maximum[2]));
    }
    if (!std::isfinite(minimum) || !std::isfinite(maximum))
        return {0.0, 0.0};
    return {minimum, maximum};
}

SectionControlWidgets add_section_controls(Wt::WContainerWidget& parent, double minimum_height,
                                          double maximum_height, bool& enabled, double& fraction,
                                          const std::function<void(bool, double)>& apply)
{
    SectionControlWidgets controls;
    auto* host = add_container(parent, "section-view-controls");
    controls.toggle = host->addNew<Wt::WCheckBox>("Section view");
    controls.toggle->addStyleClass("travel-toggle section-view-toggle");
    controls.slider = host->addNew<Wt::WSlider>(Wt::Orientation::Horizontal);
    controls.slider->addStyleClass("section-height-slider");
    controls.slider->setNativeControl(true);
    controls.slider->setRange(0, 1000);
    controls.slider->setTickInterval(100);
    controls.label = add_text(*host, "", "section-height-label");

    const bool has_range = maximum_height > minimum_height + 1.0e-5;
    if (!has_range)
        enabled = false;
    fraction = std::clamp(fraction, 0.0, 1.0);
    controls.toggle->setChecked(enabled);
    controls.toggle->setEnabled(has_range);
    controls.slider->setValue(static_cast<int>(std::lround(fraction * 1000.0)));
    controls.slider->setEnabled(enabled && has_range);
    controls.slider->setToolTip("Move the section plane between the lowest and highest visible points.");

    bool* enabled_target = &enabled;
    double* fraction_target = &fraction;
    std::function<void(bool, double)> apply_copy = apply;
    const auto height_at = [minimum_height, maximum_height](double value) {
        return minimum_height + (maximum_height - minimum_height) * std::clamp(value, 0.0, 1.0);
    };
    const auto set_label = [label = controls.label, minimum_height, maximum_height](bool on, double value) {
        label->setText(on ? "Z " + format_number(minimum_height + (maximum_height - minimum_height) *
                                                                              std::clamp(value, 0.0, 1.0)) +
                                     " mm"
                           : "Full model");
    };
    set_label(enabled, fraction);
    apply_copy(enabled, height_at(fraction));

    controls.toggle->changed().connect(
        [enabled_target, fraction_target, apply = apply_copy, set_label, height_at, has_range, toggle = controls.toggle,
         slider = controls.slider]() {
            *enabled_target = has_range && toggle->isChecked();
            slider->setEnabled(*enabled_target && has_range);
            set_label(*enabled_target, *fraction_target);
            apply(*enabled_target, height_at(*fraction_target));
        });
    controls.slider->valueChanged().connect(
        [enabled_target, fraction_target, apply = apply_copy, set_label, height_at](int value) {
            *fraction_target = std::clamp(static_cast<double>(value) / 1000.0, 0.0, 1.0);
            set_label(*enabled_target, *fraction_target);
            apply(*enabled_target, height_at(*fraction_target));
        });
    return controls;
}

std::string format_file_size(std::uint64_t bytes)
{
    static constexpr const char* units[] = {"B", "KiB", "MiB", "GiB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < std::size(units)) {
        value /= 1024.0;
        ++unit;
    }

    std::ostringstream output;
    output << std::fixed << std::setprecision(unit == 0 ? 0 : 1) << value << ' ' << units[unit];
    return output.str();
}

std::string profile_selection_key(const ProfileSelection& selection)
{
    constexpr char separator = '\x1f';
    std::string key = selection.vendor + separator + selection.printer + separator + selection.process;
    const std::vector<std::string> filaments = selected_filaments(selection);
    key.push_back(separator);
    key += std::to_string(filaments.size());
    for (const std::string& filament : filaments) {
        key.push_back(separator);
        key += filament;
    }
    key.push_back('\x1e');
    for (const std::uint32_t extruder : normalized_filament_map(selection)) {
        key += std::to_string(extruder);
        key.push_back(',');
    }
    return key;
}

std::string part_kind_label(const std::string& kind)
{
    if (kind == "negative_part")
        return "Negative part";
    if (kind == "modifier_part")
        return "Modifier";
    if (kind == "support_enforcer")
        return "Support enforcer";
    if (kind == "support_blocker")
        return "Support blocker";
    if (kind == "painted_modifier")
        return "Painted modifier";
    if (kind.compare(0, 12, "precise_seam") == 0)
        return "Precise seam";
    return "Part";
}

constexpr const char* editable_part_kind_values[]{
    "normal_part", "negative_part", "modifier_part", "support_enforcer", "support_blocker",
};

constexpr const char* editable_part_kind_labels[]{
    "Model part", "Negative part", "Parameter modifier", "Support enforcer", "Support blocker",
};

bool editable_part_kind(const std::string& kind)
{
    return std::find(std::begin(editable_part_kind_values), std::end(editable_part_kind_values), kind) !=
           std::end(editable_part_kind_values);
}

bool part_preview_visible(const std::string& kind)
{
    return kind.compare(0, 12, "precise_seam") != 0;
}

constexpr const char* primitive_shape_values[]{
    "cube", "cylinder", "sphere", "cone", "torus",
};

constexpr const char* primitive_shape_labels[]{
    "Cube", "Cylinder", "Sphere", "Cone", "Torus",
};

constexpr const char* primitive_dimension_labels[][3]{
    {"X", "Y", "Z"},
    {"Diameter", "Height", ""},
    {"Diameter", "", ""},
    {"Diameter", "Height", ""},
    {"Inner diameter", "Tube diameter", ""},
};

const char* primitive_shape_label(std::string_view shape)
{
    for (std::size_t index = 0; index < std::size(primitive_shape_values); ++index)
        if (shape == primitive_shape_values[index])
            return primitive_shape_labels[index];
    return "Primitive";
}

constexpr const char* plate_bed_labels[]{
    "Profile default",
    "Smooth Cool Plate",
    "Engineering Plate",
    "Smooth High Temp Plate",
    "Textured PEI Plate",
    "Textured Cool Plate",
    "Cool Plate (SuperTack)",
};

constexpr PlateBedType plate_bed_values[]{
    PlateBedType::inherit,       PlateBedType::cool,       PlateBedType::engineering,
    PlateBedType::high_temp,     PlateBedType::textured_pei, PlateBedType::textured_cool,
    PlateBedType::supertack,
};

constexpr const char* plate_sequence_labels[]{
    "Profile default",
    "By layer",
    "By object",
};

constexpr PlatePrintSequence plate_sequence_values[]{
    PlatePrintSequence::inherit,
    PlatePrintSequence::by_layer,
    PlatePrintSequence::by_object,
};

constexpr const char* plate_spiral_labels[]{
    "Profile default",
    "Off",
    "On",
};

constexpr PlateSpiralMode plate_spiral_values[]{
    PlateSpiralMode::inherit,
    PlateSpiralMode::off,
    PlateSpiralMode::on,
};

int plate_setting_index(PlateBedType value)
{
    for (std::size_t index = 0; index < std::size(plate_bed_values); ++index) {
        if (plate_bed_values[index] == value)
            return static_cast<int>(index);
    }
    return 0;
}

int plate_setting_index(PlatePrintSequence value)
{
    for (std::size_t index = 0; index < std::size(plate_sequence_values); ++index) {
        if (plate_sequence_values[index] == value)
            return static_cast<int>(index);
    }
    return 0;
}

int plate_setting_index(PlateSpiralMode value)
{
    for (std::size_t index = 0; index < std::size(plate_spiral_values); ++index) {
        if (plate_spiral_values[index] == value)
            return static_cast<int>(index);
    }
    return 0;
}

std::string model_structure_summary(const ModelFile& model)
{
    if (model.objects.empty())
        return format_file_size(model.size_bytes);
    std::size_t parts = 0;
    std::size_t hidden = 0;
    std::size_t non_printable = 0;
    for (const ModelObjectState& object : model.objects) {
        parts += object.parts.size();
        if (object.instances.empty()) {
            if (!object.visible)
                ++hidden;
            if (!object.printable)
                ++non_printable;
        } else {
            hidden += static_cast<std::size_t>(std::count_if(
                object.instances.begin(), object.instances.end(),
                [](const ModelInstanceState& instance) { return !instance.visible; }));
            non_printable += static_cast<std::size_t>(std::count_if(
                object.instances.begin(), object.instances.end(),
                [](const ModelInstanceState& instance) { return !instance.printable; }));
        }
    }
    std::string summary = format_file_size(model.size_bytes) + " · " +
                          std::to_string(model.objects.size()) +
                          (model.objects.size() == 1 ? " object · " : " objects · ") +
                          std::to_string(parts) + (parts == 1 ? " part" : " parts");
    if (hidden > 0)
        summary += " · " + std::to_string(hidden) + " hidden";
    if (non_printable > 0)
        summary += " · " + std::to_string(non_printable) + " excluded";
    return summary;
}

std::string format_filament_sequence(const std::vector<std::uint32_t>& sequence)
{
    std::string text;
    for (const std::uint32_t filament : sequence) {
        if (!text.empty())
            text.push_back(',');
        text += std::to_string(filament);
    }
    return text;
}

std::string format_layer_print_sequences(const std::vector<PlateLayerSequence>& ranges)
{
    std::string text;
    for (const PlateLayerSequence& range : ranges) {
        if (!text.empty())
            text += "; ";
        text += std::to_string(range.from_layer);
        text.push_back('-');
        if (range.to_layer)
            text += std::to_string(*range.to_layer);
        text.push_back(':');
        text += format_filament_sequence(range.order);
    }
    return text;
}

std::string model_count(std::size_t count)
{
    return count == 1 ? "1 model in this session" : std::to_string(count) + " models in this session";
}

std::string plate_model_count(std::size_t count)
{
    return count == 1 ? "1 model on this plate" : std::to_string(count) + " models on this plate";
}

std::string gcode_filename(const std::string& client_name)
{
    const auto separator = client_name.find_last_of("/\\");
    const std::string base = separator == std::string::npos ? client_name : client_name.substr(separator + 1);
    std::string clean;
    clean.reserve(std::min<std::size_t>(base.size(), 120));
    for (const unsigned char c : base) {
        if (clean.size() == 120)
            break;
        clean.push_back(std::isalnum(c) || c == '.' || c == '_' || c == '-' ? static_cast<char>(c) : '_');
    }
    if (clean.size() < 6 || clean.substr(clean.size() - 6) != ".gcode")
        clean = "printer-job.gcode";
    return clean;
}

std::string stl_filename(const std::string& client_name)
{
    const auto separator = client_name.find_last_of("/\\");
    std::string base = separator == std::string::npos ? client_name : client_name.substr(separator + 1);
    const auto extension = base.find_last_of('.');
    if (extension != std::string::npos && extension != 0)
        base.resize(extension);
    std::string clean;
    clean.reserve(std::min<std::size_t>(base.size() + 4, 120));
    for (const unsigned char c : base) {
        if (clean.size() >= 116)
            break;
        if (std::isalnum(c) || c == '.' || c == '_' || c == '-')
            clean.push_back(static_cast<char>(c));
        else if (!clean.empty() && clean.back() != '_')
            clean.push_back('_');
    }
    while (!clean.empty() && clean.back() == '_')
        clean.pop_back();
    if (clean.empty())
        clean = "model";
    clean += ".stl";
    return clean;
}

std::string clean_replacement_file_name(const std::string& name)
{
    const std::string base = std::filesystem::path(name).filename().string();
    std::string clean;
    clean.reserve(std::min<std::size_t>(base.size(), 160));
    for (const unsigned char c : base) {
        if (clean.size() >= 160)
            break;
        if (c >= 32 && c != 127 && c != '/' && c != '\\')
            clean.push_back(static_cast<char>(c));
    }
    while (!clean.empty() && clean.back() == ' ')
        clean.pop_back();
    return clean;
}

std::string replacement_extension(const std::string& name)
{
    const std::size_t position = name.find_last_of('.');
    if (position == std::string::npos)
        return {};
    std::string extension = name.substr(position);
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return extension;
}

bool supported_replacement_extension(const std::string& extension)
{
    static constexpr const char* supported[] = {
        ".3mf", ".amf", ".drc", ".fbx", ".glb", ".gltf", ".obj", ".ply", ".step", ".stl", ".stp",
    };
    return std::find(std::begin(supported), std::end(supported), extension) != std::end(supported);
}

ModelTransform duplicate_transform(const ModelFile& model, const std::shared_ptr<const ModelPreviewData>& preview)
{
    ModelTransform transform = model.transform;
    double lateral_offset = 10.0;
    if (preview) {
        const auto range = std::find_if(
            preview->model_ranges.begin(), preview->model_ranges.end(),
            [&](const ModelPreviewRange& candidate) { return candidate.model_id == model.id; });
        if (range != preview->model_ranges.end()) {
            const double width = range->maximum[0] - range->minimum[0];
            lateral_offset = std::max(10.0, width + 5.0);
            if (preview->bed_rectangular && range->maximum[0] + lateral_offset > preview->bed_maximum[0] &&
                range->minimum[0] - lateral_offset >= preview->bed_minimum[0])
                lateral_offset = -lateral_offset;
        }
    }
    transform.x_mm += lateral_offset;
    return transform;
}

constexpr const char* camera_view_label(ModelCameraView view)
{
    switch (view) {
    case ModelCameraView::default_view: return "Default";
    case ModelCameraView::top: return "Top";
    case ModelCameraView::bottom: return "Bottom";
    case ModelCameraView::front: return "Front";
    case ModelCameraView::rear: return "Rear";
    case ModelCameraView::left: return "Left";
    case ModelCameraView::right: return "Right";
    case ModelCameraView::plate: return "Plate";
    }
    return "Default";
}

constexpr ModelCameraView camera_views[]{
    ModelCameraView::default_view,
    ModelCameraView::top,
    ModelCameraView::bottom,
    ModelCameraView::front,
    ModelCameraView::rear,
    ModelCameraView::left,
    ModelCameraView::right,
    ModelCameraView::plate,
};

std::string format_number(double value)
{
    std::ostringstream output;
    output << std::setprecision(6) << value;
    return output.str();
}

std::string primitive_geometry_summary(const ModelPartState& part)
{
    std::string summary = primitive_shape_label(part.primitive_shape);
    summary += " · ";
    for (std::size_t index = 0; index < part.primitive_size.size(); ++index) {
        if (index != 0)
            summary += " × ";
        summary += format_number(part.primitive_size[index]);
    }
    summary += " mm";
    return summary;
}

std::string layer_profile_summary(const ModelObjectState& object)
{
    if (!object.layer_profile_resolved)
        return "Profile inherited from the native project.";
    if (object.layer_height_profile.empty())
        return "Reset to the selected layer height.";
    double minimum = object.layer_height_profile[1];
    double maximum = minimum;
    for (std::size_t index = 1; index < object.layer_height_profile.size(); index += 2) {
        minimum = std::min(minimum, object.layer_height_profile[index]);
        maximum = std::max(maximum, object.layer_height_profile[index]);
    }
    return std::to_string(object.layer_height_profile.size() / 2) + " control points · " +
           format_number(minimum) + "–" + format_number(maximum) + " mm";
}

std::string layer_profile_result_summary(const LayerProfileResult& result)
{
    return std::to_string(result.control_points) + " control points · " + std::to_string(result.layers) +
           " layers · " + format_number(result.minimum_layer_height) + "–" +
           format_number(result.maximum_layer_height) + " mm";
}

std::string format_filament_length(double millimeters)
{
    std::ostringstream output;
    if (millimeters >= 1000.0) {
        output << std::fixed << std::setprecision(3) << millimeters / 1000.0 << " m";
    } else {
        output << std::fixed << std::setprecision(1) << millimeters << " mm";
    }
    return output.str();
}

std::string format_duration(double seconds)
{
    const std::uint64_t total = static_cast<std::uint64_t>(std::max(seconds, 0.0));
    const std::uint64_t hours = total / 3600;
    const std::uint64_t minutes = (total % 3600) / 60;
    const std::uint64_t remaining = total % 60;
    std::ostringstream output;
    output << std::setfill('0') << std::setw(2) << hours << ':' << std::setw(2) << minutes << ':' << std::setw(2)
           << remaining;
    return output.str();
}

struct FilamentSlotFieldDefinition
{
    const char* key;
    const char* label;
    const char* group;
    bool        boolean{false};
};

constexpr FilamentSlotFieldDefinition filament_slot_fields[]{
    {"filament_colour", "Filament color (#RRGGBB)", "Appearance"},
    {"nozzle_temperature", "Nozzle temperature", "Temperature"},
    {"nozzle_temperature_initial_layer", "First-layer nozzle temperature", "Temperature"},
    {"supertack_plate_temp", "Supertack plate temperature", "Temperature"},
    {"supertack_plate_temp_initial_layer", "Supertack first-layer plate temperature", "Temperature"},
    {"cool_plate_temp", "Cool plate temperature", "Temperature"},
    {"cool_plate_temp_initial_layer", "Cool first-layer plate temperature", "Temperature"},
    {"textured_cool_plate_temp", "Textured cool plate temperature", "Temperature"},
    {"textured_cool_plate_temp_initial_layer", "Textured cool first-layer plate temperature", "Temperature"},
    {"eng_plate_temp", "Engineering plate temperature", "Temperature"},
    {"eng_plate_temp_initial_layer", "Engineering first-layer plate temperature", "Temperature"},
    {"hot_plate_temp", "Hot plate temperature", "Temperature"},
    {"hot_plate_temp_initial_layer", "Hot first-layer plate temperature", "Temperature"},
    {"textured_plate_temp", "Textured plate temperature", "Temperature"},
    {"textured_plate_temp_initial_layer", "Textured first-layer plate temperature", "Temperature"},
    {"chamber_temperature", "Chamber temperature", "Temperature"},
    {"chamber_minimal_temperature", "Minimum chamber temperature", "Temperature"},
    {"filament_flow_ratio", "Flow ratio", "Flow"},
    {"filament_max_volumetric_speed", "Maximum volumetric speed", "Flow"},
    {"fan_min_speed", "Minimum fan speed", "Cooling"},
    {"fan_max_speed", "Maximum fan speed", "Cooling"},
    {"close_fan_the_first_x_layers", "Close fan for first layers", "Cooling"},
    {"full_fan_speed_layer", "Full fan speed layer", "Cooling"},
    {"slow_down_layer_time", "Slow-down layer time", "Cooling"},
    {"slow_down_for_layer_cooling", "Slow down for layer cooling", "Cooling", true},
    {"fan_cooling_layer_time", "Minimum fan-speed layer time", "Cooling"},
    {"slow_down_min_speed", "Minimum slow-down speed", "Cooling"},
    {"reduce_fan_stop_start_freq", "Keep fan always on", "Cooling", true},
    {"dont_slow_down_outer_wall", "Do not slow down outer walls", "Cooling", true},
    {"overhang_fan_speed", "Overhang fan speed", "Cooling"},
    {"initial_layer_fan_speed", "First-layer fan speed", "Cooling"},
    {"support_material_interface_fan_speed", "Support interface fan speed", "Cooling"},
    {"internal_bridge_fan_speed", "Internal bridge fan speed", "Cooling"},
    {"ironing_fan_speed", "Ironing fan speed", "Cooling"},
    {"additional_cooling_fan_speed", "Auxiliary fan speed", "Cooling"},
};

std::string current_utc_time()
{
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
    const auto seconds_of_day = ((seconds % 86400) + 86400) % 86400;
    return format_duration(static_cast<double>(seconds_of_day));
}

bool parse_whole_number(const std::string& text, int minimum, int maximum, int& value)
{
    if (text.empty())
        return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && value >= minimum && value <= maximum;
}

std::string_view trim_text(std::string_view value)
{
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
        value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
        value.remove_suffix(1);
    return value;
}

bool parse_decimal_in_range(std::string_view text, double minimum, double maximum, double& value)
{
    text = trim_text(text);
    if (text.empty() || text.find('\0') != std::string_view::npos)
        return false;
    const std::string owned(text);
    char* end = nullptr;
    errno = 0;
    value = std::strtod(owned.c_str(), &end);
    return errno == 0 && end == owned.c_str() + owned.size() && std::isfinite(value) &&
           value >= minimum && value <= maximum;
}

bool parse_decimal_list(std::string_view text, double minimum, double maximum,
                        std::size_t limit, std::vector<double>& output)
{
    output.clear();
    text = trim_text(text);
    if (text.empty())
        return true;
    for (std::size_t index = 0; index < text.size();) {
        while (index < text.size() &&
               (text[index] == ',' || std::isspace(static_cast<unsigned char>(text[index]))))
            ++index;
        if (index == text.size())
            break;
        const std::size_t begin = index;
        while (index < text.size() && text[index] != ',' &&
               !std::isspace(static_cast<unsigned char>(text[index])))
            ++index;
        if (output.size() >= limit)
            return false;
        double value = 0.0;
        if (!parse_decimal_in_range(text.substr(begin, index - begin), minimum, maximum, value))
            return false;
        output.push_back(value);
    }
    return true;
}

bool parse_filament_order(std::string_view sequence, std::vector<std::uint32_t>& output, std::string& error)
{
    output.clear();
    sequence = trim_text(sequence);
    for (std::size_t index = 0; index < sequence.size();) {
        while (index < sequence.size() &&
               (sequence[index] == ',' || std::isspace(static_cast<unsigned char>(sequence[index]))))
            ++index;
        if (index == sequence.size())
            break;
        const std::size_t begin = index;
        while (index < sequence.size() && sequence[index] >= '0' && sequence[index] <= '9')
            ++index;
        if (begin == index ||
            (index < sequence.size() && sequence[index] != ',' &&
             !std::isspace(static_cast<unsigned char>(sequence[index])))) {
            error = "Filament order must be a comma-separated list of filament numbers.";
            return false;
        }
        std::uint32_t filament = 0;
        const auto parsed = std::from_chars(sequence.data() + begin, sequence.data() + index, filament);
        if (parsed.ec != std::errc{} || parsed.ptr != sequence.data() + index || filament == 0 || filament > 64 ||
            std::find(output.begin(), output.end(), filament) != output.end() || output.size() >= 64) {
            error = "Filament order accepts unique filament numbers from 1 to 64.";
            return false;
        }
        output.push_back(filament);
    }
    return true;
}

struct ParsedPlateOptions
{
    bool                       ok{true};
    std::string                error;
    std::optional<double>      skirt_start_angle;
    std::vector<std::uint32_t> first_layer_print_sequence;
    std::vector<PlateLayerSequence> other_layer_print_sequences;
};

ParsedPlateOptions parse_plate_options(const std::string& skirt_text, const std::string& sequence_text,
                                       const std::string& other_sequences_text)
{
    ParsedPlateOptions result;
    const std::string_view skirt = trim_text(skirt_text);
    if (!skirt.empty()) {
        std::string owned(skirt);
        char* end = nullptr;
        errno = 0;
        const double angle = std::strtod(owned.c_str(), &end);
        if (errno != 0 || end == owned.c_str() || *end != '\0' || !std::isfinite(angle) || angle < -180.0 ||
            angle > 180.0) {
            result.ok = false;
            result.error = "Skirt start angle must be blank or a number from -180 to 180 degrees.";
            return result;
        }
        result.skirt_start_angle = angle;
    }

    if (!sequence_text.empty() &&
        !parse_filament_order(trim_text(sequence_text), result.first_layer_print_sequence, result.error)) {
        result.ok = false;
        return result;
    }

    std::string_view remaining = trim_text(other_sequences_text);
    while (!remaining.empty()) {
        const std::size_t separator = remaining.find_first_of(";\n");
        const std::string_view item = trim_text(remaining.substr(0, separator));
        remaining = separator == std::string_view::npos ? std::string_view{} : trim_text(remaining.substr(separator + 1));
        if (item.empty())
            continue;
        const std::size_t colon = item.find(':');
        if (colon == std::string_view::npos) {
            result.ok = false;
            result.error = "Other-layer orders use 'start-end:1,2' or 'start-:1,2' entries separated by semicolons.";
            return result;
        }
        const std::string_view layers = trim_text(item.substr(0, colon));
        const std::size_t dash = layers.find('-');
        if (dash == std::string_view::npos || layers.find('-', dash + 1) != std::string_view::npos) {
            result.ok = false;
            result.error = "Each other-layer order needs a start layer and optional end layer.";
            return result;
        }
        std::uint32_t from = 0;
        const std::string_view from_text = trim_text(layers.substr(0, dash));
        const auto from_parsed = std::from_chars(from_text.data(), from_text.data() + from_text.size(), from);
        if (from_text.empty() || from_parsed.ec != std::errc{} ||
            from_parsed.ptr != from_text.data() + from_text.size() || from < 2 || from > 1000000) {
            result.ok = false;
            result.error = "Other-layer ranges must start at layer 2 or later.";
            return result;
        }
        PlateLayerSequence range;
        range.from_layer = from;
        const std::string_view to_text = trim_text(layers.substr(dash + 1));
        if (!to_text.empty()) {
            std::uint32_t to = 0;
            const auto to_parsed = std::from_chars(to_text.data(), to_text.data() + to_text.size(), to);
            if (to_parsed.ec != std::errc{} || to_parsed.ptr != to_text.data() + to_text.size() || to < from ||
                to > 1000000) {
                result.ok = false;
                result.error = "An other-layer range must end after it starts.";
                return result;
            }
            range.to_layer = to;
        }
        if (!parse_filament_order(item.substr(colon + 1), range.order, result.error) || range.order.empty()) {
            result.ok = false;
            if (result.error.empty())
                result.error = "Each other-layer range needs a filament order.";
            return result;
        }
        result.other_layer_print_sequences.push_back(std::move(range));
    }
    std::sort(result.other_layer_print_sequences.begin(), result.other_layer_print_sequences.end(),
              [](const PlateLayerSequence& left, const PlateLayerSequence& right) {
                  return left.from_layer < right.from_layer;
              });
    for (std::size_t index = 1; index < result.other_layer_print_sequences.size(); ++index) {
        const PlateLayerSequence& previous = result.other_layer_print_sequences[index - 1];
        if (previous.to_layer && result.other_layer_print_sequences[index].from_layer <= *previous.to_layer) {
            result.ok = false;
            result.error = "Other-layer print ranges cannot overlap.";
            return result;
        }
        if (!previous.to_layer) {
            result.ok = false;
            result.error = "A range without an end must be the final other-layer range.";
            return result;
        }
    }
    return result;
}

int combo_index(const std::vector<std::string>& values, const std::string& selected)
{
    const auto value = std::find(values.begin(), values.end(), selected);
    return value == values.end() ? 0 : static_cast<int>(value - values.begin());
}

void fill_combo(Wt::WComboBox& combo, const std::vector<std::string>& values, const std::string& selected)
{
    combo.clear();
    for (const auto& value : values)
        combo.addItem(value);
    if (!values.empty())
        combo.setCurrentIndex(combo_index(values, selected));
}

void post_to_session(const std::string& session_id,
                     const std::shared_ptr<std::atomic_bool>& alive,
                     std::function<void()> update,
                     std::function<void()> finish = {})
{
    auto* server = Wt::WServer::instance();
    if (!server)
        return;
    server->post(session_id, [alive, update = std::move(update), finish = std::move(finish)]() mutable {
        auto* application = Wt::WApplication::instance();
        if (!application)
            return;
        if (alive->load(std::memory_order_acquire)) {
            update();
            application->triggerUpdate();
        }
        if (finish)
            finish();
    });
}

} // namespace

SetupWizard::SetupWizard(ProjectSettings& settings,
                         PrinterConnectionSettings& printer_connection,
                         SessionUpdates& session_updates,
                         std::function<void(const ProfileSelection&)> apply,
                         std::function<void(const PrinterConnection&)> save_connection,
                         std::function<void(bool)> complete, NoticeCallback notify)
    : m_settings(settings),
      m_printer_connection(printer_connection),
      m_updates(session_updates),
      m_connection(printer_connection.snapshot()),
      m_apply(std::move(apply)),
      m_save_connection(std::move(save_connection)),
      m_complete(std::move(complete)),
      m_notify(std::move(notify)),
      m_alive(std::make_shared<std::atomic_bool>(true))
{
    addStyleClass("setup-wizard");
    if (m_connection.endpoint.empty())
        m_connection.host = PrinterHostType::flashforge;
    const std::vector<std::string> vendors = profile_vendors();
    const ProfileSelection current = m_settings.snapshot();
    if (!vendors.empty()) {
        bool current_valid = false;
        if (!current.vendor.empty()) {
            const ProfileCatalog& current_catalog = load_profile_catalog(current.vendor);
            current_valid = current_catalog.available() && profile_selection_valid(current_catalog, current);
        }
        if (current_valid) {
            m_selection = current;
        } else {
            std::string vendor = current.vendor;
            if (std::find(vendors.begin(), vendors.end(), vendor) == vendors.end())
                vendor = std::find(vendors.begin(), vendors.end(), "Custom") == vendors.end() ? vendors.front() : "Custom";
            const ProfileCatalog& catalog = load_profile_catalog(vendor);
            if (catalog.available())
                m_selection = default_profile_selection(catalog);
        }
    }
    render();
}

SetupWizard::~SetupWizard()
{
    if (m_alive)
        m_alive->store(false, std::memory_order_release);
}

void SetupWizard::start_discover_flashforge()
{
    if (m_busy)
        return;
    auto* app = Wt::WApplication::instance();
    if (!app)
        return;
    m_busy = true;
    m_detect_ok = false;
    m_detect_message = "Scanning local network for FlashForge printers...";
    render();

    const std::string session_id = app->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    std::thread([this, alive, session_id, updates]() {
        FlashforgeDiscoveryResult result = discover_flashforge_hosts(3000);
        if (auto* server = Wt::WServer::instance()) {
            server->post(session_id, [this, alive, updates, result = std::move(result)]() mutable {
                if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                    return;
                m_busy = false;
                m_discovered = std::move(result.printers);
                if (!result.ok || m_discovered.empty()) {
                    m_detect_ok = false;
                    m_detect_message = result.message.empty()
                                           ? "No FlashForge printers found on the LAN. Enter the IP address manually."
                                           : result.message;
                } else {
                    m_detect_ok = true;
                    const auto& first = m_discovered.front();
                    m_connection.host = PrinterHostType::flashforge;
                    m_connection.endpoint = first.endpoint;
                    if (!first.serial_number.empty())
                        m_connection.serial_number = first.serial_number;
                    m_detected_printer_name = first.name;
                    m_detect_message = "Found " + std::to_string(m_discovered.size()) + " printer(s). Selected " +
                                       first.name + " (" + first.endpoint + "). Enter access code if needed, then click Connect & detect.";
                }
                render();
                Wt::WApplication::instance()->triggerUpdate();
                updates->release();
            });
        }
    }).detach();
}

void SetupWizard::apply_detected_printer(const std::string& printer_name,
                                         const std::vector<FlashforgeSlotInfo>& slots)
{
    auto upper_copy = [](std::string text) {
        for (char& ch : text)
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        return text;
    };

    if (m_connection.host == PrinterHostType::flashforge) {
        const ProfileCatalog& ff = load_profile_catalog("Flashforge");
        if (ff.available()) {
            ProfileSelection sel = default_profile_selection(ff);
            const std::string hint = upper_copy(printer_name.empty() ? m_detected_printer_name : printer_name);
            const PrinterProfiles* matched = nullptr;
            if (!hint.empty()) {
                for (const PrinterProfiles& candidate : ff.printers) {
                    const std::string model_up = upper_copy(candidate.model);
                    const std::string name_up = upper_copy(candidate.name);
                    if ((!model_up.empty() && hint.find(model_up) != std::string::npos) ||
                        name_up.find(hint) != std::string::npos) {
                        matched = &candidate;
                        if (candidate.name.find("0.4 nozzle") != std::string::npos)
                            break;
                    }
                }
            }
            if (!matched && !ff.printers.empty())
                matched = &ff.printers.front();
            if (matched) {
                sel.printer = matched->name;
                if (!matched->processes.empty()) {
                    const ProcessProfiles* proc = &matched->processes.front();
                    for (const ProcessProfiles& candidate : matched->processes) {
                        if (candidate.name.find("0.20mm Standard") != std::string::npos) {
                            proc = &candidate;
                            break;
                        }
                    }
                    sel.process = proc->name;
                    if (!proc->filaments.empty())
                        sel.filament = proc->filaments.front();

                    std::vector<FlashforgeSlotInfo> loaded;
                    for (const auto& sl : slots) {
                        if (sl.has_filament)
                            loaded.push_back(sl);
                    }
                    std::sort(loaded.begin(), loaded.end(),
                              [](const FlashforgeSlotInfo& a, const FlashforgeSlotInfo& b) {
                                  return a.slot_id < b.slot_id;
                              });
                    if (!loaded.empty() && !proc->filaments.empty()) {
                        if (loaded.size() > max_filament_slots)
                            loaded.resize(max_filament_slots);
                        auto match_filament = [&](const std::string& material) -> std::string {
                            const std::string mat = upper_copy(material);
                            if (!mat.empty()) {
                                const std::string generic_pref = "GENERIC " + mat + " @";
                                for (const std::string& name : proc->filaments)
                                    if (upper_copy(name).rfind(generic_pref, 0) == 0)
                                        return name;
                                for (const std::string& name : proc->filaments)
                                    if (upper_copy(name).find("GENERIC " + mat) != std::string::npos)
                                        return name;
                                for (const std::string& name : proc->filaments)
                                    if (upper_copy(name).find(mat) != std::string::npos)
                                        return name;
                            }
                            return proc->filaments.front();
                        };
                        const std::uint32_t extruders = std::max<std::uint32_t>(matched->extruder_count, 1);
                        sel.additional_filaments.clear();
                        sel.filament_map.clear();
                        sel.filament_overrides.clear();
                        sel.filament_overrides.resize(loaded.size());
                        for (std::size_t i = 0; i < loaded.size(); ++i) {
                            const std::string f = match_filament(loaded[i].material_name);
                            if (i == 0)
                                sel.filament = f;
                            else
                                sel.additional_filaments.push_back(f);
                            sel.filament_map.push_back(
                                std::min<std::uint32_t>(static_cast<std::uint32_t>(i + 1), extruders));
                            std::string color = loaded[i].material_color;
                            if (!color.empty() && color.front() != '#')
                                color.insert(color.begin(), '#');
                            const bool valid_color = color.size() == 7 && color.front() == '#' &&
                                                     std::all_of(color.begin() + 1, color.end(),
                                                                 [](unsigned char c) { return std::isxdigit(c) != 0; });
                            if (valid_color)
                                sel.filament_overrides[i]["filament_colour"] = upper_copy(color);
                        }
                    }
                }
            }
            m_selection = std::move(sel);
        }
    }
}

void SetupWizard::start_connect_and_detect(PrinterHostType host, std::string endpoint,
                                           std::string serial, std::string api_key)
{
    if (m_busy)
        return;
    const NormalizedEndpoint norm = normalize_printer_endpoint(endpoint, host);
    if (!norm.valid) {
        m_detect_ok = false;
        m_detect_message = norm.error.empty() ? "Enter a valid printer IP address or URL." : norm.error;
        render();
        return;
    }

    m_connection.host = host;
    m_connection.endpoint = norm.endpoint;
    m_connection.serial_number = std::move(serial);
    m_connection.api_key = std::move(api_key);

    auto* app = Wt::WApplication::instance();
    if (!app)
        return;
    m_busy = true;
    m_detect_ok = false;
    m_detect_message = "Connecting to printer and detecting nozzles & filaments...";
    render();

    const std::string session_id = app->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    const PrinterConnection conn = m_connection;
    const ProfileSelection base_profiles = m_selection;
    m_updates.acquire();

    std::thread([this, alive, session_id, updates, conn, base_profiles]() {
        const PrinterHostRequest req{conn.host, conn.endpoint, conn.api_key, conn.serial_number};
        const PrinterHostResult test_res = test_printer_host(req);
        std::string detected_name;
        std::vector<FlashforgeSlotInfo> slots;
        if (test_res.ok && conn.host == PrinterHostType::flashforge &&
            !conn.serial_number.empty() && !conn.api_key.empty()) {
            const FlashforgeOperationResult st = fetch_flashforge_status(req);
            if (st.ok && st.status && !st.status->printer_name.empty())
                detected_name = st.status->printer_name;
            const FlashforgePrepareResult prep = prepare_flashforge_host(req, base_profiles);
            if (prep.ok)
                slots = prep.slots;
        }
        if (auto* server = Wt::WServer::instance()) {
            server->post(session_id, [this, alive, updates, test_res, detected_name = std::move(detected_name),
                                      slots = std::move(slots)]() mutable {
                if (!alive->load(std::memory_order_acquire) || !Wt::WApplication::instance())
                    return;
                m_busy = false;
                if (!test_res.ok) {
                    m_connected = false;
                    m_detect_ok = false;
                    m_detect_message = test_res.message.empty()
                                           ? "Could not reach the printer. Check IP, serial, and access code."
                                           : test_res.message;
                    render();
                    Wt::WApplication::instance()->triggerUpdate();
                    updates->release();
                    return;
                }
                m_connected = true;
                m_connection.ready = true;
                if (!detected_name.empty())
                    m_detected_printer_name = detected_name;
                if (m_save_connection)
                    m_save_connection(m_connection);
                apply_detected_printer(detected_name, slots);

                std::size_t loaded_count = 0;
                for (const auto& sl : slots)
                    if (sl.has_filament)
                        ++loaded_count;
                m_detect_ok = true;
                m_detect_message = "Connected to " +
                                   (m_detected_printer_name.empty() ? m_connection.endpoint : m_detected_printer_name) +
                                   (loaded_count > 0
                                        ? " — detected " + std::to_string(loaded_count) +
                                              " loaded filament slot(s) and preselected matching profiles."
                                        : " — verify the printer, nozzle and filament below.");
                m_page = 1;
                render();
                Wt::WApplication::instance()->triggerUpdate();
                updates->release();
            });
        }
    }).detach();
}

void SetupWizard::render()
{
    clear();

    auto* heading = add_container(*this, "setup-wizard-heading");
    add_text(*heading, "Set up OrcaWebUI", "setup-wizard-title");
    add_text(*heading,
             "Connect your printer once to configure the shared server defaults. Each user still works on their own "
             "independent models and projects.",
             "setup-wizard-subtitle");

    const std::vector<std::string> vendors = profile_vendors();
    if (vendors.empty()) {
        auto* card = add_container(*this, "setup-wizard-card");
        add_text(*card, "Profile catalog unavailable", "setup-wizard-card-title");
        add_text(*card, "This web build does not include the OrcaSlicer profile catalog required by the setup wizard.",
                 "setup-wizard-copy");
        auto* close = card->addNew<Wt::WPushButton>("Close");
        close->addStyleClass("button button-primary");
        close->clicked().connect([this]() {
            if (m_complete)
                m_complete(false);
        });
        return;
    }

    static constexpr const char* steps[] = {"Connect printer", "Printer & nozzle", "Filaments", "Review"};
    auto* step_bar = add_container(*this, "setup-wizard-steps");
    for (std::size_t index = 0; index < std::size(steps); ++index) {
        auto* step = add_container(*step_bar, index == m_page ? "setup-wizard-step active" : "setup-wizard-step");
        if (index < m_page)
            step->addStyleClass("complete");
        add_text(*step, std::to_string(index + 1) + ". " + steps[index], "setup-wizard-step-label");
    }

    auto* body = add_container(*this, "setup-wizard-card");
    std::function<void()> next;
    const char* next_label = "Next";

    if (m_page == 0) {
        add_text(*body, "Connect your printer", "setup-wizard-card-title");
        add_text(*body,
                 "Enter your printer type and address first. OrcaWebUI will connect, detect your printer model and "
                 "loaded filaments (when supported), and preselect matching profiles.",
                 "setup-wizard-copy");

        static constexpr PrinterHostType host_types[]{
            PrinterHostType::flashforge, PrinterHostType::moonraker, PrinterHostType::octoprint,
            PrinterHostType::prusalink,  PrinterHostType::prusaconnect, PrinterHostType::duet,
            PrinterHostType::astrobox,   PrinterHostType::esp3d,     PrinterHostType::flashair,
        };

        auto* grid = add_container(*body, "setup-wizard-grid");
        auto* host_field = add_container(*grid, "setup-wizard-field");
        add_text(*host_field, "Printer host type", "transform-label");
        auto* host_combo = host_field->addNew<Wt::WComboBox>();
        host_combo->addStyleClass("profile-combo");
        int current_host_idx = 0;
        for (std::size_t i = 0; i < std::size(host_types); ++i) {
            host_combo->addItem(printer_host_name(host_types[i]));
            if (host_types[i] == m_connection.host)
                current_host_idx = static_cast<int>(i);
        }
        host_combo->setCurrentIndex(current_host_idx);
        host_combo->changed().connect([this, host_combo]() {
            const int idx = host_combo->currentIndex();
            if (idx >= 0 && static_cast<std::size_t>(idx) < std::size(host_types)) {
                m_connection.host = host_types[static_cast<std::size_t>(idx)];
                m_detect_message.clear();
                render();
            }
        });

        auto* endpoint_field = add_container(*grid, "setup-wizard-field");
        add_text(*endpoint_field,
                 m_connection.host == PrinterHostType::flashforge ? "Printer IP address" : "Printer URL (IP:port)",
                 "transform-label");
        auto* endpoint_input = endpoint_field->addNew<Wt::WLineEdit>(m_connection.endpoint);
        endpoint_input->addStyleClass("override-input");
        endpoint_input->setPlaceholderText(m_connection.host == PrinterHostType::flashforge
                                               ? "192.168.1.50"
                                               : "http://192.168.1.50:7125");

        Wt::WLineEdit* serial_input = nullptr;
        if (m_connection.host == PrinterHostType::flashforge) {
            auto* serial_field = add_container(*grid, "setup-wizard-field");
            add_text(*serial_field, "Serial number (local API)", "transform-label");
            serial_input = serial_field->addNew<Wt::WLineEdit>(m_connection.serial_number);
            serial_input->addStyleClass("override-input");
            serial_input->setPlaceholderText("e.g. SNMM... (auto-filled by LAN scan)");
        }

        auto* key_field = add_container(*grid, "setup-wizard-field");
        add_text(*key_field,
                 m_connection.host == PrinterHostType::flashforge ? "Access code (local API)" : "API key / password",
                 "transform-label");
        auto* key_input = key_field->addNew<Wt::WLineEdit>(m_connection.api_key);
        key_input->setEchoMode(Wt::EchoMode::Password);
        key_input->addStyleClass("override-input");
        key_input->setPlaceholderText(m_connection.host == PrinterHostType::flashforge
                                          ? "8-character local access code"
                                          : "Optional API key");

        if (m_connection.host == PrinterHostType::flashforge) {
            auto* lan_row = add_container(*body, "setup-wizard-slot-row");
            auto* discover_btn = lan_row->addNew<Wt::WPushButton>(m_busy ? "Scanning..." : "Discover FlashForge on LAN");
            discover_btn->addStyleClass("button button-quiet");
            discover_btn->setEnabled(!m_busy);
            discover_btn->clicked().connect([this]() { start_discover_flashforge(); });

            if (!m_discovered.empty()) {
                auto* disc_combo = lan_row->addNew<Wt::WComboBox>();
                disc_combo->addStyleClass("profile-combo");
                for (const auto& d : m_discovered)
                    disc_combo->addItem(d.name + " (" + d.endpoint + ")");
                disc_combo->changed().connect([this, disc_combo]() {
                    const int idx = disc_combo->currentIndex();
                    if (idx >= 0 && static_cast<std::size_t>(idx) < m_discovered.size()) {
                        const auto& chosen = m_discovered[static_cast<std::size_t>(idx)];
                        m_connection.endpoint = chosen.endpoint;
                        m_connection.serial_number = chosen.serial_number;
                        m_detected_printer_name = chosen.name;
                        render();
                    }
                });
            }
        }

        if (!m_detect_message.empty()) {
            add_text(*body, m_detect_message,
                     m_detect_ok ? "setup-wizard-copy setup-wizard-detect-ok" : "setup-wizard-warning");
        }

        auto* manual_row = add_container(*body, "setup-wizard-slot-row");
        auto* offline_btn = manual_row->addNew<Wt::WPushButton>("Configure offline without connecting");
        offline_btn->addStyleClass("button button-quiet button-small");
        offline_btn->setEnabled(!m_busy);
        offline_btn->clicked().connect([this]() {
            m_page = 1;
            render();
        });

        next_label = m_busy ? "Connecting..." : "Connect & detect";
        next = [this, endpoint_input, serial_input, key_input]() {
            if (m_busy)
                return;
            start_connect_and_detect(m_connection.host, endpoint_input->text().toUTF8(),
                                     serial_input ? serial_input->text().toUTF8() : std::string{},
                                     key_input->text().toUTF8());
        };
    } else if (m_page == 1) {
        add_text(*body, "Printer, nozzle and process", "setup-wizard-card-title");
        if (m_detect_ok && !m_detect_message.empty())
            add_text(*body, m_detect_message, "setup-wizard-copy setup-wizard-detect-ok");
        const ProfileCatalog& catalog = load_profile_catalog(m_selection.vendor);
        auto* grid = add_container(*body, "setup-wizard-grid");

        auto* vendor_field = add_container(*grid, "setup-wizard-field");
        add_text(*vendor_field, "Vendor", "transform-label");
        auto* vendor = vendor_field->addNew<Wt::WComboBox>();
        vendor->addStyleClass("profile-combo setup-wizard-vendor");
        fill_combo(*vendor, vendors, m_selection.vendor);
        vendor->changed().connect([this, vendor]() {
            const std::string selected_vendor = vendor->currentText().toUTF8();
            const ProfileCatalog& next_catalog = load_profile_catalog(selected_vendor);
            if (next_catalog.available())
                m_selection = default_profile_selection(next_catalog);
            else {
                m_selection = ProfileSelection{};
                m_selection.vendor = selected_vendor;
            }
            m_page = 1;
            render();
        });

        if (!catalog.available()) {
            add_text(*body, catalog.error.empty() ? "No compatible FFF profiles were found for this vendor."
                                                   : catalog.error,
                     "setup-wizard-warning");
        } else {
            const auto selected_printer = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                                        [this](const PrinterProfiles& profile) {
                                                            return profile.name == m_selection.printer;
                                                        });
            const PrinterProfiles& printer_profile =
                selected_printer == catalog.printers.end() ? catalog.printers.front() : *selected_printer;
            const auto selected_process = std::find_if(printer_profile.processes.begin(), printer_profile.processes.end(),
                                                        [this](const ProcessProfiles& profile) {
                                                            return profile.name == m_selection.process;
                                                        });
            const ProcessProfiles& process_profile =
                selected_process == printer_profile.processes.end() ? printer_profile.processes.front() : *selected_process;
            if (m_selection.printer != printer_profile.name || m_selection.process != process_profile.name ||
                m_selection.filament.empty() ||
                std::find(process_profile.filaments.begin(), process_profile.filaments.end(), m_selection.filament) ==
                    process_profile.filaments.end()) {
                ProfileSelection repaired;
                repaired.vendor = catalog.vendor;
                repaired.printer = printer_profile.name;
                repaired.process = process_profile.name;
                repaired.filament = process_profile.filaments.empty() ? std::string{} : process_profile.filaments.front();
                m_selection = std::move(repaired);
            }

            auto* printer_field = add_container(*grid, "setup-wizard-field");
            add_text(*printer_field, "Printer & nozzle", "transform-label");
            auto* printer = printer_field->addNew<Wt::WComboBox>();
            printer->addStyleClass("profile-combo setup-wizard-printer");
            std::vector<std::string> printer_names;
            for (const PrinterProfiles& profile : catalog.printers)
                printer_names.push_back(profile.name);
            fill_combo(*printer, printer_names, printer_profile.name);
            printer->changed().connect([this, printer, &catalog]() {
                const std::string name = printer->currentText().toUTF8();
                const auto found = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                                [&](const PrinterProfiles& profile) { return profile.name == name; });
                if (found == catalog.printers.end() || found->processes.empty())
                    return;
                ProfileSelection updated;
                updated.vendor = catalog.vendor;
                updated.printer = found->name;
                const ProcessProfiles* preferred = &found->processes.front();
                for (const ProcessProfiles& candidate : found->processes) {
                    if (candidate.name.find("0.20mm Standard") != std::string::npos) {
                        preferred = &candidate;
                        break;
                    }
                }
                updated.process = preferred->name;
                if (!preferred->filaments.empty())
                    updated.filament = preferred->filaments.front();
                m_selection = std::move(updated);
                m_page = 1;
                render();
            });

            auto* process_field = add_container(*grid, "setup-wizard-field");
            add_text(*process_field, "Default process", "transform-label");
            auto* process = process_field->addNew<Wt::WComboBox>();
            process->addStyleClass("profile-combo setup-wizard-process");
            std::vector<std::string> process_names;
            for (const ProcessProfiles& profile : printer_profile.processes)
                process_names.push_back(profile.name);
            fill_combo(*process, process_names, process_profile.name);
            process->changed().connect([this, process, &printer_profile]() {
                const std::string name = process->currentText().toUTF8();
                const auto found = std::find_if(printer_profile.processes.begin(), printer_profile.processes.end(),
                                                [&](const ProcessProfiles& profile) { return profile.name == name; });
                if (found == printer_profile.processes.end())
                    return;
                ProfileSelection updated = m_selection;
                updated.process = found->name;
                updated.filament = found->filaments.empty() ? std::string{} : found->filaments.front();
                updated.additional_filaments.clear();
                updated.filament_map.clear();
                updated.filament_overrides.clear();
                m_selection = std::move(updated);
                m_page = 1;
                render();
            });

            add_text(*body,
                     catalog.vendor == "Custom" ? "Use the custom printer and firmware configuration as server default."
                                                 : "The selected printer supplies its printable area, nozzle size and defaults.",
                     "setup-wizard-copy");
            next_label = "Choose filaments";
            next = [this]() {
                m_page = 2;
                render();
            };
        }
    } else if (m_page == 2) {
        add_text(*body, "Default filaments", "setup-wizard-card-title");
        const ProfileCatalog& catalog = load_profile_catalog(m_selection.vendor);
        const auto printer = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                          [this](const PrinterProfiles& profile) { return profile.name == m_selection.printer; });
        const auto process = printer == catalog.printers.end()
                                 ? std::vector<ProcessProfiles>::const_iterator{}
                                 : std::find_if(printer->processes.begin(), printer->processes.end(),
                                                [this](const ProcessProfiles& profile) {
                                                    return profile.name == m_selection.process;
                                                });
        if (printer == catalog.printers.end() || process == printer->processes.end() || process->filaments.empty()) {
            add_text(*body, "The selected printer and process do not expose compatible filament profiles.",
                     "setup-wizard-warning");
        } else {
            add_text(*body,
                     "Review or adjust the preselected filament slots below. Use the material buttons or search box "
                     "to narrow the list.",
                     "setup-wizard-copy");

            auto lower_copy = [](std::string text) {
                for (char& ch : text)
                    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                return text;
            };
            auto add_color_swatch = [&](Wt::WContainerWidget& host, std::size_t slot_index) {
                if (slot_index >= m_selection.filament_overrides.size())
                    return;
                const auto it = m_selection.filament_overrides[slot_index].find("filament_colour");
                if (it == m_selection.filament_overrides[slot_index].end() || it->second.empty())
                    return;
                auto* swatch = add_container(host, "filament-color-swatch");
                swatch->setAttributeValue("style", "background-color:" + it->second + ";");
            };

            auto* filter_row = add_container(*body, "setup-wizard-filter-row");
            auto* pills = add_container(*filter_row, "setup-wizard-pills");
            static constexpr const char* materials[] = {"All", "PLA", "PETG", "ABS", "ASA", "TPU"};
            for (const char* mat : materials) {
                const bool active = (std::string(mat) == "All" && m_filament_material.empty()) ||
                                    m_filament_material == mat;
                auto* pill = pills->addNew<Wt::WPushButton>(mat);
                pill->addStyleClass(active ? "button button-primary button-small"
                                           : "button button-quiet button-small");
                pill->clicked().connect([this, material = std::string(mat)]() {
                    m_filament_material = (material == "All") ? std::string{} : material;
                    render();
                });
            }
            auto* search = filter_row->addNew<Wt::WLineEdit>(m_filament_filter);
            search->addStyleClass("transform-input setup-wizard-search");
            search->setPlaceholderText("Search filaments (e.g. Generic PLA, PETG)...");
            search->changed().connect([this, search]() {
                m_filament_filter = search->text().toUTF8();
                render();
            });
            search->enterPressed().connect([this, search]() {
                m_filament_filter = search->text().toUTF8();
                render();
            });

            const std::string mat_lc = lower_copy(m_filament_material);
            const std::string query_lc = lower_copy(m_filament_filter);
            std::vector<std::string> filtered;
            for (const std::string& f : process->filaments) {
                const std::string f_lc = lower_copy(f);
                if (!mat_lc.empty() && f_lc.find(mat_lc) == std::string::npos)
                    continue;
                if (!query_lc.empty() && f_lc.find(query_lc) == std::string::npos)
                    continue;
                filtered.push_back(f);
            }
            if (filtered.empty())
                filtered = process->filaments;

            const std::string current_primary =
                m_selection.filament.empty() ? process->filaments.front() : m_selection.filament;
            std::vector<std::string> primary_options = filtered;
            if (std::find(primary_options.begin(), primary_options.end(), current_primary) == primary_options.end())
                primary_options.insert(primary_options.begin(), current_primary);

            auto* primary_field = add_container(*body, "setup-wizard-field");
            auto* primary_hdr = add_container(*primary_field, "setup-wizard-slot-row");
            add_text(*primary_hdr, "Slot 1 (Default filament)", "transform-label");
            add_color_swatch(*primary_hdr, 0);
            auto* primary = primary_field->addNew<Wt::WComboBox>();
            primary->addStyleClass("profile-combo setup-wizard-primary-filament");
            fill_combo(*primary, primary_options, current_primary);
            primary->changed().connect([this, primary]() {
                m_selection.filament = primary->currentText().toUTF8();
            });

            add_text(*body, "Additional slots (optional, for AMS / IFS / multi-extruder)",
                     "transform-label setup-wizard-list-label");
            auto* slots_box = add_container(*body, "setup-wizard-slots-box");
            if (m_selection.additional_filaments.empty()) {
                add_text(*slots_box, "No extra slots configured. Click \"+ Add slot\" below if you use multiple spools.",
                         "setup-wizard-copy");
            } else {
                for (std::size_t idx = 0; idx < m_selection.additional_filaments.size(); ++idx) {
                    auto* row = add_container(*slots_box, "setup-wizard-slot-row");
                    add_text(*row, "Slot " + std::to_string(idx + 2), "setup-wizard-slot-label");
                    add_color_swatch(*row, idx + 1);
                    auto* combo = row->addNew<Wt::WComboBox>();
                    combo->addStyleClass("profile-combo");
                    std::vector<std::string> slot_options = filtered;
                    const std::string& cur_slot = m_selection.additional_filaments[idx];
                    if (std::find(slot_options.begin(), slot_options.end(), cur_slot) == slot_options.end())
                        slot_options.insert(slot_options.begin(), cur_slot);
                    fill_combo(*combo, slot_options, cur_slot);
                    combo->changed().connect([this, combo, idx]() {
                        if (idx < m_selection.additional_filaments.size())
                            m_selection.additional_filaments[idx] = combo->currentText().toUTF8();
                    });
                    auto* remove_btn = row->addNew<Wt::WPushButton>("Remove");
                    remove_btn->addStyleClass("button button-quiet button-small");
                    remove_btn->clicked().connect([this, idx]() {
                        if (idx < m_selection.additional_filaments.size()) {
                            m_selection.additional_filaments.erase(m_selection.additional_filaments.begin() +
                                                                   static_cast<std::ptrdiff_t>(idx));
                            if (idx + 1 < m_selection.filament_overrides.size())
                                m_selection.filament_overrides.erase(m_selection.filament_overrides.begin() +
                                                                     static_cast<std::ptrdiff_t>(idx + 1));
                            m_selection.filament_map.clear();
                            render();
                        }
                    });
                }
            }

            auto* add_row = add_container(*body, "setup-wizard-slot-row");
            auto* add_combo = add_row->addNew<Wt::WComboBox>();
            add_combo->addStyleClass("profile-combo");
            fill_combo(*add_combo, filtered, filtered.front());
            auto* add_btn = add_row->addNew<Wt::WPushButton>("+ Add slot");
            add_btn->addStyleClass("button button-quiet");
            add_btn->setEnabled(1 + m_selection.additional_filaments.size() < max_filament_slots);
            add_btn->clicked().connect([this, add_combo]() {
                if (1 + m_selection.additional_filaments.size() >= max_filament_slots)
                    return;
                m_selection.additional_filaments.push_back(add_combo->currentText().toUTF8());
                m_selection.filament_map.clear();
                render();
            });

            next_label = "Review";
            next = [this, primary]() {
                m_selection.filament = primary->currentText().toUTF8();
                if (m_selection.filament.empty()) {
                    if (m_notify)
                        m_notify("Select a default filament profile.", NoticeKind::error);
                    return;
                }
                m_page = 3;
                render();
            };
        }
    } else {
        add_text(*body, "Review server defaults", "setup-wizard-card-title");
        auto* summary = add_container(*body, "setup-wizard-summary");
        const auto add_summary = [&](const char* label, const std::string& value) {
            auto* row = add_container(*summary, "setup-wizard-summary-row");
            add_text(*row, label, "setup-wizard-summary-label");
            add_text(*row, value, "setup-wizard-summary-value");
        };
        if (!m_connection.endpoint.empty())
            add_summary("Connected printer",
                        std::string(printer_host_name(m_connection.host)) + " (" + m_connection.endpoint + ")");
        else
            add_summary("Connected printer", "Offline / not connected");
        add_summary("Vendor", m_selection.vendor);
        add_summary("Printer & nozzle", m_selection.printer);
        add_summary("Default process", m_selection.process);
        const std::vector<std::string> filaments = selected_filaments(m_selection);
        add_summary("Default filament (Slot 1)", filaments.empty() ? "None" : filaments.front());
        add_summary("Additional slots", filaments.size() <= 1 ? "None" : std::to_string(filaments.size() - 1));
        if (!filaments.empty()) {
            std::string names;
            for (std::size_t index = 0; index < filaments.size(); ++index) {
                if (index != 0)
                    names += ", ";
                names += "Slot " + std::to_string(index + 1) + ": " + filaments[index];
            }
            add_summary("Slots", names);
        }
        add_text(*body,
                 "Finishing saves this printer connection, profile and filament setup as the shared default for all "
                 "sessions on this server. Each session keeps its own independent models and projects.",
                 "setup-wizard-copy");
        next_label = "Finish setup";
        next = [this]() {
            if (!profile_selection_valid(load_profile_catalog(m_selection.vendor), m_selection)) {
                if (m_notify)
                    m_notify("The selected setup is no longer valid in the installed profile catalog.", NoticeKind::error);
                return;
            }
            if (!m_connection.endpoint.empty() && m_save_connection)
                m_save_connection(m_connection);
            if (m_apply)
                m_apply(m_selection);
            if (m_complete)
                m_complete(true);
        };
    }

    auto* actions = add_container(*this, "setup-wizard-actions");
    if (m_page > 0) {
        auto* back = actions->addNew<Wt::WPushButton>("Back");
        back->addStyleClass("button button-quiet setup-wizard-back");
        back->setEnabled(!m_busy);
        back->clicked().connect([this]() {
            if (m_page > 0)
                --m_page;
            render();
        });
    }
    auto* skip = actions->addNew<Wt::WPushButton>("Skip for now");
    skip->addStyleClass("button button-quiet setup-wizard-skip");
    skip->setEnabled(!m_busy);
    skip->clicked().connect([this]() {
        if (m_complete)
            m_complete(false);
    });
    if (next) {
        auto* advance = actions->addNew<Wt::WPushButton>(next_label);
        advance->addStyleClass("button button-primary setup-wizard-next");
        advance->setEnabled(!m_busy);
        advance->clicked().connect(std::move(next));
    }
}

PreparePanel::PreparePanel(SessionStore& store, ProjectSettings& settings, WebPreferenceSettings& web_preferences,
                           SessionUpdates& session_updates,
                           ProjectFileJob& project_job, ModelPreviewJob& model_preview_job,
                           LayerHeightProfileJob& layer_profile_job, AutoOrientJob& auto_orient_job,
                           ModelCutJob& model_cut_job,
                           ModelSimplifyJob& model_simplify_job,
                           ModelBooleanJob& model_boolean_job,
                           ModelSplitJob& model_split_job,
                           ModelRepairJob& model_repair_job,
                           ModelArrangeJob& model_arrange_job,
                           ModelPaintJob& model_paint_job,
                           ModelReplaceJob& model_replace_job,
                           TextEmbossJob& text_emboss_job,
                           NoticeCallback notify,
                           std::function<void(const ProfileSelection&)> persist_profile,
                           std::function<void()> project_changed)
    : m_store(store),
      m_settings(settings),
      m_web_preferences(web_preferences),
      m_updates(session_updates),
      m_project_job(project_job),
      m_model_preview_job(model_preview_job),
      m_layer_profile_job(layer_profile_job),
      m_auto_orient_job(auto_orient_job),
      m_model_cut_job(model_cut_job),
      m_model_simplify_job(model_simplify_job),
      m_model_boolean_job(model_boolean_job),
      m_model_split_job(model_split_job),
      m_model_repair_job(model_repair_job),
      m_model_arrange_job(model_arrange_job),
      m_model_paint_job(model_paint_job),
      m_model_replace_job(model_replace_job),
      m_text_emboss_job(text_emboss_job),
      m_notify(std::move(notify)),
      m_persist_profile(std::move(persist_profile)),
      m_project_changed(std::move(project_changed)),
      m_alive(std::make_shared<std::atomic_bool>(true))
{
    addStyleClass("workspace workspace-prepare");

    auto* heading = add_container(*this, "workspace-heading");
    add_text(*heading, "Prepare", "workspace-title");
    add_text(*heading, "Bring models into the project and choose how they will be printed.", "workspace-subtitle");

    auto* grid = add_container(*this, "prepare-grid");
    create_model_area(grid);
    create_upload_area(grid);
    create_settings_area(grid);

    refresh_models();
    start_model_preview();
}

PreparePanel::~PreparePanel()
{
    m_alive->store(false, std::memory_order_release);
    m_auto_orient_job.cancel_and_wait();
    m_model_cut_job.cancel_and_wait();
    m_model_simplify_job.cancel_and_wait();
    m_model_boolean_job.cancel_and_wait();
    m_model_split_job.cancel_and_wait();
    m_model_repair_job.cancel_and_wait();
    m_model_arrange_job.cancel_and_wait();
    m_model_paint_job.cancel_and_wait();
    m_model_replace_job.cancel_and_wait();
    m_text_emboss_job.cancel_and_wait();
}

void PreparePanel::run_shortcut(ShortcutAction action)
{
    switch (action) {
    case ShortcutAction::select_all_models:
        select_all_models();
        break;
    case ShortcutAction::undo_models:
        undo_models();
        break;
    case ShortcutAction::redo_models:
        redo_models();
        break;
    case ShortcutAction::delete_selected_models:
        if (!m_selected_model_ids.empty())
            remove_selected_models();
        break;
    case ShortcutAction::duplicate_selected_models:
        duplicate_selected_models();
        break;
    case ShortcutAction::cut_selected_models:
        cut_selected_models();
        break;
    case ShortcutAction::copy_selected_models:
        copy_selected_models();
        break;
    case ShortcutAction::paste_models:
        paste_models();
        break;
    case ShortcutAction::move_selection_left:
        move_selected_models(-10.0, 0.0);
        break;
    case ShortcutAction::move_selection_right:
        move_selected_models(10.0, 0.0);
        break;
    case ShortcutAction::move_selection_up:
        move_selected_models(0.0, 10.0);
        break;
    case ShortcutAction::move_selection_down:
        move_selected_models(0.0, -10.0);
        break;
    case ShortcutAction::rotate_selection_left:
        rotate_selected_models(45.0);
        break;
    case ShortcutAction::rotate_selection_right:
        rotate_selected_models(-45.0);
        break;
    case ShortcutAction::auto_arrange:
        arrange_models();
        break;
    default:
        break;
    }
}

void PreparePanel::focus_settings_search()
{
    if (m_override_search)
        m_override_search->setFocus();
    else
        m_notify("Print setting search is unavailable until a profile catalog is loaded.", NoticeKind::information);
}

void PreparePanel::open_model_file_picker(bool project_only)
{
    auto* application = Wt::WApplication::instance();
    if (!application || !m_model_upload || !m_model_upload_button)
        return;
    const std::string selector = "#" + m_model_upload->id() + " input[type=file]";
    application->doJavaScript(
        "(function(){const input=document.querySelector('" + selector + "');if(!input)return;"
        "const button=document.getElementById('" + m_model_upload_button->id() + "');if(!button)return;"
        "const original=input.getAttribute('accept')||'';"
        "const cleanup=function(){input.setAttribute('accept',original);"
        "input.removeEventListener('change',finish);input.removeEventListener('cancel',cancel);};"
        "const finish=function(){cleanup();button.click();};"
        "const cancel=function(){cleanup();};" +
        std::string(project_only ? "input.setAttribute('accept','.3mf');" : "") +
        "input.addEventListener('change',finish);input.addEventListener('cancel',cancel);input.click();})();");
}

void PreparePanel::set_camera_view(ModelCameraView view)
{
    m_camera_view = view;
    if (m_model_viewport)
        m_model_viewport->set_camera_view(view);
    for (std::size_t index = 0; index < m_camera_view_buttons.size() && index < std::size(camera_views); ++index) {
        if (camera_views[index] == view)
            m_camera_view_buttons[index]->addStyleClass("active");
        else
            m_camera_view_buttons[index]->removeStyleClass("active");
    }
}

void PreparePanel::create_model_area(Wt::WContainerWidget* parent)
{
    auto* card = add_container(*parent, "panel-card model-card");
    auto* card_heading = add_container(*card, "card-heading");
    add_text(*card_heading, "Models", "card-title");
    add_text(*card_heading, "Project", "eyebrow");

    auto* history = add_container(*card, "model-history");
    m_undo_button = history->addNew<Wt::WPushButton>("Undo");
    m_undo_button->addStyleClass("button button-quiet model-history-button");
    m_undo_button->clicked().connect([this]() { undo_models(); });
    m_redo_button = history->addNew<Wt::WPushButton>("Redo");
    m_redo_button->addStyleClass("button button-quiet model-history-button");
    m_redo_button->clicked().connect([this]() { redo_models(); });

    create_plate_bar(card);
    create_model_batch_controls(card);
    m_model_list = add_container(*card, "model-list");
}

void PreparePanel::create_plate_bar(Wt::WContainerWidget* parent)
{
    auto* bar = add_container(*parent, "plate-bar");
    auto* heading = add_container(*bar, "plate-bar-heading");
    add_text(*heading, "Build plates", "plate-bar-label");
    auto* add = heading->addNew<Wt::WPushButton>("New plate");
    add->addStyleClass("button button-quiet plate-action");
    add->clicked().connect([this]() { add_project_plate(); });
    m_remove_plate_button = heading->addNew<Wt::WPushButton>("Delete active");
    m_remove_plate_button->addStyleClass("button button-quiet plate-action");
    m_remove_plate_button->clicked().connect([this]() { remove_active_plate(); });

    m_plate_tabs = add_container(*bar, "plate-tabs");

    auto* editor = add_container(*bar, "plate-bar-controls");
    m_plate_name_input = editor->addNew<Wt::WLineEdit>();
    m_plate_name_input->addStyleClass("transform-input plate-name-input");
    m_plate_name_input->setPlaceholderText("Active plate name");
    m_plate_name_input->setAttributeValue("aria-label", "Active build plate name");
    auto* rename = editor->addNew<Wt::WPushButton>("Rename plate");
    rename->addStyleClass("button button-quiet plate-action");
    rename->clicked().connect([this]() { rename_active_plate(); });

    auto* move = add_container(*editor, "plate-move-controls");
    add_text(*move, "Move to", "plate-move-label");
    m_move_plate_combo = move->addNew<Wt::WComboBox>();
    m_move_plate_combo->addStyleClass("plate-move-combo");
    m_move_plate_combo->setAttributeValue("aria-label", "Destination build plate");
    m_move_plate_button = move->addNew<Wt::WPushButton>("Move selected");
    m_move_plate_button->addStyleClass("button button-quiet plate-action");
    m_move_plate_button->clicked().connect([this]() { move_selected_to_plate(); });

    auto* settings = add_container(*bar, "plate-settings-grid");
    auto add_setting = [&](const char* label, const char* aria, Wt::WComboBox*& combo,
                           const char* const* values, std::size_t count) {
        auto* field = add_container(*settings, "plate-setting-field");
        add_text(*field, label, "plate-setting-label");
        combo = field->addNew<Wt::WComboBox>();
        combo->addStyleClass("plate-setting-combo");
        combo->setAttributeValue("aria-label", aria);
        for (std::size_t index = 0; index < count; ++index)
            combo->addItem(values[index]);
    };
    add_setting("Bed type", "Build plate bed type", m_plate_bed_combo, plate_bed_labels,
                std::size(plate_bed_labels));
    m_plate_bed_combo->changed().connect([this]() { apply_active_plate_settings(); });
    add_setting("Print sequence", "Build plate print sequence", m_plate_sequence_combo,
                plate_sequence_labels, std::size(plate_sequence_labels));
    m_plate_sequence_combo->changed().connect([this]() { apply_active_plate_settings(); });
    add_setting("Spiral vase", "Build plate spiral vase mode", m_plate_spiral_combo,
                plate_spiral_labels, std::size(plate_spiral_labels));
    m_plate_spiral_combo->changed().connect([this]() { apply_active_plate_settings(); });

    auto add_text_setting = [&](const char* label, const char* placeholder, const char* aria,
                                Wt::WLineEdit*& input) {
        auto* field = add_container(*settings, "plate-setting-field");
        add_text(*field, label, "plate-setting-label");
        input = field->addNew<Wt::WLineEdit>();
        input->addStyleClass("transform-input plate-setting-input");
        input->setPlaceholderText(placeholder);
        input->setAttributeValue("aria-label", aria);
    };
    add_text_setting("Skirt start angle", "Profile default", "Build plate skirt start angle",
                     m_plate_skirt_angle_input);
    add_text_setting("First-layer order", "1,2 or blank for auto", "First-layer filament print order",
                     m_plate_first_sequence_input);
    auto* other_field = add_container(*settings, "plate-setting-field plate-setting-wide");
    add_text(*other_field, "Other-layer orders", "plate-setting-label");
    m_plate_other_sequence_input = other_field->addNew<Wt::WTextArea>();
    m_plate_other_sequence_input->addStyleClass("transform-input plate-setting-textarea");
    m_plate_other_sequence_input->setPlaceholderText("2-4:1,2; 5-:2,1 (blank for auto)");
    m_plate_other_sequence_input->setAttributeValue("aria-label", "Other-layer filament print order ranges");

    auto* settings_actions = add_container(*bar, "plate-settings-actions");
    m_plate_locked_checkbox = settings_actions->addNew<Wt::WCheckBox>("Lock plate");
    m_plate_locked_checkbox->addStyleClass("structure-toggle");
    m_plate_locked_checkbox->setToolTip("Prevent plate deletion and automatic arrangement.");
    auto* apply_settings = settings_actions->addNew<Wt::WPushButton>("Apply plate settings");
    apply_settings->addStyleClass("button button-secondary plate-action");
    apply_settings->clicked().connect([this]() { apply_active_plate_settings(); });
}

void PreparePanel::create_model_batch_controls(Wt::WContainerWidget* parent)
{
    auto* batch = add_container(*parent, "model-batch");
    m_batch_selection_status = add_text(*batch, "No models selected", "model-batch-status");

    auto* selection_actions = add_container(*batch, "model-batch-selection");
    m_select_all_button = selection_actions->addNew<Wt::WPushButton>("Select all");
    m_select_all_button->addStyleClass("button button-quiet model-batch-button");
    m_select_all_button->clicked().connect([this]() { select_all_models(); });
    m_clear_selection_button = selection_actions->addNew<Wt::WPushButton>("Clear");
    m_clear_selection_button->addStyleClass("button button-quiet model-batch-button");
    m_clear_selection_button->clicked().connect([this]() { clear_model_selection(); });

    auto* actions = add_container(*batch, "model-batch-actions");
    auto add_clipboard_button = [&](const char* label, std::function<void()> callback) {
        auto* button = actions->addNew<Wt::WPushButton>(label);
        button->addStyleClass("button button-quiet model-batch-button");
        button->clicked().connect(std::move(callback));
        return button;
    };
    m_copy_button = add_clipboard_button("Copy", [this]() { copy_selected_models(); });
    m_cut_button = add_clipboard_button("Cut", [this]() { cut_selected_models(); });
    m_paste_button = add_clipboard_button("Paste", [this]() { paste_models(); });
    auto add_action = [&](const char* label, std::function<void()> callback) {
        auto* button = actions->addNew<Wt::WPushButton>(label);
        button->addStyleClass("button button-secondary model-batch-button");
        button->clicked().connect(std::move(callback));
        m_batch_action_buttons.push_back(button);
        return button;
    };
    add_action("Duplicate selected", [this]() { duplicate_selected_models(); });
    add_action("Delete selected", [this]() { remove_selected_models(); });
    add_action("Center selected", [this]() { place_selected_models(ModelPlacement::center); });
    add_action("Drop selected", [this]() { place_selected_models(ModelPlacement::drop); });
    add_action("Fit selected", [this]() { place_selected_models(ModelPlacement::fit); });
    m_auto_orient_button = add_action("Auto-orient selected", [this]() { auto_orient_selected(); });
    add_action("Rotate selected +90 Z", [this]() { rotate_selected_models(90.0); });
    add_action("Reset selected", [this]() { reset_selected_models(); });

    auto* transform_toggle = actions->addNew<Wt::WPushButton>("Batch transform...");
    transform_toggle->addStyleClass("button button-secondary model-batch-button");
    m_batch_action_buttons.push_back(transform_toggle);
    transform_toggle->clicked().connect([this]() {
        if (m_batch_transform_panel)
            m_batch_transform_panel->setHidden(!m_batch_transform_panel->isHidden());
    });

    if (ModelBooleanJob::available()) {
        m_mesh_boolean_button = actions->addNew<Wt::WPushButton>("Mesh boolean...");
        m_mesh_boolean_button->addStyleClass("button button-secondary model-batch-button");
        m_mesh_boolean_button->clicked().connect([this]() {
            m_mesh_boolean_open = !m_mesh_boolean_open;
            refresh_mesh_boolean_controls();
        });
        m_mesh_boolean_host = add_container(*batch, "mesh-boolean-host");
    }

    m_batch_transform_panel = add_container(*batch, "batch-transform-panel");
    m_batch_transform_panel->setHidden(true);
    add_text(*m_batch_transform_panel,
             "Apply relative movement, rotation and scale to every selected model.", "muted-copy");
    auto* transform_grid = add_container(*m_batch_transform_panel, "batch-transform-grid");
    auto add_delta_field = [&](const char* label, const char* value, Wt::WLineEdit*& target) {
        auto* field = add_container(*transform_grid, "batch-transform-field");
        add_text(*field, label, "transform-label");
        target = field->addNew<Wt::WLineEdit>(value);
        target->addStyleClass("transform-input");
    };
    add_delta_field("Move X mm", "0", m_batch_x);
    add_delta_field("Move Y mm", "0", m_batch_y);
    add_delta_field("Move Z mm", "0", m_batch_z);
    add_delta_field("Rotate X deg", "0", m_batch_rotation_x);
    add_delta_field("Rotate Y deg", "0", m_batch_rotation_y);
    add_delta_field("Rotate Z deg", "0", m_batch_rotation_z);
    add_delta_field("Scale factor", "1", m_batch_scale);
    auto* mirror_row = add_container(*m_batch_transform_panel, "batch-transform-mirrors");
    m_batch_mirror_x = mirror_row->addNew<Wt::WCheckBox>("Mirror X");
    m_batch_mirror_y = mirror_row->addNew<Wt::WCheckBox>("Mirror Y");
    m_batch_mirror_z = mirror_row->addNew<Wt::WCheckBox>("Mirror Z");
    for (Wt::WCheckBox* mirror : {m_batch_mirror_x, m_batch_mirror_y, m_batch_mirror_z})
        mirror->addStyleClass("mirror-toggle");
    auto* transform_actions = add_container(*m_batch_transform_panel, "batch-transform-actions");
    auto* apply_transform = transform_actions->addNew<Wt::WPushButton>("Apply to selected");
    apply_transform->addStyleClass("button button-secondary model-batch-button");
    apply_transform->clicked().connect([this]() { apply_selected_transform_delta(); });
    auto* reset_transform = transform_actions->addNew<Wt::WPushButton>("Reset fields");
    reset_transform->addStyleClass("button button-quiet model-batch-button");
    reset_transform->clicked().connect([this]() {
        for (Wt::WLineEdit* field : {m_batch_x, m_batch_y, m_batch_z, m_batch_rotation_x, m_batch_rotation_y,
                                     m_batch_rotation_z})
            field->setText("0");
        m_batch_scale->setText("1");
        m_batch_mirror_x->setChecked(false);
        m_batch_mirror_y->setChecked(false);
        m_batch_mirror_z->setChecked(false);
    });
    update_model_batch_controls({});
}

void PreparePanel::create_upload_area(Wt::WContainerWidget* parent)
{
    auto* card = add_container(*parent, "panel-card upload-card");
    card->addStyleClass("upload-drop-zone");
    add_text(*card, "Build plate", "card-title");
    add_text(*card, "Upload a model to add it to this project.", "muted-copy");

    auto* plate = m_plate_host = add_container(*card, "empty-plate");
    add_text(*plate, "+", "empty-plate-mark");
    add_text(*plate, "Drop in from your files", "empty-plate-title");
    add_text(*plate, "3MF, STL, OBJ, AMF, STEP, PLY, DRC, GLTF, GLB and FBX", "empty-plate-copy");

    auto* upload = m_model_upload = card->addNew<Wt::WFileUpload>();
    upload->addStyleClass("model-upload-input");
    upload->setFilters(".3mf,.amf,.drc,.fbx,.glb,.gltf,.obj,.ply,.step,.stl,.stp");
    upload->setMultiple(true);
    upload->setProgressBar(std::make_unique<Wt::WProgressBar>());

    auto* upload_button = m_model_upload_button = card->addNew<Wt::WPushButton>("Add models");
    upload_button->addStyleClass("button button-primary upload-button");

    upload_button->clicked().connect([upload, upload_button]() {
        upload->upload();
        upload_button->disable();
    });
    upload->uploaded().connect([this, upload, upload_button]() {
        upload_button->enable();
        complete_upload(upload);
    });
    upload->fileTooLarge().connect([this, upload_button]() {
        upload_button->enable();
        m_notify("The selected file is larger than the server upload limit.", NoticeKind::error);
    });
    enable_model_drop(card, upload, upload_button);

    auto* text_panel = add_container(*card, "text-emboss-panel");
    add_text(*text_panel, "Text emboss", "paint-title");
    add_text(*text_panel,
             "Create a native text object or place raised or engraved text on a selected face.",
             "muted-copy");
    m_text_emboss_text = text_panel->addNew<Wt::WTextArea>();
    m_text_emboss_text->addStyleClass("override-textarea text-emboss-text");
    m_text_emboss_text->setRows(4);
    m_text_emboss_text->setColumns(20);
    m_text_emboss_text->setPlaceholderText("Text to emboss (newlines create multiple lines)");
    m_text_emboss_text->setAttributeValue("aria-label", "Text to emboss");

    auto* font_row = add_container(*text_panel, "text-emboss-row");
    add_text(*font_row, "Font", "override-label");
    m_text_emboss_font = font_row->addNew<Wt::WComboBox>();
    m_text_emboss_font->addStyleClass("profile-combo text-emboss-font");
    m_text_emboss_font->setAttributeValue("aria-label", "Emboss font");
    const std::vector<TextEmbossFont> text_fonts = TextEmbossJob::fonts();
    for (const TextEmbossFont& font : text_fonts)
        m_text_emboss_font->addItem(font.label);

    auto* placement_row = add_container(*text_panel, "text-emboss-row");
    add_text(*placement_row, "Placement", "override-label");
    m_text_emboss_placement = placement_row->addNew<Wt::WComboBox>();
    m_text_emboss_placement->addStyleClass("profile-combo text-emboss-placement");
    m_text_emboss_placement->setAttributeValue("aria-label", "Text emboss placement");
    m_text_emboss_placement->addItem("Add on build plate");
    m_text_emboss_placement->addItem("Raise on selected face");
    m_text_emboss_placement->addItem("Engrave selected face");
    m_text_emboss_placement->changed().connect([this]() {
        if (m_text_emboss_button) {
            const int mode = std::clamp(m_text_emboss_placement->currentIndex(), 0, 2);
            m_text_emboss_button->setText(mode == 0 ? "Add text object"
                                           : mode == 1 ? "Pick raised face"
                                                       : "Pick engraved face");
        }
        if (m_pending_text_emboss) {
            m_pending_text_emboss.reset();
            m_pending_text_emboss_model.reset();
            if (m_viewport_tool == ModelViewport::ViewportTool::text_emboss) {
                m_viewport_tool = ModelViewport::ViewportTool::none;
                if (m_model_viewport)
                    m_model_viewport->set_tool(m_viewport_tool);
                update_viewport_tool_buttons();
            }
            if (m_text_emboss_button)
                m_text_emboss_button->enable();
            if (m_text_emboss_status)
                m_text_emboss_status->setText("Placement mode changed. Submit the text settings again.");
        }
    });

    auto* dimensions = add_container(*text_panel, "text-emboss-grid");
    auto add_dimension = [&](const char* label, const char* value, const char* aria,
                             Wt::WLineEdit*& input) {
        auto* field = add_container(*dimensions, "text-emboss-field");
        add_text(*field, label, "override-label");
        input = field->addNew<Wt::WLineEdit>(value);
        input->addStyleClass("transform-input");
        input->setAttributeValue("aria-label", aria);
    };
    add_dimension("Height (mm)", "10", "Emboss text height in millimeters", m_text_emboss_height);
    add_dimension("Depth (mm)", "2", "Emboss extrusion depth in millimeters", m_text_emboss_depth);
    add_dimension("Rotation Z (deg)", "0", "Emboss rotation around Z in degrees", m_text_emboss_rotation);

    m_text_emboss_button = text_panel->addNew<Wt::WPushButton>("Add text object");
    m_text_emboss_button->addStyleClass("button button-secondary text-emboss-submit");
    m_text_emboss_button->clicked().connect([this]() { submit_text_emboss(); });
    const bool text_emboss_available = TextEmbossJob::available() && !text_fonts.empty();
    m_text_emboss_status = add_text(*text_panel,
                                    text_emboss_available
                                        ? "The text is added to the active build plate."
                                        : "Text emboss is unavailable in this standalone frontend.",
                                    "muted-copy text-emboss-status");
    if (!text_emboss_available)
        m_text_emboss_button->disable();
}

void PreparePanel::submit_text_emboss()
{
    if (!TextEmbossJob::available()) {
        m_notify("This web build does not include OrcaSlicer text emboss support.", NoticeKind::error);
        return;
    }
    if (m_text_emboss_running || m_text_emboss_job.running()) {
        m_notify("Wait for the current text operation to finish.", NoticeKind::information);
        return;
    }

    double height = 0.0;
    double depth = 0.0;
    double rotation = 0.0;
    if (!parse_decimal_in_range(m_text_emboss_height->text().toUTF8(), 0.5, 500.0, height)) {
        m_notify("Text height must be between 0.5 and 500 mm.", NoticeKind::error);
        return;
    }
    if (!parse_decimal_in_range(m_text_emboss_depth->text().toUTF8(), 0.1, 50.0, depth)) {
        m_notify("Text depth must be between 0.1 and 50 mm.", NoticeKind::error);
        return;
    }
    if (!parse_decimal_in_range(m_text_emboss_rotation->text().toUTF8(), 0.0, 360.0, rotation)) {
        m_notify("Text rotation must be between 0 and 360 degrees.", NoticeKind::error);
        return;
    }

    const auto fonts = TextEmbossJob::fonts();
    const int font_index = m_text_emboss_font ? m_text_emboss_font->currentIndex() : -1;
    if (font_index < 0 || static_cast<std::size_t>(font_index) >= fonts.size()) {
        m_notify("The embedded font catalog is unavailable.", NoticeKind::error);
        return;
    }

    TextEmbossRequest request;
    request.text = m_text_emboss_text->text().toUTF8();
    request.font_id = fonts[static_cast<std::size_t>(font_index)].id;
    request.height_mm = height;
    request.depth_mm = depth;
    request.rotation_z_degrees = rotation;

    const int placement = m_text_emboss_placement
                              ? std::clamp(m_text_emboss_placement->currentIndex(), 0, 2)
                              : 0;
    if (placement == 0) {
        const ProfileSelection selection = m_settings.snapshot();
        const ProfileCatalog& catalog = load_profile_catalog(selection.vendor);
        const auto printer = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                          [&](const PrinterProfiles& candidate) {
                                              return candidate.name == selection.printer;
                                          });
        if (printer == catalog.printers.end() || printer->printable_area.empty()) {
            m_notify("Select a printer profile before adding an embossed text object.", NoticeKind::error);
            return;
        }
        double minimum_x = printer->printable_area.front()[0];
        double maximum_x = minimum_x;
        double minimum_y = printer->printable_area.front()[1];
        double maximum_y = minimum_y;
        for (const auto& point : printer->printable_area) {
            minimum_x = std::min(minimum_x, point[0]);
            maximum_x = std::max(maximum_x, point[0]);
            minimum_y = std::min(minimum_y, point[1]);
            maximum_y = std::max(maximum_y, point[1]);
        }
        request.placement = TextEmbossPlacement::bed;
        request.place_x_mm = (minimum_x + maximum_x) * 0.5;
        request.place_y_mm = (minimum_y + maximum_y) * 0.5;
        start_text_emboss(std::move(request), std::nullopt);
        return;
    }

    if (m_selected_model_ids.size() != 1 || m_selected_model_id == 0) {
        m_notify("Select exactly one model before placing text on a face.", NoticeKind::information);
        return;
    }
    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    const auto target = std::find_if(models.begin(), models.end(), [&](const ModelFile& candidate) {
        return candidate.id == m_selected_model_id;
    });
    if (target == models.end() || !target->structure_resolved) {
        m_notify("Wait for the selected model preview before placing text on it.", NoticeKind::information);
        return;
    }
    request.placement = placement == 1 ? TextEmbossPlacement::raised_surface
                                       : TextEmbossPlacement::engraved_surface;
    request.model_id = target->id;
    m_pending_text_emboss = request;
    m_pending_text_emboss_model = *target;
    m_viewport_tool = ModelViewport::ViewportTool::text_emboss;
    if (m_model_viewport)
        m_model_viewport->set_tool(m_viewport_tool);
    update_viewport_tool_buttons();
    render_brim_ear_controls();
    render_paint_controls();
    m_text_emboss_button->disable();
    const std::string status = placement == 1
                                   ? "Click a face on the selected model to raise the text."
                                   : "Click a face on the selected model to engrave the text.";
    m_text_emboss_status->setText(status);
    m_notify(status.c_str(), NoticeKind::information);
}

void PreparePanel::start_text_emboss(TextEmbossRequest request,
                                     std::optional<ModelFile> target_model)
{

    const std::uint64_t generation = ++m_text_emboss_generation;
    m_text_emboss_running = true;
    m_text_emboss_button->disable();
    m_text_emboss_status->setText("Generating the native text geometry...");
    m_notify("Creating the embossed text object.", NoticeKind::information);

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_text_emboss_job.start(
        request, std::move(target_model), m_store.root(), "text-" + std::to_string(generation),
        [this, alive, session_id, generation, updates](TextEmbossResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_text_emboss(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_text_emboss_running = false;
        m_text_emboss_button->enable();
        m_text_emboss_status->setText("A text operation is already running.");
        m_notify("A text operation is already running.", NoticeKind::error);
    }
}

void PreparePanel::finish_text_emboss(std::uint64_t generation, TextEmbossResult result)
{
    if (generation != m_text_emboss_generation)
        return;
    m_text_emboss_running = false;
    if (m_text_emboss_button)
        m_text_emboss_button->enable();
    if (!result.success) {
        if (m_text_emboss_status)
            m_text_emboss_status->setText(result.error);
        m_notify(result.error.empty() ? "The text object could not be created." : result.error.c_str(),
                 NoticeKind::error);
        return;
    }

    std::uint64_t selected_id = 0;
    std::string selected_name = result.client_name;
    std::string message;
    if (result.derived_model) {
        std::vector<DerivedModelSource> sources;
        sources.push_back({result.path, result.client_name, "model/3mf", result.bytes});
        const auto replaced = m_store.replace_model_with_derived_sources(result.model_id, std::move(sources));
        if (!replaced) {
            std::error_code cleanup_error;
            std::filesystem::remove(result.path, cleanup_error);
            const std::string error = "The embossed text could not be applied to the selected model.";
            if (m_text_emboss_status)
                m_text_emboss_status->setText(error);
            m_notify(error.c_str(), NoticeKind::error);
            return;
        }
        selected_id = result.model_id;
        message = "Updated " + selected_name + " with embossed text.";
    } else {
        ImportResult imported = m_store.import_file(result.path, result.client_name, ImportTransfer::move);
        if (!imported.ok()) {
            std::error_code cleanup_error;
            std::filesystem::remove(result.path, cleanup_error);
            const std::string error = "The embossed text model could not be added to the project: " +
                                      SessionStore::error_message(imported.error);
            if (m_text_emboss_status)
                m_text_emboss_status->setText(error);
            m_notify(error.c_str(), NoticeKind::error);
            return;
        }
        selected_id = imported.model->id;
        selected_name = imported.model->client_name;
        message = "Added " + selected_name + " to the active build plate.";
    }

    if (m_text_emboss_status)
        m_text_emboss_status->setText(message);
    if (m_text_emboss_text)
        m_text_emboss_text->setText("");
    select_model(selected_id);
    start_model_preview();
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::enable_model_drop(Wt::WContainerWidget* zone, Wt::WFileUpload* upload,
                                     Wt::WPushButton* upload_button)
{
    auto* application = Wt::WApplication::instance();
    if (!application || !zone || !upload || !upload_button)
        return;
    application->doJavaScript(
        "(function(){const zone=document.getElementById('" + zone->id() + "');"
        "const upload=document.getElementById('" + upload->id() + "');"
        "const button=document.getElementById('" + upload_button->id() + "');"
        "if(!zone||!upload||!button)return;let depth=0;"
        "const drag=function(event){return event.dataTransfer&&"
        "Array.from(event.dataTransfer.types||[]).includes('Files');};"
        "zone.addEventListener('dragenter',function(event){if(!drag(event))return;event.preventDefault();depth++;"
        "zone.classList.add('drag-over');});"
        "zone.addEventListener('dragover',function(event){if(!drag(event))return;event.preventDefault();"
        "event.dataTransfer.dropEffect='copy';zone.classList.add('drag-over');});"
        "zone.addEventListener('dragleave',function(){if(depth>0)depth--;if(depth===0)zone.classList.remove('drag-over');});"
        "zone.addEventListener('drop',function(event){if(!drag(event))return;event.preventDefault();"
        "event.stopPropagation();depth=0;zone.classList.remove('drag-over');"
        "const input=upload.querySelector('input[type=file]');"
        "if(!input||!event.dataTransfer.files.length)return;"
        "try{const transfer=new DataTransfer();for(const file of event.dataTransfer.files)transfer.items.add(file);"
        "input.files=transfer.files;}catch(error){return;}button.click();});})();");
}

void PreparePanel::create_settings_area(Wt::WContainerWidget* parent)
{
    auto* column = add_container(*parent, "settings-column");

    const std::vector<std::string> vendors = profile_vendors();
    if (vendors.empty()) {
        auto* printer = add_container(*column, "panel-card compact-card");
        add_text(*printer, "Profiles", "eyebrow");
        add_text(*printer, "No profile catalog", "setting-value");
        add_text(*printer, "This web build does not include OrcaSlicer profiles.",
                 "muted-copy");
        return;
    }

    ProfileSelection selection = m_settings.snapshot();
    const bool known_vendor = std::find(vendors.begin(), vendors.end(), selection.vendor) != vendors.end();
    if (!known_vendor)
        selection.vendor = std::find(vendors.begin(), vendors.end(), "Custom") == vendors.end() ? vendors.front() : "Custom";
    const ProfileCatalog& catalog = load_profile_catalog(selection.vendor);
    if (!catalog.available() || !profile_selection_valid(catalog, selection)) {
        selection = default_profile_selection(catalog);
    }
    if (!catalog.available()) {
        auto* printer = add_container(*column, "panel-card compact-card");
        add_text(*printer, "Profiles", "eyebrow");
        add_text(*printer, "No compatible profiles", "setting-value");
        add_text(*printer, catalog.error.empty() ? "No compatible FFF profiles were found." : catalog.error, "muted-copy");
        return;
    }
    m_settings.set(selection);
    if (m_persist_profile)
        m_persist_profile(selection);

    auto* family = add_container(*column, "panel-card compact-card");
    add_text(*family, "Vendor", "eyebrow");
    auto* vendor_combo = m_vendor_combo = family->addNew<Wt::WComboBox>();
    vendor_combo->addStyleClass("profile-combo");
    fill_combo(*vendor_combo, vendors, selection.vendor);

    auto* printer = add_container(*column, "panel-card compact-card");
    add_text(*printer, "Printer", "eyebrow");
    auto* printer_combo = m_printer_combo = printer->addNew<Wt::WComboBox>();
    printer_combo->addStyleClass("profile-combo");
    std::vector<std::string> printer_names;
    for (const auto& profile : catalog.printers)
        printer_names.push_back(profile.name);
    fill_combo(*printer_combo, printer_names, selection.printer);
    add_text(*printer, "Printer and firmware profile.", "muted-copy");

    auto* process = add_container(*column, "panel-card compact-card");
    add_text(*process, "Process", "eyebrow");
    auto* process_combo = m_process_combo = process->addNew<Wt::WComboBox>();
    process_combo->addStyleClass("profile-combo");

    auto* filament = add_container(*column, "panel-card compact-card");
    add_text(*filament, "Filaments", "eyebrow");
    auto* primary_header = add_container(*filament, "filament-slot-header");
    add_text(*primary_header, "FILAMENT 1", "filament-slot-label");
    m_filament_primary_color_badge = add_container(*primary_header, "filament-color-badge");
    auto* filament_combo = m_filament_combo = filament->addNew<Wt::WComboBox>();
    filament_combo->addStyleClass("profile-combo");
    auto* primary_extruder = add_container(*filament, "filament-slot-row filament-primary-row");
    add_text(*primary_extruder, "EXTRUDER", "filament-slot-label");
    m_filament_extruder_combo = primary_extruder->addNew<Wt::WComboBox>();
    m_filament_extruder_combo->addStyleClass("profile-combo filament-extruder-combo");
    m_filament_primary_settings_button = primary_extruder->addNew<Wt::WPushButton>("Slot settings");
    m_filament_primary_settings_button->addStyleClass("button button-quiet filament-slot-settings");
    m_filament_primary_settings_button->clicked().connect([this]() {
        if (m_filament_slot_editor && *m_filament_slot_editor == 0)
            m_filament_slot_editor.reset();
        else
            m_filament_slot_editor = 0;
        refresh_filament_controls();
    });
    m_filament_slots_host = add_container(*filament, "filament-slots-host");
    m_filament_slot_editor_host = add_container(*filament, "filament-slot-editor-host");
    m_add_filament_button = filament->addNew<Wt::WPushButton>("Add filament slot");
    m_add_filament_button->addStyleClass("button button-quiet override-apply");
    add_text(*filament,
             "Each slot can override filament temperatures, flow and cooling. Blank values inherit the shared override or selected profile.",
             "muted-copy filament-slots-note");

    auto printer_profiles = [](const ProfileCatalog& profiles, const std::string& name) -> const PrinterProfiles& {
        const auto found = std::find_if(profiles.printers.begin(), profiles.printers.end(), [&](const PrinterProfiles& profile) {
            return profile.name == name;
        });
        return found == profiles.printers.end() ? profiles.printers.front() : *found;
    };

    auto process_names = [](const PrinterProfiles& profiles) {
        std::vector<std::string> names;
        names.reserve(profiles.processes.size());
        for (const auto& process : profiles.processes)
            names.push_back(process.name);
        return names;
    };
    auto process_profiles = [](const PrinterProfiles& profiles, const std::string& name) -> const ProcessProfiles& {
        const auto found = std::find_if(profiles.processes.begin(), profiles.processes.end(), [&](const ProcessProfiles& process) {
            return process.name == name;
        });
        return found == profiles.processes.end() ? profiles.processes.front() : *found;
    };

    const PrinterProfiles& selected_printer = printer_profiles(catalog, selection.printer);
    fill_combo(*process_combo, process_names(selected_printer), selection.process);
    fill_combo(*filament_combo, process_profiles(selected_printer, selection.process).filaments, selection.filament);

    auto* overrides_card = add_container(*column, "panel-card compact-card override-card");
    m_override_refreshers.clear();
    add_text(*overrides_card, "Print overrides", "eyebrow");
    add_text(*overrides_card, "Leave a field blank to use the selected printer, filament or process profile.",
             "muted-copy");
    struct SearchField
    {
        std::string           terms;
        std::string           key;
        Wt::WContainerWidget* field{nullptr};
        int                   section{-1};
    };
    struct SearchSection
    {
        std::string                        title;
        std::string                        tab;
        Wt::WContainerWidget*              wrapper{nullptr};
        Wt::WPushButton*                   toggle{nullptr};
        Wt::WContainerWidget*              body{nullptr};
        std::vector<Wt::WContainerWidget*> fields;
        std::vector<std::string>           keys;
        bool                               expanded{false};
    };
    auto search_fields = std::make_shared<std::vector<SearchField>>();
    auto search_sections = std::make_shared<std::vector<SearchSection>>();
    auto active_override_tab = std::make_shared<std::string>("Quality");
    auto tab_buttons = std::make_shared<std::vector<std::pair<std::string, Wt::WPushButton*>>>();
    auto reset_fields = std::make_shared<std::vector<std::function<void()>>>();
    auto normalize_search = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return text;
    };
    auto section_tab_for = [](std::string_view title) -> std::string {
        if (title == "Shells and surfaces" || title == "Lines and walls" || title == "Ironing" ||
            title == "Seams and scarf joints" || title == "Geometry quality")
            return "Quality";
        if (title == "Flow ratios" || title == "Bridge geometry")
            return "Strength";
        if (title == "Speeds" || title == "Print order" || title == "Acceleration" || title == "Jerk")
            return "Speed";
        if (title == "Support" || title == "Skirt and brim")
            return "Support";
        if (title == "Temperatures" || title == "Cooling" || title == "Retraction")
            return "Filament";
        return "Printer";
    };

    auto* override_search = m_override_search = overrides_card->addNew<Wt::WLineEdit>();
    override_search->addStyleClass("override-input override-search");
    override_search->setPlaceholderText("Find a print setting or native key");
    m_changed_only_override_filter =
        overrides_card->addNew<Wt::WCheckBox>("Show only manual settings changed from the profile");
    m_changed_only_override_filter->addStyleClass("travel-toggle override-changed-filter");

    auto* top_override_actions = add_container(*overrides_card, "override-top-actions");
    auto* apply = top_override_actions->addNew<Wt::WPushButton>("Apply overrides");
    apply->addStyleClass("button button-secondary override-apply");
    auto* reset_overrides = top_override_actions->addNew<Wt::WPushButton>("Reset to profile");
    reset_overrides->addStyleClass("button button-quiet override-apply override-reset");

    auto* override_tabs_bar = add_container(*overrides_card, "override-tabs");
    static constexpr const char* override_tab_names[] = {"Quality", "Strength", "Speed", "Support", "Filament", "Printer"};
    for (const char* tab_name : override_tab_names) {
        auto* btn = override_tabs_bar->addNew<Wt::WPushButton>(tab_name);
        btn->addStyleClass(std::string(tab_name) == *active_override_tab ? "button button-primary button-small override-tab-btn"
                                                                         : "button button-quiet button-small override-tab-btn");
        tab_buttons->emplace_back(tab_name, btn);
    }

    auto* override_sections_host = add_container(*overrides_card, "override-sections-host");
    Wt::WContainerWidget* active_field_host = override_sections_host;
    int                   active_search_section = -1;
    auto begin_override_section = [&](const char* title) {
        const std::string tab = section_tab_for(title);
        const bool first_in_tab = std::none_of(search_sections->begin(), search_sections->end(),
                                               [&](const SearchSection& s) { return s.tab == tab; });
        auto* wrapper = add_container(*override_sections_host, "override-accordion");
        auto* toggle = wrapper->addNew<Wt::WPushButton>(std::string(first_in_tab ? "▾ " : "▸ ") + title);
        toggle->addStyleClass("override-section-toggle");
        active_field_host = add_container(*wrapper, "override-field-section");
        active_field_host->setHidden(!first_in_tab);
        active_search_section = static_cast<int>(search_sections->size());
        search_sections->push_back({title, tab, wrapper, toggle, active_field_host, {}, {}, first_in_tab});
        const std::size_t idx = static_cast<std::size_t>(active_search_section);
        toggle->clicked().connect([search_sections, idx]() {
            SearchSection& sec = (*search_sections)[idx];
            sec.expanded = !sec.expanded;
            sec.body->setHidden(!sec.expanded);
            std::string label = sec.toggle->text().toUTF8();
            if (label.rfind("▾ ", 0) == 0)
                label.replace(0, 4, "▸ ");
            else if (label.rfind("▸ ", 0) == 0)
                label.replace(0, 4, "▾ ");
            sec.toggle->setText(label);
        });
    };
    auto searchable_field = [&](const char* label, const char* key, bool wide = false) {
        auto* field = add_container(*active_field_host, wide ? "override-field override-field-wide" : "override-field");
        add_text(*field, label, "override-label");
        search_fields->push_back({normalize_search(std::string(label) + " " + key), key, field,
                                  active_search_section});
        if (active_search_section >= 0) {
            (*search_sections)[active_search_section].fields.push_back(field);
            (*search_sections)[active_search_section].keys.emplace_back(key);
        }
        return field;
    };
    auto add_override = [&](const char* label, const char* key) {
        auto* input = searchable_field(label, key)->addNew<Wt::WLineEdit>();
        input->addStyleClass("override-input");
        const auto found = selection.overrides.find(key);
        if (found != selection.overrides.end())
            input->setText(found->second);
        m_override_refreshers.emplace_back([input, key = std::string(key)](const PrintOverrides& overrides) {
            const auto refreshed = overrides.find(key);
            input->setText(refreshed == overrides.end() ? "" : refreshed->second);
        });
        reset_fields->emplace_back([input]() { input->setText(""); });
        return input;
    };
    auto add_textarea_override = [&](const char* label, const char* key) {
        auto* area = searchable_field(label, key, true)->addNew<Wt::WTextArea>();
        area->addStyleClass("override-textarea");
        area->setRows(6);
        area->setPlaceholderText("Leave blank to use the selected profile");
        const auto found = selection.overrides.find(key);
        if (found != selection.overrides.end())
            area->setText(found->second);
        m_override_refreshers.emplace_back([area, key = std::string(key)](const PrintOverrides& overrides) {
            const auto refreshed = overrides.find(key);
            area->setText(refreshed == overrides.end() ? "" : refreshed->second);
        });
        reset_fields->emplace_back([area]() { area->setText(""); });
        return area;
    };
    auto add_boolean_override = [&](const char* label, const char* key) {
        auto* combo = searchable_field(label, key)->addNew<Wt::WComboBox>();
        combo->addStyleClass("profile-combo");
        combo->addItem("Follow profile");
        combo->addItem("Enabled");
        combo->addItem("Disabled");
        const auto found = selection.overrides.find(key);
        combo->setCurrentIndex(found == selection.overrides.end()
                                   ? 0
                                   : (found->second == "true" || found->second == "1" ? 1 : 2));
        m_override_refreshers.emplace_back([combo, key = std::string(key)](const PrintOverrides& overrides) {
            const auto refreshed = overrides.find(key);
            combo->setCurrentIndex(refreshed == overrides.end()
                                       ? 0
                                       : (refreshed->second == "true" || refreshed->second == "1" ? 1 : 2));
        });
        reset_fields->emplace_back([combo]() { combo->setCurrentIndex(0); });
        return combo;
    };
    using Choice = std::pair<const char*, const char*>;
    auto add_choice_override = [&](const char* label, const char* key, const std::vector<Choice>& choices) {
        auto* combo = searchable_field(label, key)->addNew<Wt::WComboBox>();
        combo->addStyleClass("profile-combo");
        combo->addItem("Follow profile");
        for (const auto& choice : choices)
            combo->addItem(choice.second);
        const auto found = selection.overrides.find(key);
        int index = 0;
        if (found != selection.overrides.end()) {
            for (std::size_t choice_index = 0; choice_index < choices.size(); ++choice_index) {
                if (found->second == choices[choice_index].first) {
                    index = static_cast<int>(choice_index + 1);
                    break;
                }
            }
        }
        combo->setCurrentIndex(index);
        std::vector<std::pair<std::string, std::string>> retained_choices;
        retained_choices.reserve(choices.size());
        for (const auto& choice : choices)
            retained_choices.emplace_back(choice.first, choice.second);
        m_override_refreshers.emplace_back(
            [combo, key = std::string(key), choices = std::move(retained_choices)](const PrintOverrides& overrides) {
                const auto refreshed = overrides.find(key);
                int refreshed_index = 0;
                if (refreshed != overrides.end()) {
                    for (std::size_t choice_index = 0; choice_index < choices.size(); ++choice_index) {
                        if (refreshed->second == choices[choice_index].first) {
                            refreshed_index = static_cast<int>(choice_index + 1);
                            break;
                        }
                    }
                }
                combo->setCurrentIndex(refreshed_index);
            });
        reset_fields->emplace_back([combo]() { combo->setCurrentIndex(0); });
        return combo;
    };
    auto* layer_height = m_layer_height_input = add_override("Layer height (mm)", "layer_height");
    auto* initial_layer_height = m_initial_layer_height_input =
        add_override("First layer height (mm)", "initial_layer_print_height");
    auto* wall_loops = m_wall_loops_input = add_override("Wall loops", "wall_loops");
    auto* infill_density = m_infill_density_input =
        add_override("Infill density (0.25 or 25%)", "sparse_infill_density");
    auto* top_shell_layers = add_override("Top shell layers", "top_shell_layers");
    auto* bottom_shell_layers = add_override("Bottom shell layers", "bottom_shell_layers");
    begin_override_section("Shells and surfaces");
    auto* top_shell_thickness = add_override("Top shell thickness (mm)", "top_shell_thickness");
    auto* bottom_shell_thickness = add_override("Bottom shell thickness (mm)", "bottom_shell_thickness");
    static constexpr std::array<const char*, 4> shell_thickness_modes{
        "none", "ensure_critical_only", "ensure_moderate", "ensure_all",
    };
    auto* ensure_vertical_shell_thickness =
        add_choice_override("Ensure vertical shell thickness", "ensure_vertical_shell_thickness",
                            {{"none", "None"}, {"ensure_critical_only", "Critical only"},
                             {"ensure_moderate", "Moderate"}, {"ensure_all", "All"}});
    static constexpr std::array<const char*, 10> surface_patterns{
        "monotonic", "monotonicline", "rectilinear", "alignedrectilinear", "concentric", "contourconcentric",
        "spiralinset", "hilbertcurve", "archimedeanchords", "octagramspiral",
    };
    static constexpr std::array<const char*, 10> surface_pattern_labels{
        "Monotonic", "Monotonic line", "Rectilinear", "Aligned Rectilinear", "Concentric",
        "Contour Concentric", "Spiral Inset", "Hilbert Curve", "Archimedean Chords", "Octagram Spiral",
    };
    std::vector<Choice> surface_pattern_choices;
    for (std::size_t index = 0; index < surface_patterns.size(); ++index)
        surface_pattern_choices.emplace_back(surface_patterns[index], surface_pattern_labels[index]);
    auto* top_surface_pattern =
        add_choice_override("Top surface pattern", "top_surface_pattern", surface_pattern_choices);
    auto* top_surface_density = add_override("Top surface density (%)", "top_surface_density");
    auto* bottom_surface_pattern =
        add_choice_override("Bottom surface pattern", "bottom_surface_pattern", surface_pattern_choices);
    auto* bottom_surface_density = add_override("Bottom surface density (%)", "bottom_surface_density");
    auto* internal_solid_infill_pattern =
        add_choice_override("Internal solid infill pattern", "internal_solid_infill_pattern", surface_pattern_choices);
    auto* bridge_angle = add_override("External bridge angle (degrees)", "bridge_angle");
    auto* top_layer_direction = add_override("Top layer direction (degrees)", "top_layer_direction");
    auto* bottom_layer_direction = add_override("Bottom layer direction (degrees)", "bottom_layer_direction");
    auto* fill_multiline = add_override("Infill multiline count", "fill_multiline");
    static constexpr std::array<const char*, 3> infill_strategies{"default", "crossing", "non_crossing"};
    auto* sparse_infill_strategy =
        add_choice_override("Sparse infill strategy", "sparse_infill_strategy",
                            {{"default", "Default"},
                             {"crossing", "Crossing"},
                             {"non_crossing", "Non-crossing"}});
    auto* sparse_infill_smooth_factor =
        add_override("Sparse infill smooth factor (%)", "sparse_infill_smooth_factor");
    auto* infill_combination = add_boolean_override("Combine sparse infill layers", "infill_combination");
    auto* infill_shift_step = add_override("Infill shift step (mm)", "infill_shift_step");
    auto* infill_combination_max_layer_height =
        add_override("Combined infill maximum layer height (mm or %)", "infill_combination_max_layer_height");
    auto* infill_anchor = add_override("Sparse infill anchor length (mm or %)", "infill_anchor");
    auto* infill_anchor_max =
        add_override("Maximum sparse infill anchor length (mm or %)", "infill_anchor_max");
    auto* infill_wall_overlap = add_override("Infill/wall overlap (%)", "infill_wall_overlap");
    auto* top_bottom_infill_wall_overlap =
        add_override("Top/bottom infill/wall overlap (%)", "top_bottom_infill_wall_overlap");
    begin_override_section("Support");
    auto* support_threshold_angle = add_override("Support threshold angle", "support_threshold_angle");
    static constexpr std::array<const char*, 4> support_types{
        "normal(auto)", "tree(auto)", "normal(manual)", "tree(manual)",
    };
    auto* support_type = add_choice_override("Support type", "support_type",
                                              {{"normal(auto)", "Normal (auto)"},
                                               {"tree(auto)", "Tree (auto)"},
                                               {"normal(manual)", "Normal (manual)"},
                                               {"tree(manual)", "Tree (manual)"}});
    static constexpr std::array<const char*, 7> support_styles{
        "default", "grid", "snug", "organic", "tree_slim", "tree_strong", "tree_hybrid",
    };
    auto* support_style = add_choice_override("Support style", "support_style",
                                               {{"default", "Default (Grid/Organic)"},
                                                {"grid", "Grid"},
                                                {"snug", "Snug"},
                                                {"organic", "Organic"},
                                                {"tree_slim", "Tree Slim"},
                                                {"tree_strong", "Tree Strong"},
                                                {"tree_hybrid", "Tree Hybrid"}});
    auto* support_on_build_plate_only =
        add_boolean_override("Support on build plate only", "support_on_build_plate_only");
    auto* support_critical_regions_only =
        add_boolean_override("Support critical regions only", "support_critical_regions_only");
    auto* support_remove_small_overhang =
        add_boolean_override("Ignore small overhangs", "support_remove_small_overhang");
    auto* support_interface_loop_pattern =
        add_boolean_override("Loop pattern interface", "support_interface_loop_pattern");
    auto* support_object_xy_distance =
        add_override("Support/object XY distance (mm)", "support_object_xy_distance");
    auto* support_top_z_distance = add_override("Support top Z distance (mm)", "support_top_z_distance");
    auto* support_bottom_z_distance = add_override("Support bottom Z distance (mm)", "support_bottom_z_distance");
    auto* support_interface_top_layers =
        add_override("Top support interface layers", "support_interface_top_layers");
    auto* support_interface_bottom_layers =
        add_override("Bottom support interface layers", "support_interface_bottom_layers");
    auto* support_interface_spacing =
        add_override("Top support interface spacing (mm)", "support_interface_spacing");
    auto* support_bottom_interface_spacing =
        add_override("Bottom support interface spacing (mm)", "support_bottom_interface_spacing");
    static constexpr std::array<const char*, 6> support_base_patterns{
        "default", "rectilinear", "rectilinear-grid", "honeycomb", "lightning", "hollow",
    };
    auto* support_base_pattern = add_choice_override("Support base pattern", "support_base_pattern",
                                                      {{"default", "Default"},
                                                       {"rectilinear", "Rectilinear"},
                                                       {"rectilinear-grid", "Rectilinear grid"},
                                                       {"honeycomb", "Honeycomb"},
                                                       {"lightning", "Lightning"},
                                                       {"hollow", "Hollow"}});
    static constexpr std::array<const char*, 6> support_interface_patterns{
        "auto", "rectilinear", "concentric", "spiralinset", "rectilinear_interlaced", "grid",
    };
    auto* support_interface_pattern =
        add_choice_override("Support interface pattern", "support_interface_pattern",
                            {{"auto", "Default"},
                             {"rectilinear", "Rectilinear"},
                             {"concentric", "Concentric"},
                             {"spiralinset", "Spiral Inset"},
                             {"rectilinear_interlaced", "Rectilinear Interlaced"},
                             {"grid", "Grid"}});
    auto* support_expansion = add_override("Normal support expansion (mm)", "support_expansion");
    begin_override_section("Lines and walls");
    auto* line_width = add_override("Default line width (mm or %)", "line_width");
    auto* initial_layer_line_width =
        add_override("First-layer line width (mm or %)", "initial_layer_line_width");
    auto* outer_wall_line_width = add_override("Outer-wall line width (mm or %)", "outer_wall_line_width");
    auto* inner_wall_line_width = add_override("Inner-wall line width (mm or %)", "inner_wall_line_width");
    auto* sparse_infill_line_width =
        add_override("Sparse-infill line width (mm or %)", "sparse_infill_line_width");
    auto* internal_solid_infill_line_width =
        add_override("Internal solid-infill line width (mm or %)", "internal_solid_infill_line_width");
    auto* top_surface_line_width = add_override("Top-surface line width (mm or %)", "top_surface_line_width");
    auto* support_line_width = add_override("Support line width (mm or %)", "support_line_width");
    static constexpr std::array<const char*, 2> wall_generators{"classic", "arachne"};
    auto* wall_generator = add_choice_override("Wall generator", "wall_generator",
                                                {{"classic", "Classic"}, {"arachne", "Arachne"}});
    auto* wall_distribution_count = add_override("Wall distribution count", "wall_distribution_count");
    static constexpr std::array<const char*, 3> wall_sequences{
        "inner wall/outer wall", "outer wall/inner wall", "inner-outer-inner wall",
    };
    auto* wall_sequence = add_choice_override("Wall printing order", "wall_sequence",
                                               {{"inner wall/outer wall", "Inner/Outer"},
                                                {"outer wall/inner wall", "Outer/Inner"},
                                                {"inner-outer-inner wall", "Inner/Outer/Inner"}});
    static constexpr std::array<const char*, 2> wall_directions{"ccw", "cw"};
    auto* wall_direction = add_choice_override("Wall loop direction", "wall_direction",
                                                {{"ccw", "Counter clockwise"}, {"cw", "Clockwise"}});
    auto* precise_outer_wall = add_boolean_override("Precise wall", "precise_outer_wall");
    auto* is_infill_first = add_boolean_override("Print infill before walls", "is_infill_first");
    auto* first_layer_infill_first =
        add_boolean_override("Print infill before walls on first layer", "first_layer_infill_first");
    auto* detect_overhang_wall =
        add_boolean_override("Detect overhang walls", "detect_overhang_wall");
    auto* spiral_mode = add_boolean_override("Spiral vase", "spiral_mode");
    auto* spiral_mode_smooth = add_boolean_override("Smooth spiral", "spiral_mode_smooth");
    auto* elefant_foot_compensation =
        add_override("Elephant foot compensation (mm)", "elefant_foot_compensation");
    auto* elefant_foot_compensation_layers =
        add_override("Elephant foot compensation layers", "elefant_foot_compensation_layers");
    auto* detect_thin_wall = add_boolean_override("Detect thin walls", "detect_thin_wall");
    auto* only_one_wall_first_layer =
        add_boolean_override("Only one wall on first layer", "only_one_wall_first_layer");
    auto* only_one_wall_top = add_boolean_override("Only one wall on top surfaces", "only_one_wall_top");
    auto* only_one_wall_bottom =
        add_boolean_override("Only one wall on bottom surfaces", "only_one_wall_bottom");
    auto* reduce_crossing_wall = add_boolean_override("Avoid crossing walls", "reduce_crossing_wall");
    auto* max_travel_detour_distance =
        add_override("Maximum wall-crossing detour (mm or %)", "max_travel_detour_distance");
    auto* infill_direction = add_override("Sparse infill direction (degrees)", "infill_direction");
    auto* solid_infill_direction = add_override("Solid infill direction (degrees)", "solid_infill_direction");
    static constexpr std::array<const char*, 26> sparse_patterns{
        "rectilinear", "alignedrectilinear", "zigzag", "crosszag", "lockedzag", "line", "grid",
        "triangles", "tri-hexagon", "cubic", "adaptivecubic", "quartercubic", "supportcubic", "lightning",
        "honeycomb", "3dhoneycomb", "lateral-honeycomb", "lateral-lattice", "crosshatch", "gyroid", "tpmsd",
        "tpmsfk", "concentric", "hilbertcurve", "archimedeanchords", "octagramspiral",
    };
    static constexpr std::array<const char*, 26> sparse_pattern_labels{
        "Rectilinear", "Aligned Rectilinear", "Zig Zag", "Cross Zag", "Locked Zag", "Line", "Grid",
        "Triangles", "Tri-hexagon", "Cubic", "Adaptive Cubic", "Quarter Cubic", "Support Cubic", "Lightning",
        "Honeycomb", "3D Honeycomb", "Lateral Honeycomb", "Lateral Lattice", "Cross Hatch", "Gyroid", "TPMS-D",
        "TPMS-FK", "Concentric", "Hilbert Curve", "Archimedean Chords", "Octagram Spiral",
    };
    std::vector<Choice> sparse_pattern_choices;
    for (std::size_t index = 0; index < sparse_patterns.size(); ++index)
        sparse_pattern_choices.emplace_back(sparse_patterns[index], sparse_pattern_labels[index]);
    auto* sparse_infill_pattern =
        add_choice_override("Sparse infill pattern", "sparse_infill_pattern", sparse_pattern_choices);
    begin_override_section("Ironing");
    static constexpr std::array<const char*, 4> ironing_types{"no ironing", "top", "topmost", "solid"};
    auto* ironing_type = add_choice_override("Ironing type", "ironing_type",
                                              {{"no ironing", "No ironing"},
                                               {"top", "All top surfaces"},
                                               {"topmost", "Topmost surface only"},
                                               {"solid", "All solid layers"}});
    static constexpr std::array<const char*, 2> ironing_patterns{"rectilinear", "concentric"};
    auto* ironing_pattern = add_choice_override("Ironing pattern", "ironing_pattern",
                                                 {{"rectilinear", "Rectilinear"}, {"concentric", "Concentric"}});
    auto* ironing_flow = add_override("Ironing flow (%)", "ironing_flow");
    auto* ironing_spacing = add_override("Ironing line spacing (mm)", "ironing_spacing");
    auto* ironing_inset = add_override("Ironing inset (mm)", "ironing_inset");
    auto* ironing_speed = add_override("Ironing speed (mm/s)", "ironing_speed");
    auto* ironing_angle = add_override("Ironing angle offset (degrees)", "ironing_angle");
    auto* ironing_angle_fixed = add_boolean_override("Fixed ironing angle", "ironing_angle_fixed");
    auto* ironing_expansion = add_override("Ironing expansion (mm)", "ironing_expansion");
    begin_override_section("Seams and scarf joints");
    static constexpr std::array<const char*, 5> seam_positions{
        "nearest", "aligned", "aligned_back", "back", "random",
    };
    auto* seam_position = add_choice_override("Seam position", "seam_position",
                                                {{"nearest", "Nearest"},
                                                 {"aligned", "Aligned"},
                                                 {"aligned_back", "Aligned back"},
                                                 {"back", "Back"},
                                                 {"random", "Random"}});
    auto* staggered_inner_seams =
        add_boolean_override("Staggered inner seams", "staggered_inner_seams");
    auto* seam_gap = add_override("Seam gap (mm or %)", "seam_gap");
    static constexpr std::array<const char*, 3> scarf_types{"none", "external", "all"};
    auto* seam_slope_type = add_choice_override("Scarf joint type", "seam_slope_type",
                                                 {{"none", "None"},
                                                  {"external", "Contour"},
                                                  {"all", "Contour and hole"}});
    auto* seam_slope_conditional =
        add_boolean_override("Conditional scarf joint", "seam_slope_conditional");
    auto* scarf_angle_threshold =
        add_override("Conditional scarf angle threshold", "scarf_angle_threshold");
    auto* scarf_overhang_threshold =
        add_override("Conditional scarf overhang threshold (%)", "scarf_overhang_threshold");
    auto* scarf_joint_speed = add_override("Scarf joint speed (mm/s or %)", "scarf_joint_speed");
    auto* scarf_joint_flow_ratio = add_override("Scarf joint flow ratio", "scarf_joint_flow_ratio");
    auto* seam_slope_start_height =
        add_override("Scarf start height (mm or %)", "seam_slope_start_height");
    auto* role_based_wipe_speed =
        add_boolean_override("Role-based wipe speed", "role_based_wipe_speed");
    auto* wipe_on_loops = add_boolean_override("Wipe on loops", "wipe_on_loops");
    begin_override_section("Speeds");
    auto* initial_layer_speed = add_override("First-layer speed", "initial_layer_speed");
    auto* initial_layer_infill_speed = add_override("First-layer infill speed", "initial_layer_infill_speed");
    auto* initial_layer_travel_speed =
        add_override("First-layer travel speed (mm/s or %)", "initial_layer_travel_speed");
    auto* outer_wall_speed = add_override("Outer wall speed", "outer_wall_speed");
    auto* inner_wall_speed = add_override("Inner wall speed", "inner_wall_speed");
    auto* small_perimeter_speed = add_override("Small perimeter speed (mm/s or %)", "small_perimeter_speed");
    auto* sparse_infill_speed = add_override("Sparse infill speed", "sparse_infill_speed");
    auto* internal_solid_infill_speed =
        add_override("Internal solid infill speed", "internal_solid_infill_speed");
    auto* top_surface_speed = add_override("Top surface speed", "top_surface_speed");
    auto* enable_overhang_speed = add_boolean_override("Slow down for overhangs", "enable_overhang_speed");
    auto* slowdown_for_curled_perimeters =
        add_boolean_override("Slow down for curled perimeters", "slowdown_for_curled_perimeters");
    auto* allow_overhang_speedup =
        add_boolean_override("Allow overhang speeds above wall speed", "allow_overhang_speedup");
    auto* overhang_0_4_speed =
        add_override("Overhang 0-10% speed (mm/s or %)", "overhang_0_4_speed");
    auto* overhang_1_4_speed =
        add_override("Overhang 10-25% speed (mm/s or %)", "overhang_1_4_speed");
    auto* overhang_2_4_speed =
        add_override("Overhang 25-50% speed (mm/s or %)", "overhang_2_4_speed");
    auto* overhang_3_4_speed =
        add_override("Overhang 50-75% speed (mm/s or %)", "overhang_3_4_speed");
    auto* overhang_4_4_speed =
        add_override("Overhang 75-87% speed (mm/s or %)", "overhang_4_4_speed");
    auto* overhang_totally_speed =
        add_override("Fully overhanging wall speed (mm/s or %)", "overhang_totally_speed");
    auto* internal_bridge_speed = add_override("Internal bridge speed (mm/s or %)", "internal_bridge_speed");
    auto* bridge_speed = add_override("External bridge speed", "bridge_speed");
    auto* wave_bridge_speed = add_override("Wave bridge speed (mm/s or %)", "wave_bridge_speed");
    auto* gap_infill_speed = add_override("Gap infill speed", "gap_infill_speed");
    auto* support_speed = add_override("Support speed", "support_speed");
    auto* support_interface_speed = add_override("Support interface speed", "support_interface_speed");
    auto* small_support_perimeter_speed =
        add_override("Small support perimeter speed (mm/s or %)", "small_support_perimeter_speed");
    auto* travel_speed = add_override("Travel speed", "travel_speed");
    begin_override_section("Print order");
    static constexpr std::array<const char*, 2> print_sequences{"by layer", "by object"};
    auto* print_sequence = add_choice_override("Print sequence", "print_sequence",
                                                {{"by layer", "By layer"}, {"by object", "By object"}});
    static constexpr std::array<const char*, 4> print_orders{"default", "as_obj_list", "best_of", "snake"};
    auto* print_order = add_choice_override("Intra-layer object order", "print_order",
                                             {{"default", "Default"},
                                              {"as_obj_list", "As object list"},
                                              {"best_of", "Best of all (shortest path)"},
                                              {"snake", "Snake"}});
    begin_override_section("Acceleration");
    auto* default_acceleration = add_override("Default acceleration (mm/s2)", "default_acceleration");
    auto* travel_acceleration = add_override("Travel acceleration (mm/s2)", "travel_acceleration");
    auto* initial_layer_travel_acceleration =
        add_override("First-layer travel acceleration (mm/s2 or %)", "initial_layer_travel_acceleration");
    auto* bridge_acceleration = add_override("Bridge acceleration (mm/s2 or %)", "bridge_acceleration");
    auto* top_surface_acceleration = add_override("Top-surface acceleration (mm/s2)", "top_surface_acceleration");
    auto* outer_wall_acceleration = add_override("Outer-wall acceleration (mm/s2)", "outer_wall_acceleration");
    auto* inner_wall_acceleration = add_override("Inner-wall acceleration (mm/s2)", "inner_wall_acceleration");
    auto* sparse_infill_acceleration =
        add_override("Sparse-infill acceleration (mm/s2 or %)", "sparse_infill_acceleration");
    auto* internal_solid_infill_acceleration =
        add_override("Internal solid-infill acceleration (mm/s2 or %)", "internal_solid_infill_acceleration");
    auto* initial_layer_acceleration =
        add_override("First-layer acceleration (mm/s2)", "initial_layer_acceleration");
    auto* accel_to_decel_enable =
        add_boolean_override("Enable acceleration-to-deceleration conversion", "accel_to_decel_enable");
    auto* accel_to_decel_factor =
        add_override("Acceleration-to-deceleration factor (%)", "accel_to_decel_factor");
    begin_override_section("Jerk");
    auto* default_jerk = add_override("Default jerk (mm/s)", "default_jerk");
    auto* default_junction_deviation = add_override("Junction deviation (mm)", "default_junction_deviation");
    auto* outer_wall_jerk = add_override("Outer-wall jerk (mm/s)", "outer_wall_jerk");
    auto* inner_wall_jerk = add_override("Inner-wall jerk (mm/s)", "inner_wall_jerk");
    auto* top_surface_jerk = add_override("Top-surface jerk (mm/s)", "top_surface_jerk");
    auto* infill_jerk = add_override("Infill jerk (mm/s)", "infill_jerk");
    auto* initial_layer_jerk = add_override("First-layer jerk (mm/s)", "initial_layer_jerk");
    auto* travel_jerk = add_override("Travel jerk (mm/s)", "travel_jerk");
    auto* initial_layer_travel_jerk =
        add_override("First-layer travel jerk (mm/s or %)", "initial_layer_travel_jerk");
    begin_override_section("Temperatures");
    auto* nozzle_temperature = add_override("Nozzle temperature", "nozzle_temperature");
    auto* nozzle_temperature_initial = add_override("First-layer nozzle temperature", "nozzle_temperature_initial_layer");
    auto* supertack_plate_temp = add_override("Supertack plate temperature", "supertack_plate_temp");
    auto* supertack_plate_temp_initial =
        add_override("First-layer Supertack plate temperature", "supertack_plate_temp_initial_layer");
    auto* cool_plate_temp = add_override("Cool plate temperature", "cool_plate_temp");
    auto* cool_plate_temp_initial =
        add_override("First-layer cool plate temperature", "cool_plate_temp_initial_layer");
    auto* textured_cool_plate_temp =
        add_override("Textured cool plate temperature", "textured_cool_plate_temp");
    auto* textured_cool_plate_temp_initial =
        add_override("First-layer textured cool plate temperature", "textured_cool_plate_temp_initial_layer");
    auto* eng_plate_temp = add_override("Engineering plate temperature", "eng_plate_temp");
    auto* eng_plate_temp_initial =
        add_override("First-layer engineering plate temperature", "eng_plate_temp_initial_layer");
    auto* hot_plate_temp = add_override("High-temperature plate temperature", "hot_plate_temp");
    auto* hot_plate_temp_initial =
        add_override("First-layer high-temperature plate temperature", "hot_plate_temp_initial_layer");
    auto* textured_plate_temp = add_override("Textured plate temperature", "textured_plate_temp");
    auto* textured_plate_temp_initial =
        add_override("First-layer textured plate temperature", "textured_plate_temp_initial_layer");
    auto* chamber_temperature = add_override("Chamber temperature", "chamber_temperature");
    auto* chamber_minimal_temperature =
        add_override("Minimum chamber temperature", "chamber_minimal_temperature");
    begin_override_section("Flow ratios");
    auto* filament_flow_ratio = add_override("Filament flow ratio", "filament_flow_ratio");
    auto* print_flow_ratio = add_override("Object flow ratio", "print_flow_ratio");
    auto* set_other_flow_ratios =
        add_boolean_override("Enable role-specific flow ratios", "set_other_flow_ratios");
    auto* first_layer_flow_ratio = add_override("First-layer flow ratio", "first_layer_flow_ratio");
    auto* outer_wall_flow_ratio = add_override("Outer-wall flow ratio", "outer_wall_flow_ratio");
    auto* inner_wall_flow_ratio = add_override("Inner-wall flow ratio", "inner_wall_flow_ratio");
    auto* overhang_flow_ratio = add_override("Overhang flow ratio", "overhang_flow_ratio");
    auto* sparse_infill_flow_ratio = add_override("Sparse-infill flow ratio", "sparse_infill_flow_ratio");
    auto* internal_solid_infill_flow_ratio =
        add_override("Internal solid-infill flow ratio", "internal_solid_infill_flow_ratio");
    auto* top_solid_infill_flow_ratio =
        add_override("Top-surface flow ratio", "top_solid_infill_flow_ratio");
    auto* bottom_solid_infill_flow_ratio =
        add_override("Bottom-surface flow ratio", "bottom_solid_infill_flow_ratio");
    auto* gap_fill_flow_ratio = add_override("Gap-fill flow ratio", "gap_fill_flow_ratio");
    auto* support_flow_ratio = add_override("Support flow ratio", "support_flow_ratio");
    auto* support_interface_flow_ratio =
        add_override("Support interface flow ratio", "support_interface_flow_ratio");
    auto* bridge_flow = add_override("Bridge flow ratio", "bridge_flow");
    auto* internal_bridge_flow = add_override("Internal bridge flow ratio", "internal_bridge_flow");
    auto* max_volumetric_speed = add_override("Max volumetric speed (mm3/s)", "filament_max_volumetric_speed");
    begin_override_section("Bridge geometry");
    auto* internal_bridge_angle = add_override("Internal bridge angle (degrees)", "internal_bridge_angle");
    auto* relative_bridge_angle =
        add_boolean_override("Add bridge angle to automatic direction", "relative_bridge_angle");
    auto* bridge_density = add_override("External bridge density (%)", "bridge_density");
    auto* internal_bridge_density = add_override("Internal bridge density (%)", "internal_bridge_density");
    auto* bridge_line_width = add_override("Bridge line width (mm or %)", "bridge_line_width");
    auto* thick_bridges = add_boolean_override("Thick external bridges", "thick_bridges");
    auto* thick_internal_bridges = add_boolean_override("Thick internal bridges", "thick_internal_bridges");
    static constexpr std::array<const char*, 4> extra_bridge_layers{
        "disabled", "external_bridge_only", "internal_bridge_only", "apply_to_all",
    };
    auto* enable_extra_bridge_layer =
        add_choice_override("Extra bridge layers", "enable_extra_bridge_layer",
                            {{"disabled", "Disabled"},
                             {"external_bridge_only", "External bridge only"},
                             {"internal_bridge_only", "Internal bridge only"},
                             {"apply_to_all", "Apply to all"}});
    static constexpr std::array<const char*, 3> internal_bridge_filters{"disabled", "limited", "nofilter"};
    auto* dont_filter_internal_bridges =
        add_choice_override("Small internal bridge filtering", "dont_filter_internal_bridges",
                            {{"disabled", "Filter"},
                             {"limited", "Limited filtering"},
                             {"nofilter", "No filtering"}});
    auto* bridge_no_support = add_boolean_override("Do not support bridges", "bridge_no_support");
    auto* max_bridge_length = add_override("Maximum unsupported bridge length (mm)", "max_bridge_length");
    begin_override_section("Cooling");
    auto* fan_min_speed = add_override("Minimum fan speed (%)", "fan_min_speed");
    auto* fan_max_speed = add_override("Maximum fan speed (%)", "fan_max_speed");
    auto* close_fan_layers = add_override("Disable fan for first layers", "close_fan_the_first_x_layers");
    auto* full_fan_speed_layer = add_override("Full fan speed at layer", "full_fan_speed_layer");
    auto* slow_down_layer_time = add_override("Slow-down layer time (s)", "slow_down_layer_time");
    auto* slow_down_for_layer_cooling =
        add_boolean_override("Slow down for better layer cooling", "slow_down_for_layer_cooling");
    auto* fan_cooling_layer_time =
        add_override("Minimum fan-speed layer time (s)", "fan_cooling_layer_time");
    auto* slow_down_layers = add_override("Slow layers at start", "slow_down_layers");
    auto* slow_down_min_speed = add_override("Minimum print speed (mm/s)", "slow_down_min_speed");
    auto* reduce_fan_stop_start_freq =
        add_boolean_override("Keep fan always on", "reduce_fan_stop_start_freq");
    auto* dont_slow_down_outer_wall =
        add_boolean_override("Do not slow down outer walls", "dont_slow_down_outer_wall");
    auto* overhang_fan_speed = add_override("Overhang fan speed (%)", "overhang_fan_speed");
    auto* initial_layer_fan_speed = add_override("First-layer fan speed (%)", "initial_layer_fan_speed");
    auto* support_material_interface_fan_speed =
        add_override("Support interface fan speed (%)", "support_material_interface_fan_speed");
    auto* internal_bridge_fan_speed =
        add_override("Internal bridge fan speed (%)", "internal_bridge_fan_speed");
    auto* ironing_fan_speed = add_override("Ironing fan speed (%)", "ironing_fan_speed");
    auto* auxiliary_fan = add_boolean_override("Auxiliary part-cooling fan", "auxiliary_fan");
    auto* additional_cooling_fan_speed =
        add_override("Auxiliary fan speed (%)", "additional_cooling_fan_speed");
    auto* fan_speedup_time = add_override("Fan speed-up time (s)", "fan_speedup_time");
    auto* fan_speedup_overhangs =
        add_boolean_override("Only speed up fan for overhangs", "fan_speedup_overhangs");
    auto* fan_kickstart = add_override("Fan kick-start time (s)", "fan_kickstart");
    begin_override_section("Retraction");
    auto* retraction_length = add_override("Retraction length (mm)", "retraction_length");
    auto* retraction_speed = add_override("Retraction speed (mm/s)", "retraction_speed");
    auto* retract_when_changing_layer =
        add_boolean_override("Retract on layer change", "retract_when_changing_layer");
    auto* z_hop = add_override("Z-hop height (mm)", "z_hop");
    static constexpr std::array<const char*, 4> z_hop_types{
        "Auto Lift", "Normal Lift", "Slope Lift", "Spiral Lift",
    };
    auto* z_hop_type =
        add_choice_override("Z-hop type", "z_hop_types",
                            {{"Auto Lift", "Auto"},
                             {"Normal Lift", "Normal"},
                             {"Slope Lift", "Slope"},
                             {"Spiral Lift", "Spiral"}});
    auto* retract_lift_above = add_override("Z-hop lower boundary (mm)", "retract_lift_above");
    auto* retract_lift_below = add_override("Z-hop upper boundary (mm)", "retract_lift_below");
    auto* wipe = add_boolean_override("Wipe while retracting", "wipe");
    auto* wipe_distance = add_override("Wipe distance (mm)", "wipe_distance");
    auto* wipe_speed = add_override("Wipe speed (mm/s or %)", "wipe_speed");
    auto* retract_restart_extra = add_override("Extra length on restart (mm)", "retract_restart_extra");
    auto* support = m_support_combo = add_boolean_override("Support", "enable_support");
    begin_override_section("Skirt and brim");
    auto* brim_width = add_override("Brim width (mm)", "brim_width");
    auto* brim_type = searchable_field("Brim type", "brim_type")->addNew<Wt::WComboBox>();
    brim_type->addStyleClass("profile-combo");
    for (const char* label : {"Follow profile", "Auto brim", "Mouse ear", "Painted", "Outer only", "Inner only",
                              "Outer and inner", "No brim"})
        brim_type->addItem(label);
    static constexpr std::array<const char*, 7> brim_values{
        "auto_brim", "brim_ears", "painted", "outer_only", "inner_only", "outer_and_inner", "no_brim",
    };
    const auto brim_found = selection.overrides.find("brim_type");
    const auto brim_selected = brim_found == selection.overrides.end()
                                   ? brim_values.end()
                                   : std::find(brim_values.begin(), brim_values.end(), brim_found->second);
    brim_type->setCurrentIndex(brim_selected == brim_values.end() ? 0
                                                                  : static_cast<int>(brim_selected - brim_values.begin()) + 1);
    m_override_refreshers.emplace_back([brim_type](const PrintOverrides& overrides) {
        const auto refreshed = overrides.find("brim_type");
        const auto selected = refreshed == overrides.end()
                                  ? brim_values.end()
                                  : std::find(brim_values.begin(), brim_values.end(), refreshed->second);
        brim_type->setCurrentIndex(selected == brim_values.end()
                                       ? 0
                                       : static_cast<int>(selected - brim_values.begin()) + 1);
    });
    reset_fields->emplace_back([brim_type]() { brim_type->setCurrentIndex(0); });
    auto* brim_object_gap = add_override("Brim/object gap (mm)", "brim_object_gap");
    auto* brim_flow_ratio = add_override("Brim flow ratio", "brim_flow_ratio");
    auto* brim_use_efc_outline =
        add_boolean_override("Brim follows compensated outline", "brim_use_efc_outline");
    auto* combine_brims = add_boolean_override("Combine brims", "combine_brims");
    auto* brim_ears = add_boolean_override("Brim ears", "brim_ears");
    auto* brim_ears_max_angle = add_override("Brim ear maximum angle (degrees)", "brim_ears_max_angle");
    auto* brim_ears_detection_length =
        add_override("Brim ear detection radius (mm)", "brim_ears_detection_length");
    auto* brim_ears_outer_only = add_boolean_override("Brim ears outer only", "brim_ears_outer_only");
    auto* skirt_loops = add_override("Skirt loops", "skirt_loops");
    auto* skirt_distance = add_override("Skirt distance (mm)", "skirt_distance");
    auto* skirt_height = add_override("Skirt height (layers)", "skirt_height");
    auto* skirt_speed = add_override("Skirt speed (mm/s)", "skirt_speed");
    auto* min_skirt_length = add_override("Minimum skirt length (mm)", "min_skirt_length");
    static constexpr std::array<const char*, 2> skirt_types{"combined", "perobject"};
    auto* skirt_type = add_choice_override("Skirt type", "skirt_type",
                                           {{"combined", "Combined"}, {"perobject", "Per object"}});
    static constexpr std::array<const char*, 2> draft_shield_types{"disabled", "enabled"};
    auto* draft_shield = add_choice_override("Draft shield", "draft_shield",
                                             {{"disabled", "Disabled"}, {"enabled", "Enabled"}});
    auto* single_loop_draft_shield =
        add_boolean_override("Single loop after first layer", "single_loop_draft_shield");
    begin_override_section("Geometry quality");
    auto* resolution = add_override("Slice resolution (mm)", "resolution");
    auto* slice_closing_radius = add_override("Slice gap closing radius (mm)", "slice_closing_radius");
    auto* xy_contour_compensation =
        add_override("XY contour compensation (mm)", "xy_contour_compensation");
    auto* xy_hole_compensation = add_override("XY hole compensation (mm)", "xy_hole_compensation");
    auto* hole_to_polyhole = add_boolean_override("Convert holes to polyholes", "hole_to_polyhole");
    auto* wall_transition_length = add_override("Wall transition length (%)", "wall_transition_length");
    auto* wall_transition_filter_deviation =
        add_override("Wall transition filter margin (%)", "wall_transition_filter_deviation");
    auto* wall_transition_angle = add_override("Wall transition angle (degrees)", "wall_transition_angle");
    static constexpr std::array<const char*, 3> arc_fitting_modes{"disabled", "enabled", "sparse_infill"};
    auto* enable_arc_fitting = add_choice_override("Arc fitting", "enable_arc_fitting",
                                                   {{"disabled", "Disabled"},
                                                    {"enabled", "Enabled"},
                                                    {"sparse_infill", "Sparse infill only"}});

    auto machine_collectors = std::make_shared<std::vector<std::function<void(PrintOverrideInput&)>>>();
    auto add_machine_number = [&](const char* label, const char* key, std::string PrintOverrideInput::*member) {
        auto* input = add_override(label, key);
        machine_collectors->emplace_back(
            [input, member](PrintOverrideInput& result) { result.*member = input->text().toUTF8(); });
    };
    auto add_machine_boolean = [&](const char* label, const char* key, std::string PrintOverrideInput::*member) {
        auto* combo = add_boolean_override(label, key);
        machine_collectors->emplace_back([combo, member](PrintOverrideInput& result) {
            result.*member = combo->currentIndex() == 0 ? ""
                              : combo->currentIndex() == 1 ? "1"
                                                           : "0";
        });
    };

    begin_override_section("Machine and firmware");
    add_machine_number("Nozzle diameter (mm; comma-separated per extruder)", "nozzle_diameter",
                       &PrintOverrideInput::nozzle_diameter);
    add_machine_number("Printable height (mm)", "printable_height", &PrintOverrideInput::printable_height);
    add_machine_number("Z offset (mm)", "z_offset", &PrintOverrideInput::z_offset);
    static constexpr std::array<const char*, 5> gcode_flavor_values{
        "marlin", "klipper", "reprapfirmware", "repetier", "marlin2",
    };
    auto* gcode_flavor = add_choice_override(
        "G-code flavor", "gcode_flavor",
        {{"marlin", "Marlin (legacy)"},
         {"klipper", "Klipper"},
         {"reprapfirmware", "RepRapFirmware"},
         {"repetier", "Repetier"},
         {"marlin2", "Marlin 2"}});
    machine_collectors->emplace_back([gcode_flavor](PrintOverrideInput& input) {
        input.gcode_flavor = gcode_flavor->currentIndex() == 0
                                 ? ""
                                 : gcode_flavor_values[static_cast<std::size_t>(gcode_flavor->currentIndex() - 1)];
    });
    add_machine_boolean("Use relative E distances", "use_relative_e_distances",
                        &PrintOverrideInput::use_relative_e_distances);
    add_machine_boolean("Use firmware retraction", "use_firmware_retraction",
                        &PrintOverrideInput::use_firmware_retraction);
    add_machine_boolean("Skip G-code config block", "gcode_skip_config_block",
                        &PrintOverrideInput::gcode_skip_config_block);

    begin_override_section("Machine motion limits");
    add_machine_number("Maximum X speed (mm/s; one or two comma-separated values)", "machine_max_speed_x",
                       &PrintOverrideInput::machine_max_speed_x);
    add_machine_number("Maximum Y speed (mm/s; one or two comma-separated values)", "machine_max_speed_y",
                       &PrintOverrideInput::machine_max_speed_y);
    add_machine_number("Maximum Z speed (mm/s; one or two comma-separated values)", "machine_max_speed_z",
                       &PrintOverrideInput::machine_max_speed_z);
    add_machine_number("Maximum E speed (mm/s; one or two comma-separated values)", "machine_max_speed_e",
                       &PrintOverrideInput::machine_max_speed_e);
    add_machine_number("Maximum X acceleration (mm/s2; one or two comma-separated values)",
                       "machine_max_acceleration_x",
                       &PrintOverrideInput::machine_max_acceleration_x);
    add_machine_number("Maximum Y acceleration (mm/s2; one or two comma-separated values)",
                       "machine_max_acceleration_y",
                       &PrintOverrideInput::machine_max_acceleration_y);
    add_machine_number("Maximum Z acceleration (mm/s2; one or two comma-separated values)",
                       "machine_max_acceleration_z",
                       &PrintOverrideInput::machine_max_acceleration_z);
    add_machine_number("Maximum E acceleration (mm/s2; one or two comma-separated values)",
                       "machine_max_acceleration_e",
                       &PrintOverrideInput::machine_max_acceleration_e);
    add_machine_number("Extruding acceleration limit (mm/s2; one or two comma-separated values)",
                       "machine_max_acceleration_extruding",
                       &PrintOverrideInput::machine_max_acceleration_extruding);
    add_machine_number("Retracting acceleration limit (mm/s2; one or two comma-separated values)",
                       "machine_max_acceleration_retracting",
                       &PrintOverrideInput::machine_max_acceleration_retracting);
    add_machine_number("Travel acceleration limit (mm/s2; one or two comma-separated values)",
                       "machine_max_acceleration_travel",
                       &PrintOverrideInput::machine_max_acceleration_travel);
    add_machine_number("Maximum X jerk (mm/s; one or two comma-separated values)", "machine_max_jerk_x",
                       &PrintOverrideInput::machine_max_jerk_x);
    add_machine_number("Maximum Y jerk (mm/s; one or two comma-separated values)", "machine_max_jerk_y",
                       &PrintOverrideInput::machine_max_jerk_y);
    add_machine_number("Maximum Z jerk (mm/s; one or two comma-separated values)", "machine_max_jerk_z",
                       &PrintOverrideInput::machine_max_jerk_z);
    add_machine_number("Maximum E jerk (mm/s; one or two comma-separated values)", "machine_max_jerk_e",
                       &PrintOverrideInput::machine_max_jerk_e);

    begin_override_section("Custom G-code");
    auto* machine_start_gcode = add_textarea_override("Machine start G-code", "machine_start_gcode");
    auto* machine_end_gcode = add_textarea_override("Machine end G-code", "machine_end_gcode");
    auto* printing_by_object_gcode =
        add_textarea_override("Between-object G-code", "printing_by_object_gcode");
    auto* change_filament_gcode =
        add_textarea_override("Filament-change G-code", "change_filament_gcode");
    auto* before_layer_change_gcode =
        add_textarea_override("Before-layer-change G-code", "before_layer_change_gcode");
    auto* layer_change_gcode = add_textarea_override("Layer-change G-code", "layer_change_gcode");
    auto* process_change_extrusion_role_gcode =
        add_textarea_override("Process extrusion-role-change G-code", "process_change_extrusion_role_gcode");
    auto* change_extrusion_role_gcode =
        add_textarea_override("Extrusion-role-change G-code", "change_extrusion_role_gcode");
    auto filter_overrides = [this, normalize_search, override_search, search_fields, search_sections,
                             active_override_tab, tab_buttons]() {
        const std::string query = normalize_search(override_search->text().toUTF8());
        const PrintOverrides overrides = m_settings.snapshot().overrides;
        const bool changed_only = m_changed_only_override_filter->isChecked();
        const bool filtering = !query.empty() || changed_only;
        for (const auto& [name, btn] : *tab_buttons) {
            const bool active = !filtering && name == *active_override_tab;
            btn->setStyleClass(active ? "button button-primary button-small override-tab-btn"
                                      : "button button-quiet button-small override-tab-btn");
        }
        std::vector<bool> section_has_match(search_sections->size(), false);
        for (const SearchField& search_field : *search_fields) {
            const bool query_matches = query.empty() || search_field.terms.find(query) != std::string::npos;
            const bool changed_matches = !changed_only || overrides.find(search_field.key) != overrides.end();
            const bool matches = query_matches && changed_matches;
            search_field.field->setHidden(!matches);
            if (matches && search_field.section >= 0)
                section_has_match[static_cast<std::size_t>(search_field.section)] = true;
        }
        for (std::size_t index = 0; index < search_sections->size(); ++index) {
            SearchSection& sec = (*search_sections)[index];
            const bool in_tab = filtering || sec.tab == *active_override_tab;
            const bool visible = in_tab && section_has_match[index];
            sec.wrapper->setHidden(!visible);
            std::size_t mod_count = 0;
            for (const std::string& k : sec.keys)
                if (overrides.find(k) != overrides.end())
                    ++mod_count;
            const bool open = filtering ? visible : sec.expanded;
            sec.body->setHidden(!open);
            std::string label = std::string(open ? "▾ " : "▸ ") + sec.title;
            if (mod_count > 0)
                label += "  (" + std::to_string(mod_count) + " modified)";
            sec.toggle->setText(label);
        }
    };
    for (const auto& [name, btn] : *tab_buttons) {
        btn->clicked().connect([active_override_tab, filter_overrides, name]() {
            *active_override_tab = name;
            filter_overrides();
        });
    }
    m_filter_overrides = filter_overrides;
    override_search->textInput().connect(filter_overrides);
    override_search->changed().connect(filter_overrides);
    m_changed_only_override_filter->changed().connect(filter_overrides);
    filter_overrides();
    reset_overrides->clicked().connect([this]() {
        ProfileSelection current = m_settings.snapshot();
        const bool native_drafts =
            m_native_settings_editor != nullptr && m_native_settings_editor->has_unsaved_changes();
        if (current.overrides.empty() && current.native_overrides.empty() && !native_drafts) {
            m_notify("This project already follows the selected profiles.", NoticeKind::information);
            return;
        }
        current.overrides.clear();
        current.native_overrides.clear();
        current.filament_overrides.clear();
        m_settings.commit(std::move(current));
        refresh_profile_controls();
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        m_notify("All manual and additional native overrides cleared for this project.", NoticeKind::success);
    });
    auto* settings_history = add_container(*overrides_card, "model-history settings-history");
    m_settings_undo_button = settings_history->addNew<Wt::WPushButton>("Undo settings");
    m_settings_undo_button->addStyleClass("button button-quiet model-history-button");
    m_settings_undo_button->clicked().connect([this]() {
        const std::string printer_before = m_settings.snapshot().printer;
        if (!m_settings.undo())
            return;
        refresh_profile_controls();
        if (m_settings.snapshot().printer != printer_before)
            start_model_preview();
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        m_notify("Setting change undone.", NoticeKind::information);
    });
    m_settings_redo_button = settings_history->addNew<Wt::WPushButton>("Redo settings");
    m_settings_redo_button->addStyleClass("button button-quiet model-history-button");
    m_settings_redo_button->clicked().connect([this]() {
        const std::string printer_before = m_settings.snapshot().printer;
        if (!m_settings.redo())
            return;
        refresh_profile_controls();
        if (m_settings.snapshot().printer != printer_before)
            start_model_preview();
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        m_notify("Setting change restored.", NoticeKind::information);
    });
    add_text(*overrides_card, "Named setting sets", "override-label");
    auto* set_name = overrides_card->addNew<Wt::WLineEdit>();
    set_name->addStyleClass("override-input");
    set_name->setPlaceholderText("Name the current validated overrides");
    m_saved_override_combo = overrides_card->addNew<Wt::WComboBox>();
    m_saved_override_combo->addStyleClass("profile-combo");
    auto* save_set = overrides_card->addNew<Wt::WPushButton>("Save current as set");
    save_set->addStyleClass("button button-secondary override-apply");
    auto* set_actions = add_container(*overrides_card, "device-actions");
    auto* apply_set = set_actions->addNew<Wt::WPushButton>("Apply saved set");
    apply_set->addStyleClass("button button-primary");
    auto* remove_set = set_actions->addNew<Wt::WPushButton>("Remove saved set");
    remove_set->addStyleClass("button button-secondary");
    save_set->clicked().connect([this, set_name]() {
        const std::string saved_name = m_settings.save_set(set_name->text().toUTF8());
        if (saved_name.empty()) {
            m_notify("Enter a non-empty setting-set name.", NoticeKind::error);
            return;
        }
        refresh_saved_override_sets();
        const int index = m_saved_override_combo->findText(saved_name);
        if (index >= 0)
            m_saved_override_combo->setCurrentIndex(index);
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        m_notify("Current overrides saved as a named setting set.", NoticeKind::success);
    });
    apply_set->clicked().connect([this]() {
        ProfileSelection current = m_settings.snapshot();
        if (!m_settings.apply_set(m_saved_override_combo->currentText().toUTF8(), current)) {
            m_notify("Save and select a setting set first.", NoticeKind::error);
            return;
        }
        m_settings.commit(std::move(current));
        refresh_profile_controls();
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        m_notify("Saved setting set applied.", NoticeKind::success);
    });
    remove_set->clicked().connect([this]() {
        if (!m_settings.remove_set(m_saved_override_combo->currentText().toUTF8())) {
            m_notify("Select a saved setting set to remove.", NoticeKind::error);
            return;
        }
        refresh_saved_override_sets();
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        m_notify("Saved setting set removed.", NoticeKind::information);
    });

    add_text(*overrides_card, "Portable override files", "override-label");
    add_text(*overrides_card, "Download the current overrides or import a validated override set.", "muted-copy");
    auto* override_file_actions = add_container(*overrides_card, "device-actions");
    auto* download_overrides = override_file_actions->addNew<Wt::WPushButton>("Download current overrides");
    download_overrides->addStyleClass("button button-secondary");
    m_override_download_area = add_container(*overrides_card, "project-download");
    auto* import_upload = overrides_card->addNew<Wt::WFileUpload>();
    import_upload->addStyleClass("model-upload-input");
    import_upload->setFilters(".orca-web-overrides,.txt");
    auto* import_overrides = overrides_card->addNew<Wt::WPushButton>("Import override file");
    import_overrides->addStyleClass("button button-secondary override-apply");

    download_overrides->clicked().connect([this, set_name]() {
        ProfileSelection current = m_settings.snapshot();
        if (current.overrides.empty()) {
            m_notify("Apply print overrides before downloading a setting set.", NoticeKind::error);
            return;
        }
        const std::string contents = serialize_override_set(set_name->text().toUTF8(), current);
        if (contents.empty()) {
            m_notify("The current print overrides could not be exported.", NoticeKind::error);
            return;
        }
        const std::vector<unsigned char> bytes(contents.begin(), contents.end());
        m_override_download = std::make_shared<Wt::WMemoryResource>("text/plain; charset=utf-8", bytes);
        m_override_download->suggestFileName("orca-web-override-set.txt");
        m_override_download_area->clear();
        auto* download = m_override_download_area->addNew<Wt::WAnchor>(Wt::WLink(m_override_download),
                                                                        "Download override set");
        download->addStyleClass("button button-primary download-button");
        m_notify("The current print overrides are ready to download.", NoticeKind::success);
    });
    import_overrides->clicked().connect([import_upload, import_overrides]() {
        import_upload->upload();
        import_overrides->disable();
    });
    import_upload->uploaded().connect([this, import_upload, import_overrides]() {
        import_overrides->enable();
        std::ifstream input(import_upload->spoolFileName(), std::ios::binary | std::ios::ate);
        if (!input) {
            m_notify("The override file could not be read.", NoticeKind::error);
            return;
        }
        const std::streamoff size = input.tellg();
        if (size <= 0 || size > 256 * 1024) {
            m_notify("The override file is empty or larger than 256 KiB.", NoticeKind::error);
            return;
        }
        input.seekg(0);
        const std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        ParsedOverrideSetFile parsed = parse_override_set_file(contents);
        if (!parsed.ok) {
            m_notify(parsed.error.c_str(), NoticeKind::error);
            return;
        }
        const std::string saved_name =
            m_settings.save_set(parsed.value.name, std::move(parsed.value.overrides));
        if (saved_name.empty()) {
            m_notify("The imported override set does not have a usable name.", NoticeKind::error);
            return;
        }
        refresh_saved_override_sets();
        const int index = m_saved_override_combo->findText(saved_name);
        if (index >= 0)
            m_saved_override_combo->setCurrentIndex(index);
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        m_notify("Override file imported. Apply the named set to use it.", NoticeKind::success);
    });
    import_upload->fileTooLarge().connect([this, import_overrides]() {
        import_overrides->enable();
        m_notify("The selected override file is larger than the server upload limit.", NoticeKind::error);
    });

    auto clear_override_fields = [this, reset_fields]() {
        for (const auto& reset : *reset_fields)
            reset();
        if (m_filter_overrides)
            m_filter_overrides();
        if (m_native_settings_editor)
            m_native_settings_editor->refresh();
        if (m_model_settings_editor)
            m_model_settings_editor->refresh();
        refresh_filament_controls();
    };

    apply->clicked().connect([this, filter_overrides, machine_collectors, layer_height, initial_layer_height,
                               wall_loops, infill_density,
                               top_shell_layers, bottom_shell_layers, support_threshold_angle, outer_wall_speed,
                               support_type, support_style, support_on_build_plate_only,
                               support_critical_regions_only, support_remove_small_overhang,
                               support_interface_loop_pattern, support_object_xy_distance,
                               support_top_z_distance, support_bottom_z_distance,
                               support_interface_top_layers, support_interface_bottom_layers,
                               support_interface_spacing, support_bottom_interface_spacing,
                               support_base_pattern, support_interface_pattern, support_expansion,
                               top_shell_thickness, bottom_shell_thickness, ensure_vertical_shell_thickness,
                               top_surface_pattern, top_surface_density, bottom_surface_pattern,
                               bottom_surface_density, internal_solid_infill_pattern, bridge_angle,
                               top_layer_direction, bottom_layer_direction, fill_multiline,
                               sparse_infill_strategy, sparse_infill_smooth_factor, infill_combination,
                               infill_shift_step, infill_combination_max_layer_height, infill_anchor,
                               infill_anchor_max, infill_wall_overlap, top_bottom_infill_wall_overlap,
                               line_width, initial_layer_line_width, outer_wall_line_width, inner_wall_line_width,
                               sparse_infill_line_width, internal_solid_infill_line_width,
                               top_surface_line_width, support_line_width, wall_generator,
                               wall_distribution_count, resolution, slice_closing_radius, xy_contour_compensation,
                               xy_hole_compensation, hole_to_polyhole, wall_transition_length,
                               wall_transition_filter_deviation, wall_transition_angle, enable_arc_fitting,
                               wall_sequence, wall_direction, precise_outer_wall,
                               is_infill_first, first_layer_infill_first, detect_overhang_wall, spiral_mode,
                               spiral_mode_smooth,
                               elefant_foot_compensation, elefant_foot_compensation_layers, detect_thin_wall,
                               only_one_wall_first_layer, only_one_wall_top, only_one_wall_bottom,
                               reduce_crossing_wall, max_travel_detour_distance,
                               infill_direction, solid_infill_direction, sparse_infill_pattern, ironing_type,
                               ironing_pattern, ironing_flow, ironing_spacing, ironing_inset, ironing_speed,
                               ironing_angle, ironing_angle_fixed, ironing_expansion,
                               seam_position, staggered_inner_seams, seam_gap, seam_slope_type,
                               seam_slope_conditional, scarf_angle_threshold, scarf_overhang_threshold,
                               scarf_joint_speed, scarf_joint_flow_ratio, seam_slope_start_height,
                               role_based_wipe_speed, wipe_on_loops,
                               initial_layer_speed, initial_layer_infill_speed, initial_layer_travel_speed,
                               inner_wall_speed, small_perimeter_speed, sparse_infill_speed,
                               internal_solid_infill_speed, top_surface_speed, enable_overhang_speed,
                               slowdown_for_curled_perimeters, allow_overhang_speedup, overhang_0_4_speed,
                               overhang_1_4_speed, overhang_2_4_speed, overhang_3_4_speed, overhang_4_4_speed,
                               overhang_totally_speed, internal_bridge_speed, bridge_speed, wave_bridge_speed,
                               gap_infill_speed, support_speed, support_interface_speed,
                               small_support_perimeter_speed, travel_speed, default_acceleration,
                               print_sequence, print_order,
                               travel_acceleration, initial_layer_travel_acceleration, bridge_acceleration,
                               top_surface_acceleration, outer_wall_acceleration, inner_wall_acceleration,
                               sparse_infill_acceleration, internal_solid_infill_acceleration,
                               initial_layer_acceleration, accel_to_decel_enable, accel_to_decel_factor,
                               default_jerk, default_junction_deviation, outer_wall_jerk, inner_wall_jerk,
                               top_surface_jerk, infill_jerk, initial_layer_jerk, travel_jerk,
                               initial_layer_travel_jerk, brim_width, brim_object_gap, brim_flow_ratio,
                               brim_use_efc_outline, combine_brims, brim_ears, brim_ears_max_angle,
                               brim_ears_detection_length, brim_ears_outer_only, skirt_loops, skirt_distance,
                               skirt_height, skirt_speed, min_skirt_length, skirt_type, draft_shield,
                               single_loop_draft_shield, nozzle_temperature,
                               nozzle_temperature_initial, supertack_plate_temp,
                               supertack_plate_temp_initial, cool_plate_temp, cool_plate_temp_initial,
                               textured_cool_plate_temp, textured_cool_plate_temp_initial, eng_plate_temp,
                               eng_plate_temp_initial, hot_plate_temp, hot_plate_temp_initial,
                               textured_plate_temp, textured_plate_temp_initial, chamber_temperature,
                               chamber_minimal_temperature, filament_flow_ratio,
                               print_flow_ratio, set_other_flow_ratios, first_layer_flow_ratio,
                               outer_wall_flow_ratio, inner_wall_flow_ratio, overhang_flow_ratio,
                               sparse_infill_flow_ratio, internal_solid_infill_flow_ratio,
                               top_solid_infill_flow_ratio, bottom_solid_infill_flow_ratio,
                               gap_fill_flow_ratio, support_flow_ratio, support_interface_flow_ratio,
                               bridge_flow, internal_bridge_flow, internal_bridge_angle,
                               relative_bridge_angle, bridge_density, internal_bridge_density,
                               bridge_line_width, thick_bridges, thick_internal_bridges,
                               enable_extra_bridge_layer, dont_filter_internal_bridges, bridge_no_support,
                               max_bridge_length,
                               max_volumetric_speed,
                               fan_min_speed, fan_max_speed, close_fan_layers, full_fan_speed_layer,
                               slow_down_layer_time, slow_down_for_layer_cooling, fan_cooling_layer_time,
                               slow_down_layers, slow_down_min_speed, reduce_fan_stop_start_freq,
                               dont_slow_down_outer_wall, overhang_fan_speed, initial_layer_fan_speed,
                               support_material_interface_fan_speed, internal_bridge_fan_speed,
                               ironing_fan_speed, auxiliary_fan, additional_cooling_fan_speed,
                               fan_speedup_time, fan_speedup_overhangs, fan_kickstart,
                               retraction_length, retraction_speed, retract_when_changing_layer, z_hop,
                               z_hop_type, retract_lift_above, retract_lift_below, wipe, wipe_distance,
                               wipe_speed, retract_restart_extra, machine_start_gcode, machine_end_gcode,
                               printing_by_object_gcode, change_filament_gcode, before_layer_change_gcode,
                               layer_change_gcode, process_change_extrusion_role_gcode, change_extrusion_role_gcode,
                               support, brim_type]() {
        const auto boolean_value = [](int index) {
            return index == 1 ? "true" : (index == 2 ? "false" : "");
        };
        PrintOverrideInput input;
        input.layer_height = layer_height->text().toUTF8();
        input.initial_layer_height = initial_layer_height->text().toUTF8();
        input.wall_loops = wall_loops->text().toUTF8();
        input.infill_density = infill_density->text().toUTF8();
        input.support = boolean_value(support->currentIndex());
        input.top_shell_layers = top_shell_layers->text().toUTF8();
        input.bottom_shell_layers = bottom_shell_layers->text().toUTF8();
        input.top_shell_thickness = top_shell_thickness->text().toUTF8();
        input.bottom_shell_thickness = bottom_shell_thickness->text().toUTF8();
        input.ensure_vertical_shell_thickness =
            ensure_vertical_shell_thickness->currentIndex() == 0
                ? ""
                : shell_thickness_modes[static_cast<std::size_t>(ensure_vertical_shell_thickness->currentIndex() - 1)];
        input.top_surface_pattern =
            top_surface_pattern->currentIndex() == 0
                ? ""
                : surface_patterns[static_cast<std::size_t>(top_surface_pattern->currentIndex() - 1)];
        input.top_surface_density = top_surface_density->text().toUTF8();
        input.bottom_surface_pattern =
            bottom_surface_pattern->currentIndex() == 0
                ? ""
                : surface_patterns[static_cast<std::size_t>(bottom_surface_pattern->currentIndex() - 1)];
        input.bottom_surface_density = bottom_surface_density->text().toUTF8();
        input.internal_solid_infill_pattern =
            internal_solid_infill_pattern->currentIndex() == 0
                ? ""
                : surface_patterns[static_cast<std::size_t>(internal_solid_infill_pattern->currentIndex() - 1)];
        input.bridge_angle = bridge_angle->text().toUTF8();
        input.top_layer_direction = top_layer_direction->text().toUTF8();
        input.bottom_layer_direction = bottom_layer_direction->text().toUTF8();
        input.fill_multiline = fill_multiline->text().toUTF8();
        input.sparse_infill_strategy =
            sparse_infill_strategy->currentIndex() == 0
                ? ""
                : infill_strategies[static_cast<std::size_t>(sparse_infill_strategy->currentIndex() - 1)];
        input.sparse_infill_smooth_factor = sparse_infill_smooth_factor->text().toUTF8();
        input.infill_combination = boolean_value(infill_combination->currentIndex());
        input.infill_shift_step = infill_shift_step->text().toUTF8();
        input.infill_combination_max_layer_height = infill_combination_max_layer_height->text().toUTF8();
        input.infill_anchor = infill_anchor->text().toUTF8();
        input.infill_anchor_max = infill_anchor_max->text().toUTF8();
        input.infill_wall_overlap = infill_wall_overlap->text().toUTF8();
        input.top_bottom_infill_wall_overlap = top_bottom_infill_wall_overlap->text().toUTF8();
        input.support_threshold_angle = support_threshold_angle->text().toUTF8();
        input.support_type =
            support_type->currentIndex() == 0
                ? ""
                : support_types[static_cast<std::size_t>(support_type->currentIndex() - 1)];
        input.support_style =
            support_style->currentIndex() == 0
                ? ""
                : support_styles[static_cast<std::size_t>(support_style->currentIndex() - 1)];
        input.support_on_build_plate_only = boolean_value(support_on_build_plate_only->currentIndex());
        input.support_critical_regions_only = boolean_value(support_critical_regions_only->currentIndex());
        input.support_remove_small_overhang = boolean_value(support_remove_small_overhang->currentIndex());
        input.support_interface_loop_pattern = boolean_value(support_interface_loop_pattern->currentIndex());
        input.support_object_xy_distance = support_object_xy_distance->text().toUTF8();
        input.support_top_z_distance = support_top_z_distance->text().toUTF8();
        input.support_bottom_z_distance = support_bottom_z_distance->text().toUTF8();
        input.support_interface_top_layers = support_interface_top_layers->text().toUTF8();
        input.support_interface_bottom_layers = support_interface_bottom_layers->text().toUTF8();
        input.support_interface_spacing = support_interface_spacing->text().toUTF8();
        input.support_bottom_interface_spacing = support_bottom_interface_spacing->text().toUTF8();
        input.support_base_pattern =
            support_base_pattern->currentIndex() == 0
                ? ""
                : support_base_patterns[static_cast<std::size_t>(support_base_pattern->currentIndex() - 1)];
        input.support_interface_pattern =
            support_interface_pattern->currentIndex() == 0
                ? ""
                : support_interface_patterns[static_cast<std::size_t>(support_interface_pattern->currentIndex() - 1)];
        input.support_expansion = support_expansion->text().toUTF8();
        input.line_width = line_width->text().toUTF8();
        input.initial_layer_line_width = initial_layer_line_width->text().toUTF8();
        input.outer_wall_line_width = outer_wall_line_width->text().toUTF8();
        input.inner_wall_line_width = inner_wall_line_width->text().toUTF8();
        input.sparse_infill_line_width = sparse_infill_line_width->text().toUTF8();
        input.internal_solid_infill_line_width = internal_solid_infill_line_width->text().toUTF8();
        input.top_surface_line_width = top_surface_line_width->text().toUTF8();
        input.support_line_width = support_line_width->text().toUTF8();
        input.wall_generator = wall_generator->currentIndex() == 0
                                   ? ""
                                   : wall_generators[static_cast<std::size_t>(wall_generator->currentIndex() - 1)];
        input.wall_distribution_count = wall_distribution_count->text().toUTF8();
        input.resolution = resolution->text().toUTF8();
        input.slice_closing_radius = slice_closing_radius->text().toUTF8();
        input.xy_contour_compensation = xy_contour_compensation->text().toUTF8();
        input.xy_hole_compensation = xy_hole_compensation->text().toUTF8();
        input.hole_to_polyhole = boolean_value(hole_to_polyhole->currentIndex());
        input.wall_transition_length = wall_transition_length->text().toUTF8();
        input.wall_transition_filter_deviation = wall_transition_filter_deviation->text().toUTF8();
        input.wall_transition_angle = wall_transition_angle->text().toUTF8();
        input.enable_arc_fitting = enable_arc_fitting->currentIndex() == 0
                                      ? ""
                                      : arc_fitting_modes[static_cast<std::size_t>(enable_arc_fitting->currentIndex() - 1)];
        input.wall_sequence = wall_sequence->currentIndex() == 0
                                  ? ""
                                  : wall_sequences[static_cast<std::size_t>(wall_sequence->currentIndex() - 1)];
        input.wall_direction = wall_direction->currentIndex() == 0
                                   ? ""
                                   : wall_directions[static_cast<std::size_t>(wall_direction->currentIndex() - 1)];
        input.precise_outer_wall = boolean_value(precise_outer_wall->currentIndex());
        input.is_infill_first = boolean_value(is_infill_first->currentIndex());
        input.first_layer_infill_first = boolean_value(first_layer_infill_first->currentIndex());
        input.detect_overhang_wall = boolean_value(detect_overhang_wall->currentIndex());
        input.spiral_mode = boolean_value(spiral_mode->currentIndex());
        input.spiral_mode_smooth = boolean_value(spiral_mode_smooth->currentIndex());
        input.elefant_foot_compensation = elefant_foot_compensation->text().toUTF8();
        input.elefant_foot_compensation_layers = elefant_foot_compensation_layers->text().toUTF8();
        input.detect_thin_wall = boolean_value(detect_thin_wall->currentIndex());
        input.only_one_wall_first_layer = boolean_value(only_one_wall_first_layer->currentIndex());
        input.only_one_wall_top = boolean_value(only_one_wall_top->currentIndex());
        input.only_one_wall_bottom = boolean_value(only_one_wall_bottom->currentIndex());
        input.reduce_crossing_wall = boolean_value(reduce_crossing_wall->currentIndex());
        input.max_travel_detour_distance = max_travel_detour_distance->text().toUTF8();
        input.infill_direction = infill_direction->text().toUTF8();
        input.solid_infill_direction = solid_infill_direction->text().toUTF8();
        input.sparse_infill_pattern =
            sparse_infill_pattern->currentIndex() == 0
                ? ""
                : sparse_patterns[static_cast<std::size_t>(sparse_infill_pattern->currentIndex() - 1)];
        input.ironing_type = ironing_type->currentIndex() == 0
                                 ? ""
                                 : ironing_types[static_cast<std::size_t>(ironing_type->currentIndex() - 1)];
        input.ironing_pattern = ironing_pattern->currentIndex() == 0
                                    ? ""
                                    : ironing_patterns[static_cast<std::size_t>(ironing_pattern->currentIndex() - 1)];
        input.ironing_flow = ironing_flow->text().toUTF8();
        input.ironing_spacing = ironing_spacing->text().toUTF8();
        input.ironing_inset = ironing_inset->text().toUTF8();
        input.ironing_speed = ironing_speed->text().toUTF8();
        input.ironing_angle = ironing_angle->text().toUTF8();
        input.ironing_angle_fixed = boolean_value(ironing_angle_fixed->currentIndex());
        input.ironing_expansion = ironing_expansion->text().toUTF8();
        input.seam_position = seam_position->currentIndex() == 0
                                  ? ""
                                  : seam_positions[static_cast<std::size_t>(seam_position->currentIndex() - 1)];
        input.staggered_inner_seams = boolean_value(staggered_inner_seams->currentIndex());
        input.seam_gap = seam_gap->text().toUTF8();
        input.seam_slope_type = seam_slope_type->currentIndex() == 0
                                    ? ""
                                    : scarf_types[static_cast<std::size_t>(seam_slope_type->currentIndex() - 1)];
        input.seam_slope_conditional = boolean_value(seam_slope_conditional->currentIndex());
        input.scarf_angle_threshold = scarf_angle_threshold->text().toUTF8();
        input.scarf_overhang_threshold = scarf_overhang_threshold->text().toUTF8();
        input.scarf_joint_speed = scarf_joint_speed->text().toUTF8();
        input.scarf_joint_flow_ratio = scarf_joint_flow_ratio->text().toUTF8();
        input.seam_slope_start_height = seam_slope_start_height->text().toUTF8();
        input.role_based_wipe_speed = boolean_value(role_based_wipe_speed->currentIndex());
        input.wipe_on_loops = boolean_value(wipe_on_loops->currentIndex());
        input.initial_layer_speed = initial_layer_speed->text().toUTF8();
        input.initial_layer_infill_speed = initial_layer_infill_speed->text().toUTF8();
        input.initial_layer_travel_speed = initial_layer_travel_speed->text().toUTF8();
        input.outer_wall_speed = outer_wall_speed->text().toUTF8();
        input.inner_wall_speed = inner_wall_speed->text().toUTF8();
        input.small_perimeter_speed = small_perimeter_speed->text().toUTF8();
        input.sparse_infill_speed = sparse_infill_speed->text().toUTF8();
        input.internal_solid_infill_speed = internal_solid_infill_speed->text().toUTF8();
        input.top_surface_speed = top_surface_speed->text().toUTF8();
        input.enable_overhang_speed = boolean_value(enable_overhang_speed->currentIndex());
        input.slowdown_for_curled_perimeters = boolean_value(slowdown_for_curled_perimeters->currentIndex());
        input.allow_overhang_speedup = boolean_value(allow_overhang_speedup->currentIndex());
        input.overhang_0_4_speed = overhang_0_4_speed->text().toUTF8();
        input.overhang_1_4_speed = overhang_1_4_speed->text().toUTF8();
        input.overhang_2_4_speed = overhang_2_4_speed->text().toUTF8();
        input.overhang_3_4_speed = overhang_3_4_speed->text().toUTF8();
        input.overhang_4_4_speed = overhang_4_4_speed->text().toUTF8();
        input.overhang_totally_speed = overhang_totally_speed->text().toUTF8();
        input.internal_bridge_speed = internal_bridge_speed->text().toUTF8();
        input.bridge_speed = bridge_speed->text().toUTF8();
        input.wave_bridge_speed = wave_bridge_speed->text().toUTF8();
        input.gap_infill_speed = gap_infill_speed->text().toUTF8();
        input.support_speed = support_speed->text().toUTF8();
        input.support_interface_speed = support_interface_speed->text().toUTF8();
        input.small_support_perimeter_speed = small_support_perimeter_speed->text().toUTF8();
        input.travel_speed = travel_speed->text().toUTF8();
        input.print_sequence = print_sequence->currentIndex() == 0
                                   ? ""
                                   : print_sequences[static_cast<std::size_t>(print_sequence->currentIndex() - 1)];
        input.print_order = print_order->currentIndex() == 0
                                ? ""
                                : print_orders[static_cast<std::size_t>(print_order->currentIndex() - 1)];
        input.default_acceleration = default_acceleration->text().toUTF8();
        input.travel_acceleration = travel_acceleration->text().toUTF8();
        input.initial_layer_travel_acceleration = initial_layer_travel_acceleration->text().toUTF8();
        input.bridge_acceleration = bridge_acceleration->text().toUTF8();
        input.top_surface_acceleration = top_surface_acceleration->text().toUTF8();
        input.outer_wall_acceleration = outer_wall_acceleration->text().toUTF8();
        input.inner_wall_acceleration = inner_wall_acceleration->text().toUTF8();
        input.sparse_infill_acceleration = sparse_infill_acceleration->text().toUTF8();
        input.internal_solid_infill_acceleration = internal_solid_infill_acceleration->text().toUTF8();
        input.initial_layer_acceleration = initial_layer_acceleration->text().toUTF8();
        input.accel_to_decel_enable = boolean_value(accel_to_decel_enable->currentIndex());
        input.accel_to_decel_factor = accel_to_decel_factor->text().toUTF8();
        input.default_jerk = default_jerk->text().toUTF8();
        input.default_junction_deviation = default_junction_deviation->text().toUTF8();
        input.outer_wall_jerk = outer_wall_jerk->text().toUTF8();
        input.inner_wall_jerk = inner_wall_jerk->text().toUTF8();
        input.top_surface_jerk = top_surface_jerk->text().toUTF8();
        input.infill_jerk = infill_jerk->text().toUTF8();
        input.initial_layer_jerk = initial_layer_jerk->text().toUTF8();
        input.travel_jerk = travel_jerk->text().toUTF8();
        input.initial_layer_travel_jerk = initial_layer_travel_jerk->text().toUTF8();
        input.brim_width = brim_width->text().toUTF8();
        input.brim_object_gap = brim_object_gap->text().toUTF8();
        input.brim_flow_ratio = brim_flow_ratio->text().toUTF8();
        input.brim_use_efc_outline = boolean_value(brim_use_efc_outline->currentIndex());
        input.combine_brims = boolean_value(combine_brims->currentIndex());
        input.brim_ears = boolean_value(brim_ears->currentIndex());
        input.brim_ears_max_angle = brim_ears_max_angle->text().toUTF8();
        input.brim_ears_detection_length = brim_ears_detection_length->text().toUTF8();
        input.brim_ears_outer_only = boolean_value(brim_ears_outer_only->currentIndex());
        input.skirt_loops = skirt_loops->text().toUTF8();
        input.skirt_distance = skirt_distance->text().toUTF8();
        input.skirt_height = skirt_height->text().toUTF8();
        input.skirt_speed = skirt_speed->text().toUTF8();
        input.min_skirt_length = min_skirt_length->text().toUTF8();
        input.skirt_type = skirt_type->currentIndex() == 0
                               ? ""
                               : skirt_types[static_cast<std::size_t>(skirt_type->currentIndex() - 1)];
        input.draft_shield = draft_shield->currentIndex() == 0
                                 ? ""
                                 : draft_shield_types[static_cast<std::size_t>(draft_shield->currentIndex() - 1)];
        input.single_loop_draft_shield = boolean_value(single_loop_draft_shield->currentIndex());
        input.nozzle_temperature = nozzle_temperature->text().toUTF8();
        input.nozzle_temperature_initial_layer = nozzle_temperature_initial->text().toUTF8();
        input.supertack_plate_temp = supertack_plate_temp->text().toUTF8();
        input.supertack_plate_temp_initial_layer = supertack_plate_temp_initial->text().toUTF8();
        input.cool_plate_temp = cool_plate_temp->text().toUTF8();
        input.cool_plate_temp_initial_layer = cool_plate_temp_initial->text().toUTF8();
        input.textured_cool_plate_temp = textured_cool_plate_temp->text().toUTF8();
        input.textured_cool_plate_temp_initial_layer = textured_cool_plate_temp_initial->text().toUTF8();
        input.eng_plate_temp = eng_plate_temp->text().toUTF8();
        input.eng_plate_temp_initial_layer = eng_plate_temp_initial->text().toUTF8();
        input.hot_plate_temp = hot_plate_temp->text().toUTF8();
        input.hot_plate_temp_initial_layer = hot_plate_temp_initial->text().toUTF8();
        input.textured_plate_temp = textured_plate_temp->text().toUTF8();
        input.textured_plate_temp_initial_layer = textured_plate_temp_initial->text().toUTF8();
        input.chamber_temperature = chamber_temperature->text().toUTF8();
        input.chamber_minimal_temperature = chamber_minimal_temperature->text().toUTF8();
        input.filament_flow_ratio = filament_flow_ratio->text().toUTF8();
        input.print_flow_ratio = print_flow_ratio->text().toUTF8();
        input.set_other_flow_ratios = boolean_value(set_other_flow_ratios->currentIndex());
        input.first_layer_flow_ratio = first_layer_flow_ratio->text().toUTF8();
        input.outer_wall_flow_ratio = outer_wall_flow_ratio->text().toUTF8();
        input.inner_wall_flow_ratio = inner_wall_flow_ratio->text().toUTF8();
        input.overhang_flow_ratio = overhang_flow_ratio->text().toUTF8();
        input.sparse_infill_flow_ratio = sparse_infill_flow_ratio->text().toUTF8();
        input.internal_solid_infill_flow_ratio = internal_solid_infill_flow_ratio->text().toUTF8();
        input.top_solid_infill_flow_ratio = top_solid_infill_flow_ratio->text().toUTF8();
        input.bottom_solid_infill_flow_ratio = bottom_solid_infill_flow_ratio->text().toUTF8();
        input.gap_fill_flow_ratio = gap_fill_flow_ratio->text().toUTF8();
        input.support_flow_ratio = support_flow_ratio->text().toUTF8();
        input.support_interface_flow_ratio = support_interface_flow_ratio->text().toUTF8();
        input.bridge_flow = bridge_flow->text().toUTF8();
        input.internal_bridge_flow = internal_bridge_flow->text().toUTF8();
        input.internal_bridge_angle = internal_bridge_angle->text().toUTF8();
        input.relative_bridge_angle = boolean_value(relative_bridge_angle->currentIndex());
        input.bridge_density = bridge_density->text().toUTF8();
        input.internal_bridge_density = internal_bridge_density->text().toUTF8();
        input.bridge_line_width = bridge_line_width->text().toUTF8();
        input.thick_bridges = boolean_value(thick_bridges->currentIndex());
        input.thick_internal_bridges = boolean_value(thick_internal_bridges->currentIndex());
        input.enable_extra_bridge_layer =
            enable_extra_bridge_layer->currentIndex() == 0
                ? ""
                : extra_bridge_layers[static_cast<std::size_t>(enable_extra_bridge_layer->currentIndex() - 1)];
        input.dont_filter_internal_bridges =
            dont_filter_internal_bridges->currentIndex() == 0
                ? ""
                : internal_bridge_filters[
                      static_cast<std::size_t>(dont_filter_internal_bridges->currentIndex() - 1)];
        input.bridge_no_support = boolean_value(bridge_no_support->currentIndex());
        input.max_bridge_length = max_bridge_length->text().toUTF8();
        input.max_volumetric_speed = max_volumetric_speed->text().toUTF8();
        input.fan_min_speed = fan_min_speed->text().toUTF8();
        input.fan_max_speed = fan_max_speed->text().toUTF8();
        input.close_fan_layers = close_fan_layers->text().toUTF8();
        input.full_fan_speed_layer = full_fan_speed_layer->text().toUTF8();
        input.slow_down_layer_time = slow_down_layer_time->text().toUTF8();
        input.slow_down_for_layer_cooling = boolean_value(slow_down_for_layer_cooling->currentIndex());
        input.fan_cooling_layer_time = fan_cooling_layer_time->text().toUTF8();
        input.slow_down_layers = slow_down_layers->text().toUTF8();
        input.slow_down_min_speed = slow_down_min_speed->text().toUTF8();
        input.reduce_fan_stop_start_freq = boolean_value(reduce_fan_stop_start_freq->currentIndex());
        input.dont_slow_down_outer_wall = boolean_value(dont_slow_down_outer_wall->currentIndex());
        input.overhang_fan_speed = overhang_fan_speed->text().toUTF8();
        input.initial_layer_fan_speed = initial_layer_fan_speed->text().toUTF8();
        input.support_material_interface_fan_speed = support_material_interface_fan_speed->text().toUTF8();
        input.internal_bridge_fan_speed = internal_bridge_fan_speed->text().toUTF8();
        input.ironing_fan_speed = ironing_fan_speed->text().toUTF8();
        input.auxiliary_fan = boolean_value(auxiliary_fan->currentIndex());
        input.additional_cooling_fan_speed = additional_cooling_fan_speed->text().toUTF8();
        input.fan_speedup_time = fan_speedup_time->text().toUTF8();
        input.fan_speedup_overhangs = boolean_value(fan_speedup_overhangs->currentIndex());
        input.fan_kickstart = fan_kickstart->text().toUTF8();
        input.retraction_length = retraction_length->text().toUTF8();
        input.retraction_speed = retraction_speed->text().toUTF8();
        input.retract_when_changing_layer = boolean_value(retract_when_changing_layer->currentIndex());
        input.z_hop = z_hop->text().toUTF8();
        input.z_hop_types = z_hop_type->currentIndex() == 0
                                ? ""
                                : z_hop_types[static_cast<std::size_t>(z_hop_type->currentIndex() - 1)];
        input.retract_lift_above = retract_lift_above->text().toUTF8();
        input.retract_lift_below = retract_lift_below->text().toUTF8();
        input.wipe = boolean_value(wipe->currentIndex());
        input.wipe_distance = wipe_distance->text().toUTF8();
        input.wipe_speed = wipe_speed->text().toUTF8();
        input.retract_restart_extra = retract_restart_extra->text().toUTF8();
        input.machine_start_gcode = machine_start_gcode->text().toUTF8();
        input.machine_end_gcode = machine_end_gcode->text().toUTF8();
        input.printing_by_object_gcode = printing_by_object_gcode->text().toUTF8();
        input.change_filament_gcode = change_filament_gcode->text().toUTF8();
        input.before_layer_change_gcode = before_layer_change_gcode->text().toUTF8();
        input.layer_change_gcode = layer_change_gcode->text().toUTF8();
        input.process_change_extrusion_role_gcode = process_change_extrusion_role_gcode->text().toUTF8();
        input.change_extrusion_role_gcode = change_extrusion_role_gcode->text().toUTF8();
        for (const auto& collect : *machine_collectors)
            collect(input);
        input.brim_type = brim_type->currentIndex() == 0 ? ""
                          : brim_values[static_cast<std::size_t>(brim_type->currentIndex() - 1)];
        ParsedPrintOverrides parsed = parse_print_overrides(input);
        if (!parsed.ok) {
            m_notify(parsed.error.c_str(), NoticeKind::error);
            return;
        }
        ProfileSelection current = m_settings.snapshot();
        current.overrides = std::move(parsed.values);
        const bool cleared = current.overrides.empty();
        m_settings.commit(current);
        update_settings_history_buttons();
        filter_overrides();
        if (m_model_settings_editor)
            m_model_settings_editor->refresh();
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        m_notify(cleared ? "Print overrides cleared." : "Print overrides applied to this project.",
                 NoticeKind::success);
    });

    m_filament_extruder_combo->changed().connect([this]() {
        ProfileSelection current = m_settings.snapshot();
        std::vector<std::uint32_t> filament_map = normalized_filament_map(current);
        if (filament_map.empty())
            filament_map.push_back(1);
        filament_map.front() = static_cast<std::uint32_t>(std::max(0, m_filament_extruder_combo->currentIndex()) + 1);
        current.filament_map = std::move(filament_map);
        m_settings.commit(current);
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        update_settings_history_buttons();
    });
    m_add_filament_button->clicked().connect([this]() {
        ProfileSelection current = m_settings.snapshot();
        if (selected_filaments(current).size() >= max_filament_slots) {
            m_notify("The project already has the maximum of 64 filament slots.", NoticeKind::information);
            return;
        }
        const ProfileCatalog& catalog = load_profile_catalog(current.vendor);
        if (!catalog.available()) {
            m_notify("No compatible profiles are available for another filament slot.", NoticeKind::error);
            return;
        }
        const auto printer = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                          [&](const PrinterProfiles& profile) {
                                              return profile.name == current.printer;
                                          });
        if (printer == catalog.printers.end()) {
            m_notify("Select a compatible printer and process first.", NoticeKind::error);
            return;
        }
        const auto process = std::find_if(printer->processes.begin(), printer->processes.end(),
                                          [&](const ProcessProfiles& profile) {
                                              return profile.name == current.process;
                                          });
        if (process == printer->processes.end() || process->filaments.empty()) {
            m_notify("The selected process has no compatible filament profiles.", NoticeKind::error);
            return;
        }
        std::vector<std::uint32_t> filament_map = normalized_filament_map(current);
        std::string filament = current.filament;
        if (std::find(process->filaments.begin(), process->filaments.end(), filament) == process->filaments.end())
            filament = process->filaments.front();
        const std::size_t previous_slots = selected_filaments(current).size();
        current.additional_filaments.push_back(std::move(filament));
        if (!current.filament_overrides.empty() && current.filament_overrides.size() == previous_slots)
            current.filament_overrides.emplace_back();
        filament_map.push_back(1);
        current.filament_map = std::move(filament_map);
        m_settings.commit(std::move(current));
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        update_settings_history_buttons();
        refresh_filament_controls();
        if (m_native_settings_editor)
            m_native_settings_editor->refresh();
        if (m_model_settings_editor)
            m_model_settings_editor->refresh();
    });

    vendor_combo->activated().connect([this, process_combo, filament_combo, vendor_combo, vendors,
                                       printer_profiles, process_names, process_profiles, clear_override_fields](int index) {
        const ProfileCatalog& next_catalog = load_profile_catalog(vendors.at(index));
        if (!next_catalog.available()) {
            m_notify(next_catalog.error.empty() ? "No compatible FFF profiles were found for this vendor."
                                                : next_catalog.error.c_str(),
                     NoticeKind::error);
            return;
        }
        ProfileSelection next = default_profile_selection(next_catalog);
        const PrinterProfiles& printer = printer_profiles(next_catalog, next.printer);
        std::vector<std::string> next_printer_names;
        for (const auto& profile : next_catalog.printers)
            next_printer_names.push_back(profile.name);
        fill_combo(*m_printer_combo, next_printer_names, next.printer);
        const ProcessProfiles& process = process_profiles(printer, next.process);
        fill_combo(*process_combo, process_names(printer), next.process);
        fill_combo(*filament_combo, process.filaments, next.filament);
        m_settings.commit(next);
        if (m_persist_profile)
            m_persist_profile(next);
        refresh_filament_controls();
        update_settings_history_buttons();
        clear_override_fields();
        start_model_preview();
    });

    printer_combo->activated().connect([this, printer_combo, process_combo, filament_combo, vendor_combo,
                                        printer_profiles, process_names,
                                        clear_override_fields](int) {
        const ProfileCatalog& current = load_profile_catalog(vendor_combo->currentText().toUTF8());
        if (!current.available())
            return;
        const std::string selected_name = printer_combo->currentText().toUTF8();
        const PrinterProfiles& profile = printer_profiles(current, selected_name);
        if (profile.processes.empty())
            return;
        const ProcessProfiles* process = &profile.processes.front();
        for (const ProcessProfiles& candidate : profile.processes) {
            if (candidate.name.find("0.20mm Standard") != std::string::npos) {
                process = &candidate;
                break;
            }
        }
        if (process->filaments.empty())
            return;
        fill_combo(*process_combo, process_names(profile), process->name);
        fill_combo(*filament_combo, process->filaments, process->filaments.front());
        ProfileSelection next{profile.name, process->name, process->filaments.front(), current.vendor,
                              {}, {}, {}, {}, {}};
        m_settings.commit(next);
        if (m_persist_profile)
            m_persist_profile(next);
        refresh_filament_controls();
        update_settings_history_buttons();
        clear_override_fields();
        start_model_preview();
    });
    process_combo->activated().connect([this, vendor_combo, printer_combo, process_combo, filament_combo,
                                       printer_profiles, process_profiles, clear_override_fields](int) {
        const ProfileCatalog& current = load_profile_catalog(vendor_combo->currentText().toUTF8());
        if (!current.available())
            return;
        const std::string printer = printer_combo->currentText().toUTF8();
        const std::string process = process_combo->currentText().toUTF8();
        const PrinterProfiles& selected_printer = printer_profiles(current, printer);
        if (selected_printer.processes.empty())
            return;
        const ProcessProfiles& filament_profile = process_profiles(selected_printer, process);
        if (filament_profile.filaments.empty())
            return;
        fill_combo(*filament_combo, filament_profile.filaments, filament_profile.filaments.front());
        ProfileSelection next{printer, process, filament_profile.filaments.front(), current.vendor,
                              {}, {}, {}, {}, {}};
        m_settings.commit(next);
        if (m_persist_profile)
            m_persist_profile(next);
        refresh_filament_controls();
        update_settings_history_buttons();
        clear_override_fields();
    });
    filament_combo->activated().connect([this, vendor_combo, printer_combo, process_combo, filament_combo](int) {
        ProfileSelection current = m_settings.snapshot();
        current.printer = printer_combo->currentText().toUTF8();
        current.process = process_combo->currentText().toUTF8();
        current.filament = filament_combo->currentText().toUTF8();
        current.vendor = vendor_combo->currentText().toUTF8();
        m_settings.commit(std::move(current));
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        update_settings_history_buttons();
        if (m_native_settings_editor)
            m_native_settings_editor->refresh();
        if (m_model_settings_editor)
            m_model_settings_editor->refresh();
        refresh_filament_controls();
    });
    NativeSettingsCallbacks native_callbacks;
    native_callbacks.definitions = [this]() {
        return native_setting_definitions(m_settings.snapshot());
    };
    native_callbacks.context_key = [this]() { return profile_selection_key(m_settings.snapshot()); };
    native_callbacks.overrides = [this]() { return m_settings.snapshot().native_overrides; };
    native_callbacks.validate = [this](const NativeOverrideMap& overrides, std::string& error) {
        return validate_native_overrides(m_settings.snapshot(), overrides, error);
    };
    native_callbacks.commit = [this](const NativeOverrideMap& overrides, std::string& error) {
        ProfileSelection current = m_settings.snapshot();
        current.native_overrides = overrides;
        m_settings.commit(std::move(current));
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        update_settings_history_buttons();
        if (m_model_settings_editor)
            m_model_settings_editor->refresh();
        error.clear();
        return true;
    };
    m_native_settings_editor = column->addNew<NativeSettingsEditor>(
        std::move(native_callbacks), m_notify, "Additional native settings",
        "Search OrcaSlicer's native scalar settings. Leave a value blank to follow the selected profiles.");
    refresh_filament_controls();
    update_settings_history_buttons();
    refresh_saved_override_sets();
}

void PreparePanel::refresh_profile_controls()
{
    if (!m_vendor_combo || !m_printer_combo || !m_process_combo || !m_filament_combo)
        return;
    ProfileSelection selection = m_settings.snapshot();
    const ProfileCatalog& catalog = load_profile_catalog(selection.vendor);
    if (!catalog.available())
        return;
    const std::vector<std::string> vendors = profile_vendors();
    if (!profile_selection_valid(catalog, selection)) {
        selection = default_profile_selection(catalog);
        m_settings.set(selection);
    }

    fill_combo(*m_vendor_combo, vendors, selection.vendor);

    std::vector<std::string> printers;
    for (const auto& printer : catalog.printers)
        printers.push_back(printer.name);
    fill_combo(*m_printer_combo, printers, selection.printer);

    const auto selected_printer = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                                [&](const PrinterProfiles& printer) {
                                                    return printer.name == selection.printer;
                                                });
    if (selected_printer == catalog.printers.end())
        return;

    std::vector<std::string> processes;
    for (const auto& process : selected_printer->processes)
        processes.push_back(process.name);
    fill_combo(*m_process_combo, processes, selection.process);

    refresh_filament_controls();

    for (const auto& refresh : m_override_refreshers)
        refresh(selection.overrides);
    if (m_filter_overrides)
        m_filter_overrides();
    if (m_native_settings_editor)
        m_native_settings_editor->refresh();
    if (m_model_settings_editor)
        m_model_settings_editor->refresh();
    update_settings_history_buttons();
}

void PreparePanel::refresh_filament_controls()
{
    if (!m_filament_combo || !m_filament_extruder_combo || !m_filament_slots_host || !m_add_filament_button)
        return;
    const ProfileSelection selection = m_settings.snapshot();
    const ProfileCatalog& catalog = load_profile_catalog(selection.vendor);
    if (!catalog.available())
        return;
    const auto printer = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                      [&](const PrinterProfiles& profile) { return profile.name == selection.printer; });
    if (printer == catalog.printers.end())
        return;
    const auto process = std::find_if(printer->processes.begin(), printer->processes.end(),
                                      [&](const ProcessProfiles& profile) { return profile.name == selection.process; });
    if (process == printer->processes.end())
        return;

    const std::size_t slot_count = 1 + selection.additional_filaments.size();
    if (m_filament_slot_editor && *m_filament_slot_editor >= slot_count)
        m_filament_slot_editor.reset();
    if (m_filament_primary_settings_button) {
        const bool open = m_filament_slot_editor && *m_filament_slot_editor == 0;
        m_filament_primary_settings_button->setText(open ? "Hide settings" : "Slot settings");
        if (open)
            m_filament_primary_settings_button->addStyleClass("active");
        else
            m_filament_primary_settings_button->removeStyleClass("active");
    }

    fill_combo(*m_filament_combo, process->filaments, selection.filament);
    const std::uint32_t extruder_count = std::max<std::uint32_t>(printer->extruder_count, 1);
    std::vector<std::string> extruders;
    extruders.reserve(extruder_count);
    for (std::uint32_t extruder = 1; extruder <= extruder_count; ++extruder)
        extruders.push_back(std::to_string(extruder));
    const std::vector<std::uint32_t> filament_map = normalized_filament_map(selection);
    fill_combo(*m_filament_extruder_combo, extruders,
               std::to_string(filament_map.empty() ? 1U : filament_map.front()));
    m_filament_extruder_combo->setEnabled(extruder_count > 1);

    const auto render_color_badge = [&](Wt::WContainerWidget& host, std::size_t slot_index) {
        host.clear();
        std::string hex;
        if (slot_index < selection.filament_overrides.size()) {
            const auto found = selection.filament_overrides[slot_index].find("filament_colour");
            if (found != selection.filament_overrides[slot_index].end())
                hex = found->second;
        }
        if (hex.empty()) {
            const auto shared = selection.overrides.find("filament_colour");
            if (shared != selection.overrides.end())
                hex = shared->second;
        }
        if (hex.empty())
            return;
        auto* swatch = add_container(host, "filament-color-swatch");
        swatch->setAttributeValue("style", "background-color:" + hex + ";");
        add_text(host, hex, "filament-color-code");
    };
    if (m_filament_primary_color_badge)
        render_color_badge(*m_filament_primary_color_badge, 0);

    m_filament_slots_host->clear();
    for (std::size_t index = 0; index < selection.additional_filaments.size(); ++index) {
        auto* row = add_container(*m_filament_slots_host, "filament-slot-row");
        auto* header = add_container(*row, "filament-slot-header");
        add_text(*header, "FILAMENT " + std::to_string(index + 2), "filament-slot-label");
        auto* badge = add_container(*header, "filament-color-badge");
        render_color_badge(*badge, index + 1);
        auto* filament_combo = row->addNew<Wt::WComboBox>();
        filament_combo->addStyleClass("profile-combo filament-slot-combo");
        fill_combo(*filament_combo, process->filaments, selection.additional_filaments[index]);
        filament_combo->changed().connect([this, index, filament_combo]() {
            ProfileSelection current = m_settings.snapshot();
            if (index >= current.additional_filaments.size())
                return;
            const std::string value = filament_combo->currentText().toUTF8();
            if (value.empty() || current.additional_filaments[index] == value)
                return;
            current.additional_filaments[index] = value;
            m_settings.commit(std::move(current));
            if (m_persist_profile)
                m_persist_profile(m_settings.snapshot());
            update_settings_history_buttons();
        });

        auto* extruder_combo = row->addNew<Wt::WComboBox>();
        extruder_combo->addStyleClass("profile-combo filament-extruder-combo");
        fill_combo(*extruder_combo, extruders,
                   std::to_string(index + 1 < filament_map.size() ? filament_map[index + 1] : 1U));
        extruder_combo->setEnabled(extruder_count > 1);
        extruder_combo->changed().connect([this, index, extruder_combo]() {
            ProfileSelection current = m_settings.snapshot();
            std::vector<std::uint32_t> map = normalized_filament_map(current);
            if (map.size() <= index + 1)
                map.resize(index + 2, 1);
            map[index + 1] = static_cast<std::uint32_t>(std::max(0, extruder_combo->currentIndex()) + 1);
            current.filament_map = std::move(map);
            m_settings.commit(std::move(current));
            if (m_persist_profile)
                m_persist_profile(m_settings.snapshot());
            update_settings_history_buttons();
        });

        const std::size_t slot_index = index + 1;
        const bool editor_open = m_filament_slot_editor && *m_filament_slot_editor == slot_index;
        auto* settings = row->addNew<Wt::WPushButton>(editor_open ? "Hide settings" : "Slot settings");
        settings->addStyleClass("button button-quiet filament-slot-settings");
        if (editor_open)
            settings->addStyleClass("active");
        settings->clicked().connect([this, slot_index]() {
            if (m_filament_slot_editor && *m_filament_slot_editor == slot_index)
                m_filament_slot_editor.reset();
            else
                m_filament_slot_editor = slot_index;
            refresh_filament_controls();
        });

        auto* remove = row->addNew<Wt::WPushButton>("Remove");
        remove->addStyleClass("button button-quiet filament-slot-remove");
        remove->clicked().connect([this, index]() {
            ProfileSelection current = m_settings.snapshot();
            if (index >= current.additional_filaments.size())
                return;
            const std::size_t old_slot_count = 1 + current.additional_filaments.size();
            std::vector<std::uint32_t> map = normalized_filament_map(current);
            current.additional_filaments.erase(current.additional_filaments.begin() + static_cast<std::ptrdiff_t>(index));
            if (current.filament_overrides.size() == old_slot_count)
                current.filament_overrides.erase(current.filament_overrides.begin() +
                                                 static_cast<std::ptrdiff_t>(index + 1));
            if (m_filament_slot_editor) {
                if (*m_filament_slot_editor == index + 1)
                    m_filament_slot_editor.reset();
                else if (*m_filament_slot_editor > index + 1)
                    --*m_filament_slot_editor;
            }
            if (!current.filament_map.empty() && map.size() > index + 1)
                map.erase(map.begin() + static_cast<std::ptrdiff_t>(index + 1));
            if (!current.filament_map.empty())
                current.filament_map = std::move(map);
            m_settings.commit(std::move(current));
            if (m_persist_profile)
                m_persist_profile(m_settings.snapshot());
            update_settings_history_buttons();
            refresh_filament_controls();
            if (m_native_settings_editor)
                m_native_settings_editor->refresh();
            if (m_model_settings_editor)
                m_model_settings_editor->refresh();
        });
    }
    render_filament_slot_editor(selection);
    m_add_filament_button->setDisabled(1 + selection.additional_filaments.size() >= max_filament_slots);
}

void PreparePanel::render_filament_slot_editor(const ProfileSelection& selection)
{
    if (!m_filament_slot_editor_host)
        return;
    m_filament_slot_editor_host->clear();
    if (!m_filament_slot_editor)
        return;
    const std::vector<std::string> filaments = selected_filaments(selection);
    if (*m_filament_slot_editor >= filaments.size()) {
        m_filament_slot_editor.reset();
        return;
    }
    const std::size_t slot = *m_filament_slot_editor;

    auto* editor = add_container(*m_filament_slot_editor_host, "filament-slot-editor");
    auto* heading = add_container(*editor, "filament-slot-editor-heading");
    add_text(*heading, "Filament " + std::to_string(slot + 1) + " settings", "filament-slot-editor-title");
    add_text(*heading, filaments[slot], "filament-slot-profile-name");
    add_text(*editor,
             "These values apply only to this slot. Blank fields inherit the shared print override or selected filament profile.",
             "muted-copy filament-slot-editor-copy");

    const PrintOverrides empty;
    const PrintOverrides& saved =
        selection.filament_overrides.size() == filaments.size() ? selection.filament_overrides[slot] : empty;
    std::vector<std::pair<std::string, Wt::WLineEdit*>> text_inputs;
    std::vector<std::pair<std::string, Wt::WComboBox*>> boolean_inputs;
    const char* active_group = nullptr;
    Wt::WContainerWidget* field_grid = nullptr;
    for (const FilamentSlotFieldDefinition& definition : filament_slot_fields) {
        if (!is_filament_slot_override_key(definition.key))
            continue;
        if (active_group == nullptr || std::string_view(active_group) != definition.group) {
            active_group = definition.group;
            add_text(*editor, active_group, "filament-slot-group-title");
            field_grid = add_container(*editor, "filament-slot-fields");
        }
        auto* field = add_container(*field_grid, "filament-slot-field");
        add_text(*field, definition.label, "filament-slot-field-label");
        const auto found = saved.find(definition.key);
        if (definition.boolean) {
            auto* choice = field->addNew<Wt::WComboBox>();
            choice->addStyleClass("profile-combo filament-slot-input");
            choice->addItem("Shared / profile");
            choice->addItem("Disabled");
            choice->addItem("Enabled");
            if (found != saved.end())
                choice->setCurrentIndex(found->second == "1" || found->second == "true" ? 2 : 1);
            boolean_inputs.emplace_back(definition.key, choice);
        } else {
            auto* input = field->addNew<Wt::WLineEdit>();
            input->addStyleClass("override-input filament-slot-input");
            input->setPlaceholderText("Shared / profile");
            if (found != saved.end())
                input->setText(found->second);
            text_inputs.emplace_back(definition.key, input);
        }
    }

    auto* actions = add_container(*editor, "filament-slot-editor-actions");
    auto* close = actions->addNew<Wt::WPushButton>("Close slot settings");
    close->addStyleClass("button button-quiet");
    close->clicked().connect([this]() {
        m_filament_slot_editor.reset();
        refresh_filament_controls();
    });
    auto* clear = actions->addNew<Wt::WPushButton>("Clear slot overrides");
    clear->addStyleClass("button button-quiet");
    clear->clicked().connect([this, slot]() {
        ProfileSelection current = m_settings.snapshot();
        const std::size_t slot_count = selected_filaments(current).size();
        if (!current.filament_overrides.empty() && current.filament_overrides.size() == slot_count &&
            slot < slot_count) {
            current.filament_overrides[slot].clear();
            const bool any = std::any_of(current.filament_overrides.begin(), current.filament_overrides.end(),
                                         [](const PrintOverrides& values) { return !values.empty(); });
            if (!any)
                current.filament_overrides.clear();
            m_settings.commit(std::move(current));
            if (m_persist_profile)
                m_persist_profile(m_settings.snapshot());
            update_settings_history_buttons();
        }
        refresh_filament_controls();
        m_notify("Per-filament overrides cleared for this slot.", NoticeKind::success);
    });
    auto* apply = actions->addNew<Wt::WPushButton>("Apply slot overrides");
    apply->addStyleClass("button button-primary");
    apply->clicked().connect([this, slot, text_inputs, boolean_inputs]() {
        PrintOverrides values;
        for (const auto& [key, input] : text_inputs) {
            const std::string value = input->text().toUTF8();
            if (!value.empty())
                values[key] = value;
        }
        for (const auto& [key, input] : boolean_inputs) {
            const int index = input->currentIndex();
            if (index == 1)
                values[key] = "0";
            else if (index == 2)
                values[key] = "1";
        }
        const ParsedPrintOverrides parsed = parse_print_overrides(values);
        if (!parsed.ok) {
            m_notify(parsed.error.c_str(), NoticeKind::error);
            return;
        }
        ProfileSelection current = m_settings.snapshot();
        const std::size_t slot_count = selected_filaments(current).size();
        if (slot >= slot_count) {
            m_notify("The selected filament slot is no longer available.", NoticeKind::error);
            return;
        }
        if (!current.filament_overrides.empty() && current.filament_overrides.size() != slot_count) {
            m_notify("The per-filament override list does not match the selected slots.", NoticeKind::error);
            return;
        }
        if (current.filament_overrides.empty() && !parsed.values.empty())
            current.filament_overrides.resize(slot_count);
        if (!current.filament_overrides.empty()) {
            current.filament_overrides[slot] = parsed.values;
            const bool any = std::any_of(current.filament_overrides.begin(), current.filament_overrides.end(),
                                         [](const PrintOverrides& overrides) { return !overrides.empty(); });
            if (!any)
                current.filament_overrides.clear();
        }
        m_settings.commit(std::move(current));
        if (m_persist_profile)
            m_persist_profile(m_settings.snapshot());
        update_settings_history_buttons();
        refresh_filament_controls();
        m_notify(parsed.values.empty() ? "Per-filament overrides cleared for this slot."
                                       : "Per-filament overrides applied to this slot.",
                 NoticeKind::success);
    });
}

void PreparePanel::complete_upload(Wt::WFileUpload* upload)
{
    if (!upload || upload->uploadedFiles().empty()) {
        m_notify("The upload did not finish. Try the file again.", NoticeKind::error);
        return;
    }

    std::size_t imported = 0;
    std::size_t failed = 0;
    std::string first_failure;
    std::vector<std::uint64_t> imported_ids;
    for (const Wt::Http::UploadedFile& file : upload->uploadedFiles()) {
        const std::string client_name = file.clientFileName();
        ImportResult result = m_store.import_file(file.spoolFileName(), client_name, ImportTransfer::move);
        if (!result.ok()) {
            ++failed;
            if (first_failure.empty()) {
                first_failure = client_name + ": " + SessionStore::error_message(result.error);
                std::error_code remove_error;
                std::filesystem::remove(file.spoolFileName(), remove_error);
            }
            continue;
        }
        // The move consumed the spool file, or the copy fallback removed it.
        file.stealSpoolFile();
        m_selected_model_id = result.model->id;
        imported_ids.push_back(result.model->id);
        ++imported;
        if (result.model->stored_path.extension() == ".3mf" && ProjectFileJob::projects_available())
            m_pending_project_inspections.push_back(*result.model);
    }
    if (imported == 0) {
        const std::string message = first_failure.empty() ? "No models were imported." : first_failure;
        m_notify(message.c_str(), NoticeKind::error);
        return;
    }

    m_selected_model_ids = std::move(imported_ids);
    refresh_models();
    start_model_preview();
    std::string message = imported == 1 ? "1 model was added to the project."
                                        : std::to_string(imported) + " models were added to the project.";
    if (failed > 0)
        message += " " + std::to_string(failed) + " failed: " + first_failure;
    m_notify(message.c_str(), failed == 0 ? NoticeKind::success : NoticeKind::information);
    inspect_next_project();
}

void PreparePanel::inspect_next_project()
{
    if (m_pending_project_inspections.empty() || m_project_job.running())
        return;
    ModelFile project_model = std::move(m_pending_project_inspections.front());
    m_pending_project_inspections.erase(m_pending_project_inspections.begin());
    const std::filesystem::path stored_path = project_model.stored_path;
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    if (!m_project_job.start_inspection(
            stored_path, [this, alive, session_id, updates, project_id = project_model.id](
                             ProjectFileResult result) {
                post_to_session(session_id, alive, [this, project_id, result = std::move(result)]() mutable {
                    bool models_restored = false;
                    bool profiles_restored = false;
                    if (!result.restored_models.empty()) {
                        std::vector<RestoredModelSource> sources;
                        sources.reserve(result.restored_models.size());
                        for (RestoredModelFile& restored : result.restored_models)
                            sources.push_back({restored.path, restored.client_name, restored.media_type, restored.bytes,
                                               restored.transform, restored.plate_index, restored.objects});
                        const auto replacements = m_store.replace_model_with_restored(
                            project_id, sources, result.restored_plates, result.restored_active_plate_index);
                        if (replacements) {
                            models_restored = true;
                            m_selected_model_ids.clear();
                            const std::uint64_t active_plate = m_store.active_plate_id();
                            for (const ModelFile& model : *replacements) {
                                if (model.plate_id == active_plate)
                                    m_selected_model_ids.push_back(model.id);
                            }
                            m_selected_model_id = m_selected_model_ids.empty() ? 0 : m_selected_model_ids.back();
                            refresh_models();
                            m_notify("Editable models, plates and transforms were restored from this web project.",
                                     NoticeKind::information);
                        }
                    }
                    if (!result.restored_directory.empty()) {
                        std::error_code remove_error;
                        std::filesystem::remove_all(result.restored_directory, remove_error);
                    }
                    if (result.success && !result.profiles.printer.empty()) {
                        const ProfileCatalog& catalog = load_profile_catalog(
                            result.profiles.vendor.empty() ? "Custom" : result.profiles.vendor);
                        if (profile_selection_valid(catalog, result.profiles)) {
                            m_settings.commit(result.profiles);
                            if (m_persist_profile)
                                m_persist_profile(result.profiles);
                            refresh_profile_controls();
                            profiles_restored = true;
                            m_notify("Project profiles were restored from the archive.", NoticeKind::information);
                        }
                    }
                    if (models_restored || profiles_restored)
                        start_model_preview();
                    inspect_next_project();
                }, [updates]() { updates->release(); });
            })) {
        m_updates.release();
        m_pending_project_inspections.insert(m_pending_project_inspections.begin(), std::move(project_model));
    }
}

void PreparePanel::start_model_preview()
{
    if (!ModelPreviewJob::available() || !m_plate_host) {
        m_preview_camera_override.reset();
        return;
    }
    const std::uint64_t generation = ++m_preview_generation;
    m_model_preview_data.reset();
    const auto models = m_store.models_for_plate(m_store.active_plate_id());
    if (models.empty()) {
        m_model_preview_job.cancel_and_wait();
        m_model_viewport = nullptr;
        m_model_selection_stats = nullptr;
        m_measurement_text = nullptr;
        m_viewport_help = nullptr;
        m_move_tool_button = nullptr;
        m_rotate_tool_button = nullptr;
        m_scale_tool_button = nullptr;
        m_measure_tool_button = nullptr;
        m_lay_on_face_tool_button = nullptr;
        m_brim_ears_tool_button = nullptr;
        m_brim_ear_controls = nullptr;
        m_paint_tool_button = nullptr;
        m_paint_controls = nullptr;
        m_paint_kind_combo = nullptr;
        m_paint_action_combo = nullptr;
        m_paint_filament_slot = nullptr;
        m_paint_tool_combo = nullptr;
        m_paint_radius = nullptr;
        m_paint_fill_angle = nullptr;
        m_paint_planar_offset = nullptr;
        m_paint_planar_connected_check = nullptr;
        m_paint_overhang_check = nullptr;
        m_paint_overhang_angle = nullptr;
        m_measurement_points.clear();
        m_preview_camera_override.reset();
        m_camera_view_buttons.clear();
        m_plate_host->clear();
        m_plate_host->removeStyleClass("has-model-viewport");
        add_text(*m_plate_host, "+", "empty-plate-mark");
        const auto plates = m_store.plates();
        const auto active = std::find_if(plates.begin(), plates.end(), [&](const ModelPlate& plate) {
            return plate.id == m_store.active_plate_id();
        });
        add_text(*m_plate_host,
                 active == plates.end() ? "This plate is empty" : active->name + " is empty",
                 "empty-plate-title");
        add_text(*m_plate_host,
                 "Upload a model or move one here from another build plate.", "empty-plate-copy");
        return;
    }

    m_model_preview_job.cancel_and_wait();
    m_model_viewport = nullptr;
    m_model_selection_stats = nullptr;
    m_measurement_text = nullptr;
    m_viewport_help = nullptr;
    m_move_tool_button = nullptr;
    m_rotate_tool_button = nullptr;
    m_scale_tool_button = nullptr;
    m_measure_tool_button = nullptr;
    m_lay_on_face_tool_button = nullptr;
    m_brim_ears_tool_button = nullptr;
    m_brim_ear_controls = nullptr;
    m_paint_tool_button = nullptr;
    m_paint_controls = nullptr;
    m_paint_kind_combo = nullptr;
    m_paint_action_combo = nullptr;
    m_paint_tool_combo = nullptr;
    m_paint_filament_slot = nullptr;
    m_paint_radius = nullptr;
    m_paint_fill_angle = nullptr;
    m_paint_planar_offset = nullptr;
    m_paint_planar_connected_check = nullptr;
    m_paint_overhang_check = nullptr;
    m_paint_overhang_angle = nullptr;
    m_measurement_points.clear();
    m_camera_view_buttons.clear();
    m_plate_host->clear();
    m_plate_host->removeStyleClass("has-model-viewport");
    add_text(*m_plate_host, "Preparing the 3D preview.", "muted-copy");

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    const ProfileSelection selection = m_settings.snapshot();
    auto* updates = &m_updates;
    const ProfileCatalog& catalog = load_profile_catalog(selection.vendor);
    const auto printer = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                      [&](const PrinterProfiles& profile) { return profile.name == selection.printer; });
    const std::vector<std::array<double, 2>> printable_area =
        printer == catalog.printers.end() ? std::vector<std::array<double, 2>>{} : printer->printable_area;
    m_updates.acquire();
    const bool started = m_model_preview_job.start(
        models,
        [this, alive, session_id, generation, updates](ModelPreviewResult result) {
            post_to_session(session_id, alive, [this, generation, result = std::move(result)]() mutable {
                if (generation != m_preview_generation)
                    return;
                finish_model_preview(std::move(result));
            }, [updates]() { updates->release(); });
        },
        printable_area);
    if (!started) {
        m_updates.release();
        m_preview_camera_override.reset();
    }
}

void PreparePanel::finish_model_preview(ModelPreviewResult result)
{
    if (!m_plate_host)
        return;
    if (result.success)
        m_model_preview_data = std::make_shared<ModelPreviewData>(std::move(result.data));
    else
        m_model_preview_data.reset();
    bool structure_updated = false;
    for (const ModelPreviewStructure& structure : result.structures)
        structure_updated = m_store.adopt_model_structure(structure.model_id, structure.objects) || structure_updated;
    if (structure_updated)
        refresh_models();
    m_plate_host->clear();
    m_model_selection_stats = nullptr;
    m_measurement_text = nullptr;
    m_viewport_help = nullptr;
    m_move_tool_button = nullptr;
    m_rotate_tool_button = nullptr;
    m_scale_tool_button = nullptr;
    m_measure_tool_button = nullptr;
    m_lay_on_face_tool_button = nullptr;
    m_brim_ears_tool_button = nullptr;
    m_brim_ear_controls = nullptr;
    m_paint_tool_button = nullptr;
    m_paint_controls = nullptr;
    m_paint_kind_combo = nullptr;
    m_paint_action_combo = nullptr;
    m_paint_tool_combo = nullptr;
    m_paint_filament_slot = nullptr;
    m_paint_radius = nullptr;
    m_paint_fill_angle = nullptr;
    m_paint_planar_offset = nullptr;
    m_paint_planar_connected_check = nullptr;
    m_paint_overhang_check = nullptr;
    m_paint_overhang_angle = nullptr;
    m_plate_host->removeStyleClass("has-model-viewport");
    if (!result.success) {
        m_model_viewport = nullptr;
        m_preview_camera_override.reset();
        m_camera_view_buttons.clear();
        add_text(*m_plate_host, result.error.empty() ? "The model could not be displayed." : result.error,
                 "muted-copy");
        return;
    }
    render_model_preview();
}

void PreparePanel::render_model_preview()
{
    if (!m_plate_host || !m_model_preview_data)
        return;
    m_plate_host->clear();
    m_model_selection_stats = nullptr;
    m_measurement_text = nullptr;
    m_viewport_help = nullptr;
    m_move_tool_button = nullptr;
    m_rotate_tool_button = nullptr;
    m_scale_tool_button = nullptr;
    m_measure_tool_button = nullptr;
    m_lay_on_face_tool_button = nullptr;
    m_brim_ears_tool_button = nullptr;
    m_brim_ear_controls = nullptr;
    m_paint_tool_button = nullptr;
    m_paint_controls = nullptr;
    m_paint_kind_combo = nullptr;
    m_paint_action_combo = nullptr;
    m_paint_filament_slot = nullptr;
    m_paint_tool_combo = nullptr;
    m_paint_radius = nullptr;
    m_paint_fill_angle = nullptr;
    m_paint_planar_offset = nullptr;
    m_paint_planar_connected_check = nullptr;
    m_paint_overhang_check = nullptr;
    m_paint_overhang_angle = nullptr;
    m_plate_host->addStyleClass("has-model-viewport");
    auto* camera_controls = add_container(*m_plate_host, "camera-view-controls");
    m_camera_view_buttons.clear();
    for (const ModelCameraView view : camera_views) {
        auto* button = camera_controls->addNew<Wt::WPushButton>(camera_view_label(view));
        button->addStyleClass("camera-view-button");
        if (view == m_camera_view)
            button->addStyleClass("active");
        button->clicked().connect([this, view]() { set_camera_view(view); });
        m_camera_view_buttons.push_back(button);
    }
    m_move_tool_button = camera_controls->addNew<Wt::WPushButton>("Move");
    m_move_tool_button->addStyleClass("camera-view-button move-tool-button");
    m_move_tool_button->setToolTip("Drag selected models across the build plane. Alt-drag orbits the camera.");
    m_move_tool_button->clicked().connect(
        [this]() { toggle_viewport_tool(ModelViewport::ViewportTool::move); });
    m_rotate_tool_button = camera_controls->addNew<Wt::WPushButton>("Rotate");
    m_rotate_tool_button->addStyleClass("camera-view-button rotate-tool-button");
    m_rotate_tool_button->setToolTip("Drag around the selection to rotate on Z. Shift snaps to 15 degrees.");
    m_rotate_tool_button->clicked().connect(
        [this]() { toggle_viewport_tool(ModelViewport::ViewportTool::rotate); });
    m_scale_tool_button = camera_controls->addNew<Wt::WPushButton>("Scale");
    m_scale_tool_button->addStyleClass("camera-view-button scale-tool-button");
    m_scale_tool_button->setToolTip("Drag radially to scale selected models around their center.");
    m_scale_tool_button->clicked().connect(
        [this]() { toggle_viewport_tool(ModelViewport::ViewportTool::scale); });
    m_measure_tool_button = camera_controls->addNew<Wt::WPushButton>("Measure");
    m_measure_tool_button->addStyleClass("camera-view-button measure-tool-button");
    m_measure_tool_button->setToolTip("Click two visible surfaces to measure distance, deltas and surface angle.");
    m_measure_tool_button->clicked().connect(
        [this]() { toggle_viewport_tool(ModelViewport::ViewportTool::measure); });
    m_lay_on_face_tool_button = camera_controls->addNew<Wt::WPushButton>("Lay on face");
    m_lay_on_face_tool_button->addStyleClass("camera-view-button lay-on-face-tool-button");
    m_lay_on_face_tool_button->setToolTip("Click a visible face to rotate that model face down onto the build plate.");
    m_lay_on_face_tool_button->clicked().connect(
        [this]() { toggle_viewport_tool(ModelViewport::ViewportTool::lay_on_face); });
    m_brim_ears_tool_button = camera_controls->addNew<Wt::WPushButton>("Brim ears");
    m_brim_ears_tool_button->addStyleClass("camera-view-button brim-ears-tool-button");
    m_brim_ears_tool_button->setToolTip("Click the selected model to paint custom first-layer brim ears.");
    m_brim_ears_tool_button->clicked().connect(
        [this]() { toggle_viewport_tool(ModelViewport::ViewportTool::brim_ears); });
    m_paint_tool_button = camera_controls->addNew<Wt::WPushButton>("Paint facets");
    m_paint_tool_button->addStyleClass("camera-view-button paint-tool-button");
    m_paint_tool_button->setToolTip(
        "Click a visible surface to fill its connected region with a native support, seam, fuzzy-skin or filament paint state.");
    m_paint_tool_button->clicked().connect(
        [this]() { toggle_viewport_tool(ModelViewport::ViewportTool::paint); });
    m_model_viewport = m_plate_host->addNew<ModelViewport>(
        m_model_preview_data, m_selected_model_id, m_camera_view,
        [this](ModelPickHit hit, bool additive) { handle_model_pick(hit, additive); },
        [this](double x_mm, double y_mm, const ModelPickMatrix4& camera) {
            return commit_viewport_move(x_mm, y_mm, camera);
        },
        m_preview_camera_override);
    m_preview_camera_override.reset();
    m_model_viewport->set_transform_callbacks(
        [this](double degrees, const ModelPickMatrix4& camera) { return commit_viewport_rotate(degrees, camera); },
        [this](double factor, const ModelPickMatrix4& camera) { return commit_viewport_scale(factor, camera); });
    m_model_viewport->set_face_callback(
        [this](const ModelPickHit& hit, const ModelPickMatrix4& camera) {
            return commit_viewport_lay_on_face(hit, camera);
        });
    m_model_viewport->set_brush_callback(
        [this](std::vector<ModelPickHit> hits) { handle_paint_brush(hits); });
    m_model_viewport->set_selection(m_selected_model_id, m_selected_model_ids);
    if (m_selected_model_ids.empty() && m_viewport_tool != ModelViewport::ViewportTool::measure &&
        m_viewport_tool != ModelViewport::ViewportTool::lay_on_face)
        m_viewport_tool = ModelViewport::ViewportTool::none;
    if (m_viewport_tool == ModelViewport::ViewportTool::brim_ears && m_selected_model_ids.size() != 1)
        m_viewport_tool = ModelViewport::ViewportTool::none;
    if (m_viewport_tool == ModelViewport::ViewportTool::paint && m_selected_model_ids.size() != 1)
        m_viewport_tool = ModelViewport::ViewportTool::none;
    m_model_viewport->set_tool(m_viewport_tool);
    m_model_viewport->set_paint_brush(m_viewport_tool == ModelViewport::ViewportTool::paint &&
                                      m_paint_tool_mode == 2);
    m_model_viewport->set_measurement_points({});
    const auto height_bounds = preview_height_bounds(*m_model_preview_data);
    add_section_controls(*camera_controls, height_bounds.first, height_bounds.second, m_section_enabled,
                         m_section_fraction, [this](bool enabled, double height) {
                             if (m_model_viewport)
                                 m_model_viewport->set_section_view(enabled, height);
                         });
    m_model_selection_stats = add_text(*m_plate_host, "", "model-selection-stats");
    m_model_selection_stats->setHidden(true);
    m_measurement_text = add_text(*m_plate_host, "", "measurement-readout");
    m_measurement_text->setHidden(true);
    m_brim_ear_controls = add_container(*m_plate_host, "brim-ear-controls");
    m_paint_controls = add_container(*m_plate_host, "paint-controls");
    if (m_web_preferences.snapshot().show_viewport_help)
        m_viewport_help = add_text(*m_plate_host, "", "viewport-help");
    update_model_view_selection();
    update_measurement_view();
    render_brim_ear_controls();
    update_brim_ear_view();
}

void PreparePanel::refresh_plate_bar()
{
    if (!m_plate_tabs || !m_plate_name_input || !m_move_plate_combo || !m_remove_plate_button)
        return;
    const std::vector<ModelPlate> plates = m_store.plates();
    const std::uint64_t active_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models();
    m_plate_tabs->clear();
    m_move_plate_combo->clear();
    int move_default = -1;
    for (std::size_t index = 0; index < plates.size(); ++index) {
        const ModelPlate& plate = plates[index];
        const std::size_t count = static_cast<std::size_t>(std::count_if(
            models.begin(), models.end(), [&](const ModelFile& model) { return model.plate_id == plate.id; }));
        auto* tab = m_plate_tabs->addNew<Wt::WPushButton>(
            std::to_string(index + 1) + "  " + plate.name + " (" + std::to_string(count) + ")");
        tab->addStyleClass("button button-quiet plate-tab");
        if (plate.id == active_id) {
            tab->addStyleClass("active");
            tab->setAttributeValue("aria-pressed", "true");
        } else {
            tab->setAttributeValue("aria-pressed", "false");
        }
        tab->clicked().connect([this, id = plate.id]() { switch_plate(id); });
        m_move_plate_combo->addItem(std::to_string(index + 1) + "  " + plate.name);
        if (plate.id != active_id && move_default < 0)
            move_default = static_cast<int>(index);

        if (plate.id == active_id) {
            m_plate_name_input->setText(plate.name);
            if (m_plate_bed_combo)
                m_plate_bed_combo->setCurrentIndex(plate_setting_index(plate.settings.bed_type));
            if (m_plate_sequence_combo)
                m_plate_sequence_combo->setCurrentIndex(plate_setting_index(plate.settings.print_sequence));
            if (m_plate_spiral_combo)
                m_plate_spiral_combo->setCurrentIndex(plate_setting_index(plate.settings.spiral_mode));
            if (m_plate_locked_checkbox)
                m_plate_locked_checkbox->setChecked(plate.settings.locked);
            if (m_plate_skirt_angle_input)
                m_plate_skirt_angle_input->setText(
                    plate.settings.skirt_start_angle ? format_number(*plate.settings.skirt_start_angle) : std::string{});
            if (m_plate_first_sequence_input)
                m_plate_first_sequence_input->setText(
                    format_filament_sequence(plate.settings.first_layer_print_sequence));
            if (m_plate_other_sequence_input)
                m_plate_other_sequence_input->setText(
                    format_layer_print_sequences(plate.settings.other_layer_print_sequences));
            if (plates.size() > 1)
                m_remove_plate_button->enable();
            else
                m_remove_plate_button->disable();
        }
    }
    if (move_default < 0 && !plates.empty())
        move_default = 0;
    if (move_default >= 0)
        m_move_plate_combo->setCurrentIndex(move_default);
}

void PreparePanel::switch_plate(std::uint64_t plate_id)
{
    if (plate_id == m_store.active_plate_id() || !m_store.set_active_plate(plate_id))
        return;
    m_selected_model_id = 0;
    m_selected_model_ids.clear();
    refresh_models();
    start_model_preview();
    const auto plates = m_store.plates();
    const auto active = std::find_if(plates.begin(), plates.end(), [&](const ModelPlate& plate) {
        return plate.id == plate_id;
    });
    if (active != plates.end()) {
        const std::string message = "Switched to " + active->name + ".";
        m_notify(message.c_str(), NoticeKind::information);
    }
}

void PreparePanel::add_project_plate()
{
    const auto added = m_store.add_plate();
    if (!added) {
        m_notify("The project already has the maximum of 64 build plates.", NoticeKind::error);
        return;
    }
    m_store.set_active_plate(added->id);
    m_selected_model_id = 0;
    m_selected_model_ids.clear();
    refresh_models();
    start_model_preview();
    const std::string message = added->name + " was added and selected.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::rename_active_plate()
{
    if (!m_plate_name_input)
        return;
    const std::uint64_t active_id = m_store.active_plate_id();
    if (!m_store.rename_plate(active_id, m_plate_name_input->text().toUTF8())) {
        m_notify("Enter a non-empty plate name of at most 80 bytes.", NoticeKind::error);
        return;
    }
    refresh_plate_bar();
    start_model_preview();
    if (m_project_changed)
        m_project_changed();
    m_notify("Build plate renamed.", NoticeKind::success);
}

void PreparePanel::apply_active_plate_settings()
{
    if (!m_plate_bed_combo || !m_plate_sequence_combo || !m_plate_spiral_combo ||
        !m_plate_locked_checkbox || !m_plate_skirt_angle_input || !m_plate_first_sequence_input ||
        !m_plate_other_sequence_input)
        return;
    const int bed_index = std::clamp(m_plate_bed_combo->currentIndex(), 0,
                                     static_cast<int>(std::size(plate_bed_values)) - 1);
    const int sequence_index = std::clamp(m_plate_sequence_combo->currentIndex(), 0,
                                          static_cast<int>(std::size(plate_sequence_values)) - 1);
    const int spiral_index = std::clamp(m_plate_spiral_combo->currentIndex(), 0,
                                        static_cast<int>(std::size(plate_spiral_values)) - 1);
    PlateSettings settings;
    settings.bed_type = plate_bed_values[static_cast<std::size_t>(bed_index)];
    settings.print_sequence = plate_sequence_values[static_cast<std::size_t>(sequence_index)];
    settings.spiral_mode = plate_spiral_values[static_cast<std::size_t>(spiral_index)];
    settings.locked = m_plate_locked_checkbox->isChecked();
    const ParsedPlateOptions options = parse_plate_options(m_plate_skirt_angle_input->text().toUTF8(),
                                                           m_plate_first_sequence_input->text().toUTF8(),
                                                           m_plate_other_sequence_input->text().toUTF8());
    if (!options.ok) {
        m_notify(options.error.c_str(), NoticeKind::error);
        return;
    }
    settings.skirt_start_angle = options.skirt_start_angle;
    settings.first_layer_print_sequence = options.first_layer_print_sequence;
    settings.other_layer_print_sequences = options.other_layer_print_sequences;
    if (!m_store.set_plate_settings(m_store.active_plate_id(), settings)) {
        m_notify("The build plate settings could not be updated.", NoticeKind::error);
        return;
    }
    refresh_plate_bar();
    if (m_project_changed)
        m_project_changed();
    m_notify("Build plate settings updated.", NoticeKind::success);
}

void PreparePanel::remove_active_plate()
{
    const std::uint64_t active_id = m_store.active_plate_id();
    const auto plates = m_store.plates();
    const auto active = std::find_if(plates.begin(), plates.end(), [active_id](const ModelPlate& plate) {
        return plate.id == active_id;
    });
    if (active != plates.end() && active->settings.locked) {
        m_notify("Unlock the build plate before deleting it.", NoticeKind::error);
        return;
    }
    if (!m_store.remove_plate(active_id)) {
        m_notify("A project must keep at least one build plate.", NoticeKind::error);
        return;
    }
    m_selected_model_id = 0;
    m_selected_model_ids.clear();
    refresh_models();
    start_model_preview();
    m_notify("Build plate deleted. Any models on it moved to the first remaining plate.",
             NoticeKind::information);
}

void PreparePanel::move_selected_to_plate()
{
    if (m_selected_model_ids.empty()) {
        m_notify("Select one or more models to move.", NoticeKind::error);
        return;
    }
    const std::vector<ModelPlate> plates = m_store.plates();
    const int index = m_move_plate_combo ? m_move_plate_combo->currentIndex() : -1;
    if (index < 0 || static_cast<std::size_t>(index) >= plates.size()) {
        m_notify("Choose a destination build plate.", NoticeKind::error);
        return;
    }
    const ModelPlate& destination = plates[static_cast<std::size_t>(index)];
    if (destination.id == m_store.active_plate_id()) {
        m_notify("Choose a different build plate as the destination.", NoticeKind::information);
        return;
    }
    const std::size_t count = m_selected_model_ids.size();
    if (!m_store.move_models_to_plate(m_selected_model_ids, destination.id)) {
        m_notify("The selected models could not be moved.", NoticeKind::error);
        refresh_models();
        return;
    }
    m_selected_model_id = 0;
    m_selected_model_ids.clear();
    refresh_models();
    start_model_preview();
    const std::string message = count == 1
                                    ? "Model moved to " + destination.name + "."
                                    : std::to_string(count) + " models moved to " + destination.name + ".";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::select_model(std::uint64_t id)
{
    m_selected_model_id = id;
    m_selected_model_ids.clear();
    if (id != 0)
        m_selected_model_ids.push_back(id);
    refresh_models();
    update_model_view_selection();
}

void PreparePanel::handle_model_pick(ModelPickHit hit, bool additive)
{
    if (m_viewport_tool == ModelViewport::ViewportTool::text_emboss) {
        if (!m_pending_text_emboss || !m_pending_text_emboss_model ||
            hit.model_id != m_pending_text_emboss_model->id || hit.modifier_kind != 0) {
            m_notify("Click a visible face on the selected model.", NoticeKind::information);
            return;
        }
        TextEmbossRequest request = *m_pending_text_emboss;
        std::optional<ModelFile> target_model = std::move(m_pending_text_emboss_model);
        m_pending_text_emboss.reset();
        m_pending_text_emboss_model.reset();
        request.model_id = hit.model_id;
        request.object_index = hit.object_index;
        request.instance_index = hit.instance_index;
        request.surface_position = hit.position;
        request.surface_normal = hit.normal;
        m_viewport_tool = ModelViewport::ViewportTool::none;
        if (m_model_viewport)
            m_model_viewport->set_tool(m_viewport_tool);
        update_viewport_tool_buttons();
        render_brim_ear_controls();
        render_paint_controls();
        start_text_emboss(std::move(request), std::move(target_model));
        return;
    }
    if (m_viewport_tool == ModelViewport::ViewportTool::paint) {
        if (hit.model_id != 0 && hit.modifier_kind == 0 && m_selected_model_ids.size() == 1 &&
            hit.model_id == m_selected_model_id)
            handle_paint_pick(hit);
        return;
    }
    if (m_viewport_tool == ModelViewport::ViewportTool::brim_ears &&
        m_selected_model_ids.size() == 1 && hit.model_id == m_selected_model_id && hit.model_id != 0 &&
        hit.modifier_kind == 0 && hit.instance_index == 0) {
        handle_brim_ear_pick(hit);
        return;
    }
    if (m_viewport_tool == ModelViewport::ViewportTool::measure) {
        handle_measure_pick(hit);
        return;
    }
    if (hit.model_id == 0) {
        m_selected_model_id = 0;
        m_selected_model_ids.clear();
    } else if (additive) {
        const auto found = std::find(m_selected_model_ids.begin(), m_selected_model_ids.end(), hit.model_id);
        if (found == m_selected_model_ids.end()) {
            m_selected_model_ids.push_back(hit.model_id);
            m_selected_model_id = hit.model_id;
        } else {
            m_selected_model_ids.erase(found);
            m_selected_model_id = m_selected_model_ids.empty() ? 0 : m_selected_model_ids.back();
        }
    } else {
        m_selected_model_id = hit.model_id;
        m_selected_model_ids = {hit.model_id};
    }
    refresh_models();
    update_model_view_selection();
}

void PreparePanel::handle_measure_pick(const ModelPickHit& hit)
{
    if (hit.model_id == 0) {
        if (!m_measurement_points.empty()) {
            m_measurement_points.clear();
            update_measurement_view();
        }
        return;
    }
    if (m_measurement_points.size() >= 2)
        m_measurement_points.clear();
    m_measurement_points.push_back(hit);
    update_measurement_view();
}

void PreparePanel::clear_measurements()
{
    m_measurement_points.clear();
    if (m_model_viewport)
        m_model_viewport->set_measurement_points({});
}

void PreparePanel::update_measurement_view()
{
    if (m_model_viewport) {
        std::vector<std::array<double, 3>> positions;
        positions.reserve(m_measurement_points.size());
        for (const ModelPickHit& point : m_measurement_points)
            positions.push_back(point.position);
        m_model_viewport->set_measurement_points(positions);
    }
    if (!m_measurement_text)
        return;
    if (m_measurement_points.empty()) {
        if (m_viewport_tool == ModelViewport::ViewportTool::measure) {
            m_measurement_text->setText("Click a visible surface to place the first measurement point.");
            m_measurement_text->setHidden(false);
        } else {
            m_measurement_text->setHidden(true);
        }
        return;
    }
    const ModelPickHit& first = m_measurement_points.front();
    if (m_measurement_points.size() == 1) {
        m_measurement_text->setText(
            "Point 1: X " + format_number(first.position[0]) + " · Y " + format_number(first.position[1]) +
            " · Z " + format_number(first.position[2]) + " mm. Click a second visible surface.");
        m_measurement_text->setHidden(false);
        return;
    }
    const ModelPickHit& second = m_measurement_points[1];
    const double dx = second.position[0] - first.position[0];
    const double dy = second.position[1] - first.position[1];
    const double dz = second.position[2] - first.position[2];
    const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double dot = std::clamp(first.normal[0] * second.normal[0] + first.normal[1] * second.normal[1] +
                                      first.normal[2] * second.normal[2],
                                  -1.0, 1.0);
    constexpr double radians_to_degrees = 180.0 / 3.14159265358979323846;
    const double angle = std::acos(dot) * radians_to_degrees;
    m_measurement_text->setText("Distance " + format_number(distance) + " mm · ΔX " + format_number(dx) +
                                " mm · ΔY " + format_number(dy) + " mm · ΔZ " + format_number(dz) +
                                " mm · Surface angle " + format_number(angle) + "°");
    m_measurement_text->setHidden(false);
}

void PreparePanel::handle_brim_ear_pick(const ModelPickHit& hit)
{
    if (!m_model_preview_data)
        return;
    const auto transform = std::find_if(
        m_model_preview_data->instance_transforms.begin(), m_model_preview_data->instance_transforms.end(),
        [&](const ModelPreviewInstanceTransform& candidate) {
            return candidate.model_id == hit.model_id && candidate.object_index == hit.object_index &&
                   candidate.instance_index == 0;
        });
    if (transform == m_model_preview_data->instance_transforms.end()) {
        m_notify("Wait for the updated model preview before placing a brim ear.", NoticeKind::information);
        return;
    }
    const std::array<double, 4> local =
        transform_matrix_point(transform->world_to_local, {hit.position[0], hit.position[1], -0.0001});
    if (!std::isfinite(local[3]) || std::abs(local[3]) < 1.0e-12) {
        m_notify("The brim ear position could not be converted to model space.", NoticeKind::error);
        return;
    }
    ModelBrimEarState ear;
    ear.position = {local[0] / local[3], local[1] / local[3], local[2] / local[3]};
    ear.radius = m_brim_ear_radius;
    if (!m_store.add_model_brim_ear(hit.model_id, hit.object_index, ear)) {
        m_notify("The brim ear is invalid, duplicated, or the object already has the maximum number of ears.",
                 NoticeKind::error);
        return;
    }
    refresh_models();
    m_notify("Brim ear added. Set the object's brim type to Painted for slicing.", NoticeKind::success);
}

void PreparePanel::render_brim_ear_controls()
{
    if (!m_brim_ear_controls)
        return;
    m_brim_ear_controls->clear();
    if (m_viewport_tool != ModelViewport::ViewportTool::brim_ears)
        return;

    auto* card = add_container(*m_brim_ear_controls, "brim-ear-card");
    add_text(*card, "Painted brim ears", "brim-ear-title");
    add_text(*card,
             "Click the selected model surface to place first-layer ears. Locations are stored in model space "
             "and move with the model.",
             "brim-ear-help");
    if (m_selected_model_ids.size() != 1 || m_selected_model_id == 0) {
        add_text(*card, "Select exactly one model to edit its painted brim ears.", "brim-ear-help");
        return;
    }
    const std::vector<ModelFile> models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [this](const ModelFile& candidate) {
        return candidate.id == m_selected_model_id;
    });
    if (model == models.end()) {
        add_text(*card, "The selected model is no longer available.", "brim-ear-help");
        return;
    }

    auto* radius_row = add_container(*card, "brim-ear-radius-row");
    add_text(*radius_row, "New ear radius (mm)", "transform-label");
    auto* radius = radius_row->addNew<Wt::WLineEdit>(format_number(m_brim_ear_radius));
    radius->addStyleClass("transform-input brim-ear-radius");
    radius->setAttributeValue("aria-label", "New brim ear radius in millimeters");
    radius->changed().connect([this, radius]() {
        double value = 0.0;
        if (!parse_decimal_in_range(radius->text().toUTF8(), 0.1, 100.0, value)) {
            m_notify("Brim ear radius must be between 0.1 and 100 mm.", NoticeKind::error);
            radius->setText(format_number(m_brim_ear_radius));
            return;
        }
        m_brim_ear_radius = value;
    });

    if (model->objects.empty()) {
        add_text(*card, "Wait for the native object structure before painting brim ears.", "brim-ear-help");
        return;
    }
    for (std::size_t object_index = 0; object_index < model->objects.size(); ++object_index) {
        const ModelObjectState& object = model->objects[object_index];
        auto* group = add_container(*card, "brim-ear-object");
        auto* heading = add_container(*group, "brim-ear-object-heading");
        add_text(*heading,
                 object.name + " · " + std::to_string(object.brim_ears.size()) +
                     (object.brim_ears.size() == 1 ? " ear" : " ears"),
                 "brim-ear-object-name");
        const auto painted = object.config.find("brim_type");
        if (painted == object.config.end() || painted->second != "painted") {
            auto* set_painted = heading->addNew<Wt::WPushButton>("Set painted brim type");
            set_painted->addStyleClass("button button-quiet brim-ear-action");
            set_painted->clicked().connect(
                [this, id = model->id, object_index]() { set_brim_type_painted(id, object_index); });
        }
        if (object.brim_ears.empty()) {
            add_text(*group, "No custom ears on this object.", "brim-ear-help");
            continue;
        }
        for (std::size_t ear_index = 0; ear_index < object.brim_ears.size(); ++ear_index) {
            const ModelBrimEarState& ear = object.brim_ears[ear_index];
            auto* row = add_container(*group, "brim-ear-row");
            add_text(*row,
                     "Ear " + std::to_string(ear_index + 1) + " · radius " + format_number(ear.radius) + " mm",
                     "brim-ear-label");
            auto* remove = row->addNew<Wt::WPushButton>("Remove");
            remove->addStyleClass("button button-quiet brim-ear-action");
            remove->clicked().connect([this, id = model->id, object_index, ear_index]() {
                if (m_store.remove_model_brim_ear(id, object_index, ear_index)) {
                    refresh_models();
                    m_notify("Brim ear removed.", NoticeKind::information);
                }
            });
        }
        auto* clear = group->addNew<Wt::WPushButton>("Clear object ears");
        clear->addStyleClass("button button-quiet brim-ear-action");
        clear->clicked().connect([this, id = model->id, object_index]() {
            if (m_store.clear_model_brim_ears(id, object_index)) {
                refresh_models();
                m_notify("Painted brim ears cleared.", NoticeKind::information);
            }
        });
    }
}

void PreparePanel::update_brim_ear_view()
{
    if (!m_model_viewport)
        return;
    if (m_viewport_tool != ModelViewport::ViewportTool::brim_ears || m_selected_model_ids.size() != 1 ||
        m_selected_model_id == 0 || !m_model_preview_data) {
        m_model_viewport->set_brim_ear_points({});
        return;
    }
    const std::vector<ModelFile> models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [this](const ModelFile& candidate) {
        return candidate.id == m_selected_model_id;
    });
    if (model == models.end()) {
        m_model_viewport->set_brim_ear_points({});
        return;
    }
    std::vector<std::array<double, 3>> world_points;
    for (std::size_t object_index = 0; object_index < model->objects.size(); ++object_index) {
        const ModelObjectState& object = model->objects[object_index];
        if (object.brim_ears.empty())
            continue;
        const auto transform = std::find_if(
            m_model_preview_data->instance_transforms.begin(), m_model_preview_data->instance_transforms.end(),
            [&](const ModelPreviewInstanceTransform& candidate) {
                return candidate.model_id == model->id && candidate.object_index == object_index &&
                       candidate.instance_index == 0;
            });
        if (transform == m_model_preview_data->instance_transforms.end())
            continue;
        for (const ModelBrimEarState& ear : object.brim_ears) {
            const std::array<double, 4> world =
                transform_matrix_point(transform->local_to_world, ear.position);
            if (!std::isfinite(world[3]) || std::abs(world[3]) < 1.0e-12)
                continue;
            world_points.push_back({world[0] / world[3], world[1] / world[3], world[2] / world[3]});
        }
    }
    m_model_viewport->set_brim_ear_points(world_points);
}

void PreparePanel::configure_paint_action_combo()
{
    if (!m_paint_action_combo)
        return;
    m_paint_action_combo->clear();
    switch (m_paint_kind) {
    case ModelPaintKind::support:
    case ModelPaintKind::seam:
        m_paint_action_combo->addItem("Enforce");
        m_paint_action_combo->addItem("Block");
        m_paint_action_combo->addItem("Erase");
        break;
    case ModelPaintKind::fuzzy_skin:
    case ModelPaintKind::filament:
        m_paint_action_combo->addItem(m_paint_kind == ModelPaintKind::filament ? "Paint filament" : "Paint");
        m_paint_action_combo->addItem("Erase");
        break;
    }
    m_paint_action_combo->setCurrentIndex(0);
    m_paint_action = 0;
}

void PreparePanel::render_paint_controls()
{
    if (!m_paint_controls)
        return;
    m_paint_controls->clear();
    m_paint_kind_combo = nullptr;
    m_paint_action_combo = nullptr;
    m_paint_tool_combo = nullptr;
    m_paint_filament_slot = nullptr;
    m_paint_radius = nullptr;
    m_paint_fill_angle = nullptr;
    m_paint_planar_offset = nullptr;
    m_paint_planar_connected_check = nullptr;
    m_paint_overhang_check = nullptr;
    m_paint_overhang_angle = nullptr;
    if (m_viewport_tool != ModelViewport::ViewportTool::paint)
        return;

    auto* card = add_container(*m_paint_controls, "paint-card");
    add_text(*card, "Facet painting", "paint-title");
    add_text(*card,
             "Click or drag a visible model surface to apply a native OrcaSlicer paint state.",
             "paint-help");
    if (m_selected_model_ids.size() != 1 || m_selected_model_id == 0) {
        add_text(*card, "Select exactly one model to paint its facets.", "paint-help");
        return;
    }

    auto* kind_row = add_container(*card, "paint-row");
    add_text(*kind_row, "Paint kind", "transform-label");
    m_paint_kind_combo = kind_row->addNew<Wt::WComboBox>();
    m_paint_kind_combo->addStyleClass("profile-combo paint-kind-combo");
    m_paint_kind_combo->addItem("Support");
    m_paint_kind_combo->addItem("Seam");
    m_paint_kind_combo->addItem("Fuzzy skin");
    m_paint_kind_combo->addItem("Filament color");
    m_paint_kind_combo->setCurrentIndex(static_cast<int>(m_paint_kind) - 1);
    m_paint_kind_combo->changed().connect([this]() {
        const int index = m_paint_kind_combo->currentIndex();
        if (index < 0 || index >= 4)
            return;
        m_paint_kind = static_cast<ModelPaintKind>(index + 1);
        configure_paint_action_combo();
        if (m_paint_filament_slot)
            m_paint_filament_slot->setEnabled(m_paint_kind == ModelPaintKind::filament);
    });

    auto* action_row = add_container(*card, "paint-row");
    add_text(*action_row, "Action", "transform-label");
    m_paint_action_combo = action_row->addNew<Wt::WComboBox>();
    m_paint_action_combo->addStyleClass("profile-combo paint-action-combo");
    configure_paint_action_combo();
    m_paint_action_combo->changed().connect([this]() {
        m_paint_action = std::max(0, m_paint_action_combo->currentIndex());
    });

    auto* tool_row = add_container(*card, "paint-row");
    add_text(*tool_row, "Paint tool", "transform-label");
    m_paint_tool_combo = tool_row->addNew<Wt::WComboBox>();
    m_paint_tool_combo->addStyleClass("profile-combo paint-tool-combo");
    m_paint_tool_combo->addItem("Smart fill");
    m_paint_tool_combo->addItem("Planar fill");
    m_paint_tool_combo->addItem("Brush stroke");
    m_paint_tool_combo->setCurrentIndex(std::clamp(m_paint_tool_mode, 0, 2));
    m_paint_tool_combo->changed().connect([this]() {
        m_paint_tool_mode = std::clamp(m_paint_tool_combo->currentIndex(), 0, 2);
        if (m_paint_radius)
            m_paint_radius->setEnabled(m_paint_tool_mode == 2);
        if (m_paint_fill_angle)
            m_paint_fill_angle->setEnabled(m_paint_tool_mode == 0);
        if (m_paint_planar_offset)
            m_paint_planar_offset->setEnabled(m_paint_tool_mode == 1);
        if (m_paint_planar_connected_check)
            m_paint_planar_connected_check->setEnabled(m_paint_tool_mode == 1);
        if (m_model_viewport)
            m_model_viewport->set_paint_brush(m_paint_tool_mode == 2);
    });

    auto* radius_row = add_container(*card, "paint-row");
    add_text(*radius_row, "Brush radius (mm)", "transform-label");
    m_paint_radius = radius_row->addNew<Wt::WLineEdit>(format_number(m_paint_brush_radius));
    m_paint_radius->addStyleClass("transform-input paint-brush-radius");
    m_paint_radius->setAttributeValue("aria-label", "Paint brush radius in millimeters");
    m_paint_radius->setEnabled(m_paint_tool_mode == 2);
    m_paint_radius->changed().connect([this]() {
        double radius = 0.0;
        if (!parse_decimal_in_range(m_paint_radius->text().toUTF8(), 0.4, 8.0, radius)) {
            m_notify("Brush radius must be between 0.4 and 8 mm.", NoticeKind::error);
            m_paint_radius->setText(format_number(m_paint_brush_radius));
            return;
        }
        m_paint_brush_radius = radius;
    });

    auto* fill_angle_row = add_container(*card, "paint-row");
    add_text(*fill_angle_row, "Fill angle (deg)", "transform-label");
    m_paint_fill_angle = fill_angle_row->addNew<Wt::WLineEdit>(format_number(m_paint_fill_angle_degrees));
    m_paint_fill_angle->addStyleClass("transform-input paint-fill-angle");
    m_paint_fill_angle->setAttributeValue("aria-label", "Smart fill maximum facet angle in degrees");
    m_paint_fill_angle->setEnabled(m_paint_tool_mode == 0);
    m_paint_fill_angle->changed().connect([this]() {
        double angle = 0.0;
        if (!parse_decimal_in_range(m_paint_fill_angle->text().toUTF8(), 0.0, 90.0, angle)) {
            m_notify("Fill angle must be between 0 and 90 degrees.", NoticeKind::error);
            m_paint_fill_angle->setText(format_number(m_paint_fill_angle_degrees));
            return;
        }
        m_paint_fill_angle_degrees = angle;
    });

    auto* planar_row = add_container(*card, "paint-row");
    add_text(*planar_row, "Planar offset (mm)", "transform-label");
    m_paint_planar_offset =
        planar_row->addNew<Wt::WLineEdit>(format_number(m_paint_planar_offset_mm));
    m_paint_planar_offset->addStyleClass("transform-input paint-planar-offset");
    m_paint_planar_offset->setAttributeValue(
        "aria-label", "Planar fill distance from the clicked plane in millimeters");
    m_paint_planar_offset->setEnabled(m_paint_tool_mode == 1);
    m_paint_planar_offset->changed().connect([this]() {
        double offset = 0.0;
        if (!parse_decimal_in_range(m_paint_planar_offset->text().toUTF8(), 0.0, 10.0, offset)) {
            m_notify("Planar fill offset must be between 0 and 10 mm.", NoticeKind::error);
            m_paint_planar_offset->setText(format_number(m_paint_planar_offset_mm));
            return;
        }
        m_paint_planar_offset_mm = offset;
    });

    m_paint_planar_connected_check =
        card->addNew<Wt::WCheckBox>("Planar fill stays connected to the clicked face");
    m_paint_planar_connected_check->addStyleClass("travel-toggle paint-planar-connected");
    m_paint_planar_connected_check->setChecked(m_paint_planar_connected);
    m_paint_planar_connected_check->setEnabled(m_paint_tool_mode == 1);
    m_paint_planar_connected_check->changed().connect([this]() {
        m_paint_planar_connected = m_paint_planar_connected_check->isChecked();
    });

    auto* overhang_row = add_container(*card, "paint-row");
    m_paint_overhang_check = overhang_row->addNew<Wt::WCheckBox>("Overhang only");
    m_paint_overhang_check->addStyleClass("travel-toggle paint-overhang-toggle");
    m_paint_overhang_check->setChecked(m_paint_overhang_only);
    m_paint_overhang_check->changed().connect([this]() {
        m_paint_overhang_only = m_paint_overhang_check->isChecked();
        if (m_paint_overhang_angle)
            m_paint_overhang_angle->setEnabled(m_paint_overhang_only);
    });
    m_paint_overhang_angle = overhang_row->addNew<Wt::WLineEdit>(format_number(m_paint_overhang_angle_degrees));
    m_paint_overhang_angle->addStyleClass("transform-input paint-overhang-angle");
    m_paint_overhang_angle->setAttributeValue("aria-label", "Overhang threshold angle in degrees");
    m_paint_overhang_angle->setEnabled(m_paint_overhang_only);
    m_paint_overhang_angle->changed().connect([this]() {
        double angle = 0.0;
        if (!parse_decimal_in_range(m_paint_overhang_angle->text().toUTF8(), 0.0, 90.0, angle)) {
            m_notify("Overhang angle must be between 0 and 90 degrees.", NoticeKind::error);
            m_paint_overhang_angle->setText(format_number(m_paint_overhang_angle_degrees));
            return;
        }
        m_paint_overhang_angle_degrees = angle;
    });

    auto* slot_row = add_container(*card, "paint-row");
    add_text(*slot_row, "Filament slot", "transform-label");
    m_paint_filament_slot = slot_row->addNew<Wt::WLineEdit>(std::to_string(m_paint_filament_slot_value));
    m_paint_filament_slot->addStyleClass("transform-input paint-filament-slot");
    m_paint_filament_slot->setAttributeValue("aria-label", "Target filament slot");
    m_paint_filament_slot->setEnabled(m_paint_kind == ModelPaintKind::filament);
    m_paint_filament_slot->changed().connect([this]() {
        int slot = 0;
        if (parse_whole_number(m_paint_filament_slot->text().toUTF8(), 1, 32, slot)) {
            m_paint_filament_slot_value = slot;
        } else {
            m_notify("Filament paint slot must be a whole number from 1 to 32.", NoticeKind::error);
            m_paint_filament_slot->setText(std::to_string(m_paint_filament_slot_value));
        }
    });

    if (m_model_paint_running || !m_model_paint_status.empty()) {
        auto* status = add_text(*card,
                                m_model_paint_status.empty() ? "Painting the selected surface..." : m_model_paint_status,
                                "model-arrange-status paint-status");
        if (m_model_paint_status_kind == NoticeKind::error)
            status->addStyleClass("model-arrange-status-error");
        else if (m_model_paint_status_kind == NoticeKind::success)
            status->addStyleClass("model-arrange-status-success");
    }
}

void PreparePanel::handle_paint_pick(const ModelPickHit& hit)
{
    start_model_paint({hit});
}

void PreparePanel::handle_paint_brush(const std::vector<ModelPickHit>& hits)
{
    std::vector<ModelPickHit> filtered;
    filtered.reserve(hits.size());
    for (const ModelPickHit& hit : hits) {
        if (hit.model_id == m_selected_model_id && hit.model_id != 0 && hit.modifier_kind == 0)
            filtered.push_back(hit);
    }
    if (!filtered.empty())
        start_model_paint(filtered);
}

void PreparePanel::start_model_paint(const std::vector<ModelPickHit>& hits)
{
    if (!ModelPaintJob::available()) {
        m_notify("This web build does not include the native facet painting engine.", NoticeKind::error);
        return;
    }
    if (m_model_paint_running || m_model_paint_job.running()) {
        m_notify("Wait for the current paint operation to finish.", NoticeKind::information);
        return;
    }
    if (hits.empty() || m_selected_model_ids.size() != 1 || m_selected_model_id == 0 ||
        hits.front().model_id != m_selected_model_id || hits.front().modifier_kind != 0) {
        m_notify("Click a surface on the selected model to paint its facets.", NoticeKind::information);
        return;
    }

    const int action_index = m_paint_action_combo ? m_paint_action_combo->currentIndex() : m_paint_action;
    int paint_state = 0;
    if (m_paint_kind == ModelPaintKind::filament) {
        int slot = 0;
        if (!parse_whole_number(m_paint_filament_slot ? m_paint_filament_slot->text().toUTF8()
                                                        : std::to_string(m_paint_filament_slot_value),
                                1, 32, slot)) {
            m_notify("Filament paint slot must be a whole number from 1 to 32.", NoticeKind::error);
            return;
        }
        m_paint_filament_slot_value = slot;
        paint_state = action_index == 0 ? slot : 0;
    } else if (m_paint_kind == ModelPaintKind::fuzzy_skin) {
        paint_state = action_index == 0 ? 1 : 0;
    } else {
        paint_state = action_index == 0 ? 1 : action_index == 1 ? 2 : 0;
    }

    int tool_mode = m_paint_tool_combo ? std::clamp(m_paint_tool_combo->currentIndex(), 0, 2) : m_paint_tool_mode;
    m_paint_tool_mode = tool_mode;
    double brush_radius = m_paint_brush_radius;
    if (tool_mode == 2 && m_paint_radius &&
        !parse_decimal_in_range(m_paint_radius->text().toUTF8(), 0.4, 8.0, brush_radius)) {
        m_notify("Brush radius must be between 0.4 and 8 mm.", NoticeKind::error);
        return;
    }
    double fill_angle = m_paint_fill_angle_degrees;
    if (m_paint_fill_angle &&
        !parse_decimal_in_range(m_paint_fill_angle->text().toUTF8(), 0.0, 90.0, fill_angle)) {
        m_notify("Fill angle must be between 0 and 90 degrees.", NoticeKind::error);
        return;
    }
    m_paint_fill_angle_degrees = fill_angle;
    double planar_offset = m_paint_planar_offset_mm;
    if (tool_mode == 1 && m_paint_planar_offset &&
        !parse_decimal_in_range(m_paint_planar_offset->text().toUTF8(), 0.0, 10.0, planar_offset)) {
        m_notify("Planar fill offset must be between 0 and 10 mm.", NoticeKind::error);
        return;
    }
    m_paint_planar_offset_mm = planar_offset;
    const bool planar_connected = m_paint_planar_connected_check
                                      ? m_paint_planar_connected_check->isChecked()
                                      : m_paint_planar_connected;
    m_paint_planar_connected = planar_connected;
    const bool overhang_only = m_paint_overhang_check ? m_paint_overhang_check->isChecked()
                                                       : m_paint_overhang_only;
    m_paint_overhang_only = overhang_only;
    double overhang_angle = m_paint_overhang_angle_degrees;
    if (overhang_only && m_paint_overhang_angle &&
        !parse_decimal_in_range(m_paint_overhang_angle->text().toUTF8(), 0.0, 90.0, overhang_angle)) {
        m_notify("Overhang angle must be between 0 and 90 degrees.", NoticeKind::error);
        return;
    }
    m_paint_overhang_angle_degrees = overhang_angle;

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    const auto model = std::find_if(models.begin(), models.end(), [&](const ModelFile& candidate) {
        return candidate.id == hits.front().model_id;
    });
    if (model == models.end() || !model->structure_resolved) {
        m_notify("Wait for the updated model preview before painting.", NoticeKind::information);
        return;
    }

    ModelPaintRequest request;
    request.model_id = hits.front().model_id;
    request.mode = tool_mode == 2 ? ModelPaintMode::brush
                                  : (tool_mode == 1 ? ModelPaintMode::planar_fill
                                                    : ModelPaintMode::fill);
    request.kind = m_paint_kind;
    request.paint_state = paint_state;
    request.fill_angle_degrees = static_cast<float>(std::clamp(fill_angle, 0.0, 90.0));
    request.planar_fill_offset_mm = static_cast<float>(std::clamp(planar_offset, 0.0, 10.0));
    request.planar_fill_connected = planar_connected;
    request.overhang_only = overhang_only;
    request.overhang_threshold_degrees = static_cast<float>(std::clamp(overhang_angle, 0.0, 90.0));
    request.brush_radius_mm = static_cast<float>(std::clamp(brush_radius, 0.4, 8.0));
    request.samples.reserve(hits.size());
    for (const ModelPickHit& hit : hits) {
        if (hit.model_id != request.model_id || hit.modifier_kind != 0 ||
            hit.object_index >= model->objects.size() ||
            hit.part_index >= model->objects[hit.object_index].parts.size() ||
            hit.instance_index >= model->objects[hit.object_index].instances.size())
            continue;
        request.samples.push_back({hit.object_index, hit.instance_index, hit.part_index, hit.triangle_index,
                                   hit.position, hit.camera_position});
    }
    if (request.samples.empty()) {
        m_notify("Wait for the updated model preview before painting.", NoticeKind::information);
        return;
    }
    const ModelPaintRequest::Sample& first = request.samples.front();
    request.object_index = first.object_index;
    request.instance_index = first.instance_index;
    request.part_index = first.part_index;
    request.triangle_index = first.triangle_index;
    request.hit_position = first.hit_position;
    request.camera_position = first.camera_position;

    const std::uint64_t generation = ++m_model_paint_generation;
    m_model_paint_plate_id = plate_id;
    m_model_paint_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_paint_model_id = request.model_id;
    m_model_paint_running = true;
    m_model_paint_status =
        request.mode == ModelPaintMode::brush
            ? "Painting the brush stroke..."
            : (request.mode == ModelPaintMode::planar_fill ? "Painting the selected plane..."
                                                           : "Painting the selected surface...");
    m_model_paint_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_paint_job.start(
        *model, request, m_store.root(), "paint-" + std::to_string(generation),
        [this, alive, session_id, generation, updates](ModelPaintResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_model_paint(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_model_paint_running = false;
        m_model_paint_status = "A facet-paint operation is already running.";
        m_model_paint_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_paint_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_model_paint(std::uint64_t generation, ModelPaintResult result)
{
    if (generation != m_model_paint_generation)
        return;
    m_model_paint_running = false;
    const auto remove_output = [&result]() {
        if (result.path.empty())
            return;
        std::error_code error;
        std::filesystem::remove(result.path, error);
    };
    if (!result.success) {
        remove_output();
        m_model_paint_status = result.error.empty() ? "The selected facet could not be painted." : result.error;
        m_model_paint_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_paint_status.c_str(), NoticeKind::error);
        return;
    }
    if (!result.modified) {
        m_model_paint_status = "The selected surface already uses that paint state.";
        m_model_paint_status_kind = NoticeKind::information;
        refresh_models();
        m_notify(m_model_paint_status.c_str(), NoticeKind::information);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    const std::vector<ModelFile> current = active_plate == m_model_paint_plate_id
                                               ? m_store.models_for_plate(active_plate)
                                               : std::vector<ModelFile>{};
    const bool model_still_present = std::any_of(current.begin(), current.end(), [this](const ModelFile& model) {
        return model.id == m_model_paint_model_id;
    });
    if (active_plate != m_model_paint_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_paint_input_fingerprint || !model_still_present) {
        remove_output();
        m_model_paint_status = "The model or plate changed while painting. Paint the facet again.";
        m_model_paint_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_paint_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<DerivedModelSource> sources;
    sources.push_back({result.path, result.client_name, "model/3mf", result.bytes});
    const auto replacements = m_store.replace_model_with_derived_sources(m_model_paint_model_id,
                                                                         std::move(sources));
    if (!replacements || replacements->size() != 1) {
        remove_output();
        m_model_paint_status = "The painted model could not be added to the project.";
        m_model_paint_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_paint_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t replacement_id = replacements->front().id;
    m_selected_model_id = replacement_id;
    m_selected_model_ids = {replacement_id};
    m_model_paint_status.clear();
    m_model_paint_model_id = 0;
    refresh_models();
    start_model_preview();
    m_notify("Facet paint applied and saved to the native model.", NoticeKind::success);
}

void PreparePanel::set_brim_type_painted(std::uint64_t model_id, std::size_t object_index)
{
    NativeOverrideMap config = m_store.model_object_config(model_id, object_index).value_or(NativeOverrideMap{});
    if (config["brim_type"] == "painted") {
        m_notify("This object already uses the Painted brim type.", NoticeKind::information);
        return;
    }
    config["brim_type"] = "painted";
    if (!m_store.set_model_object_config(model_id, object_index, std::move(config))) {
        m_notify("The object brim type could not be updated.", NoticeKind::error);
        return;
    }
    refresh_models();
    m_notify("Object brim type set to Painted.", NoticeKind::success);
}

void PreparePanel::update_model_view_selection()
{
    const bool transform_tool = m_viewport_tool == ModelViewport::ViewportTool::move ||
                                m_viewport_tool == ModelViewport::ViewportTool::rotate ||
                                m_viewport_tool == ModelViewport::ViewportTool::scale;
    if (m_selected_model_ids.empty() && transform_tool)
        m_viewport_tool = ModelViewport::ViewportTool::none;
    if (m_viewport_tool == ModelViewport::ViewportTool::brim_ears && m_selected_model_ids.size() != 1)
        m_viewport_tool = ModelViewport::ViewportTool::none;
    if (m_viewport_tool == ModelViewport::ViewportTool::paint && m_selected_model_ids.size() != 1)
        m_viewport_tool = ModelViewport::ViewportTool::none;
    if (m_viewport_tool == ModelViewport::ViewportTool::text_emboss &&
        (!m_pending_text_emboss_model || m_selected_model_ids.size() != 1 ||
         m_selected_model_id != m_pending_text_emboss_model->id)) {
        m_pending_text_emboss.reset();
        m_pending_text_emboss_model.reset();
        m_viewport_tool = ModelViewport::ViewportTool::none;
        if (m_text_emboss_button)
            m_text_emboss_button->enable();
        if (m_text_emboss_status)
            m_text_emboss_status->setText("Surface text placement was canceled because the selection changed.");
    }
    if (m_model_viewport) {
        m_model_viewport->set_selection(m_selected_model_id, m_selected_model_ids);
        m_model_viewport->set_tool(m_viewport_tool);
        m_model_viewport->set_paint_brush(m_viewport_tool == ModelViewport::ViewportTool::paint &&
                                          m_paint_tool_mode == 2);
    }
    update_viewport_tool_buttons();
    render_brim_ear_controls();
    update_brim_ear_view();
    render_paint_controls();
    if (!m_model_selection_stats)
        return;
    if (!m_model_preview_data || m_selected_model_id == 0) {
        m_model_selection_stats->setHidden(true);
        return;
    }
    const auto range = std::find_if(
        m_model_preview_data->model_ranges.begin(), m_model_preview_data->model_ranges.end(),
        [this](const ModelPreviewRange& candidate) { return candidate.model_id == m_selected_model_id; });
    const auto models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(),
                                    [this](const ModelFile& candidate) { return candidate.id == m_selected_model_id; });
    if (range == m_model_preview_data->model_ranges.end() || model == models.end()) {
        m_model_selection_stats->setHidden(true);
        return;
    }
    if (range->vertex_count == 0) {
        m_model_selection_stats->setText(model->client_name + " · hidden in this view");
    } else {
        const std::size_t triangles = range->vertex_count / 3;
        const std::string summary = model->client_name + " · " +
                                    format_number(range->maximum[0] - range->minimum[0]) + " × " +
                                    format_number(range->maximum[1] - range->minimum[1]) + " × " +
                                    format_number(range->maximum[2] - range->minimum[2]) + " mm · " +
                                    std::to_string(triangles) +
                                    (triangles == 1 ? " triangle" : " triangles");
        m_model_selection_stats->setText(summary);
    }
    m_model_selection_stats->setHidden(false);
}

void PreparePanel::toggle_viewport_tool(ModelViewport::ViewportTool tool)
{
    if (m_pending_text_emboss && tool != ModelViewport::ViewportTool::text_emboss) {
        m_pending_text_emboss.reset();
        m_pending_text_emboss_model.reset();
        if (m_text_emboss_button)
            m_text_emboss_button->enable();
        if (m_text_emboss_status)
            m_text_emboss_status->setText("Surface text placement was canceled.");
    }
    const bool needs_selection = tool == ModelViewport::ViewportTool::move ||
                                 tool == ModelViewport::ViewportTool::rotate ||
                                 tool == ModelViewport::ViewportTool::scale;
    if (needs_selection && m_selected_model_ids.empty()) {
        m_notify("Select one or more models before enabling a transform tool.", NoticeKind::information);
        return;
    }
    if (tool == ModelViewport::ViewportTool::brim_ears && m_selected_model_ids.size() != 1) {
        m_notify("Select exactly one model before enabling Brim ears.", NoticeKind::information);
        return;
    }
    if (tool == ModelViewport::ViewportTool::paint && m_selected_model_ids.size() != 1) {
        m_notify("Select exactly one model before enabling facet painting.", NoticeKind::information);
        return;
    }
    const bool was_measure = m_viewport_tool == ModelViewport::ViewportTool::measure;
    m_viewport_tool = m_viewport_tool == tool ? ModelViewport::ViewportTool::none : tool;
    if (m_model_viewport)
        m_model_viewport->set_tool(m_viewport_tool);
    if (m_model_viewport)
        m_model_viewport->set_paint_brush(m_viewport_tool == ModelViewport::ViewportTool::paint &&
                                          m_paint_tool_mode == 2);
    if (was_measure && m_viewport_tool != ModelViewport::ViewportTool::measure)
        clear_measurements();
    update_viewport_tool_buttons();
    update_measurement_view();
    render_brim_ear_controls();
    update_brim_ear_view();
    render_paint_controls();
}

void PreparePanel::update_viewport_tool_buttons()
{
    const auto update_button = [this](Wt::WPushButton* button, ModelViewport::ViewportTool tool) {
        if (!button)
            return;
        if (m_viewport_tool == tool)
            button->addStyleClass("active");
        else
            button->removeStyleClass("active");
        button->setAttributeValue("aria-pressed", m_viewport_tool == tool ? "true" : "false");
    };
    update_button(m_move_tool_button, ModelViewport::ViewportTool::move);
    update_button(m_rotate_tool_button, ModelViewport::ViewportTool::rotate);
    update_button(m_scale_tool_button, ModelViewport::ViewportTool::scale);
    update_button(m_measure_tool_button, ModelViewport::ViewportTool::measure);
    update_button(m_lay_on_face_tool_button, ModelViewport::ViewportTool::lay_on_face);
    update_button(m_brim_ears_tool_button, ModelViewport::ViewportTool::brim_ears);
    update_button(m_paint_tool_button, ModelViewport::ViewportTool::paint);
    if (m_viewport_help) {
        const char* help = "Click to select / drag to orbit / scroll to zoom";
        if (m_viewport_tool == ModelViewport::ViewportTool::move)
            help = "Drag to move / Shift locks an axis / Alt-drag to orbit / scroll to zoom";
        else if (m_viewport_tool == ModelViewport::ViewportTool::rotate)
            help = "Drag to rotate on Z / Shift snaps 15 degrees / Alt-drag to orbit";
        else if (m_viewport_tool == ModelViewport::ViewportTool::scale)
            help = "Drag radially to scale / Shift snaps 5 percent / Alt-drag to orbit";
        else if (m_viewport_tool == ModelViewport::ViewportTool::measure)
            help = "Click two surfaces to measure / drag to orbit / scroll to zoom";
        else if (m_viewport_tool == ModelViewport::ViewportTool::lay_on_face)
            help = "Click a visible face to lay it on the bed / drag to orbit / scroll to zoom";
        else if (m_viewport_tool == ModelViewport::ViewportTool::brim_ears)
            help = "Click the selected model to add a brim ear / drag empty space to orbit";
        else if (m_viewport_tool == ModelViewport::ViewportTool::paint)
            help = "Click a visible surface to paint its connected region / drag empty space to orbit";
        m_viewport_help->setText(help);
    }
}

void PreparePanel::set_model_batch_selected(std::uint64_t id, bool selected)
{
    const auto found = std::find(m_selected_model_ids.begin(), m_selected_model_ids.end(), id);
    if (selected) {
        if (found == m_selected_model_ids.end())
            m_selected_model_ids.push_back(id);
    } else if (found != m_selected_model_ids.end()) {
        m_selected_model_ids.erase(found);
    }
    if (!m_model_boolean_running)
        m_model_boolean_status.clear();
    update_model_batch_controls(m_store.models_for_plate(m_store.active_plate_id()));
    update_model_view_selection();
}

void PreparePanel::select_all_models()
{
    const auto models = m_store.models_for_plate(m_store.active_plate_id());
    m_selected_model_ids.clear();
    m_selected_model_ids.reserve(models.size());
    for (const ModelFile& model : models)
        m_selected_model_ids.push_back(model.id);
    if (!m_model_boolean_running)
        m_model_boolean_status.clear();
    refresh_models();
    update_model_view_selection();
}

void PreparePanel::clear_model_selection()
{
    m_selected_model_ids.clear();
    if (!m_model_boolean_running)
        m_model_boolean_status.clear();
    refresh_models();
    update_model_view_selection();
}

void PreparePanel::duplicate_model(std::uint64_t id)
{
    const auto models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == models.end()) {
        m_notify("The model to duplicate is no longer available.", NoticeKind::error);
        return;
    }
    auto copies = m_store.duplicate_models({{id, duplicate_transform(*model, m_model_preview_data)}});
    if (!copies || copies->size() != 1) {
        m_notify("The model could not be duplicated.", NoticeKind::error);
        return;
    }
    m_selected_model_id = (*copies)[0].id;
    m_selected_model_ids = {m_selected_model_id};
    refresh_models();
    start_model_preview();
    m_notify("Model duplicated.", NoticeKind::success);
}

void PreparePanel::duplicate_selected_models()
{
    if (m_selected_model_ids.empty())
        return;
    const auto models = m_store.models();
    std::vector<ModelDuplicateRequest> requests;
    requests.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
            return candidate.id == id;
        });
        if (model == models.end()) {
            m_notify("One or more selected models are no longer available.", NoticeKind::error);
            refresh_models();
            return;
        }
        requests.push_back({id, duplicate_transform(*model, m_model_preview_data)});
    }

    auto copies = m_store.duplicate_models(requests);
    if (!copies || copies->size() != requests.size()) {
        m_notify("The selected models could not be duplicated.", NoticeKind::error);
        return;
    }
    m_selected_model_ids.clear();
    for (const ModelFile& copy : *copies)
        m_selected_model_ids.push_back(copy.id);
    m_selected_model_id = copies->back().id;
    refresh_models();
    start_model_preview();
    const std::string message = copies->size() == 1
                                    ? "Model duplicated."
                                    : std::to_string(copies->size()) + " models duplicated in one step.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::copy_selected_models()
{
    if (m_selected_model_ids.empty())
        return;
    const std::size_t count = m_selected_model_ids.size();
    if (!m_store.copy_models(m_selected_model_ids)) {
        m_notify("The selected models could not be copied.", NoticeKind::error);
        return;
    }
    m_clipboard_paste_count = 0;
    update_model_batch_controls(m_store.models_for_plate(m_store.active_plate_id()));
    const std::string message = count == 1 ? "Model copied." : std::to_string(count) + " models copied.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::cut_selected_models()
{
    if (m_selected_model_ids.empty())
        return;
    const auto ids = m_selected_model_ids;
    if (!m_store.cut_models(ids)) {
        m_notify("The selected models could not be cut.", NoticeKind::error);
        return;
    }
    if (std::find(ids.begin(), ids.end(), m_selected_model_id) != ids.end())
        m_selected_model_id = 0;
    m_selected_model_ids.clear();
    m_clipboard_paste_count = 0;
    refresh_models();
    start_model_preview();
    const std::string message = ids.size() == 1
                                    ? "Model cut. Paste it to add it back."
                                    : std::to_string(ids.size()) + " models cut. Paste them to add them back.";
    m_notify(message.c_str(), NoticeKind::information);
}

void PreparePanel::paste_models()
{
    const auto clipboard = m_store.clipboard_models();
    if (clipboard.empty())
        return;

    ++m_clipboard_paste_count;
    std::vector<ModelTransform> transforms;
    transforms.reserve(clipboard.size());
    for (const ModelFile& source : clipboard) {
        ModelFile offset_source = source;
        offset_source.transform.x_mm += 10.0 * static_cast<double>(m_clipboard_paste_count - 1);
        transforms.push_back(duplicate_transform(offset_source, m_model_preview_data));
    }

    auto copies = m_store.paste_models(transforms);
    if (!copies || copies->size() != clipboard.size()) {
        --m_clipboard_paste_count;
        m_notify("The copied models could not be pasted.", NoticeKind::error);
        return;
    }
    m_selected_model_ids.clear();
    for (const ModelFile& copy : *copies)
        m_selected_model_ids.push_back(copy.id);
    m_selected_model_id = copies->back().id;
    refresh_models();
    start_model_preview();
    const std::string message = copies->size() == 1
                                    ? "Model pasted."
                                    : std::to_string(copies->size()) + " models pasted in one step.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::undo_models()
{
    if (!m_store.undo())
        return;
    refresh_models();
    start_model_preview();
    m_notify("Project change undone.", NoticeKind::information);
}

void PreparePanel::redo_models()
{
    if (!m_store.redo())
        return;
    refresh_models();
    start_model_preview();
    m_notify("Project change restored.", NoticeKind::information);
}

void PreparePanel::arrange_models()
{
    if (!ModelArrangeJob::available()) {
        if (m_store.models_for_plate(m_store.active_plate_id()).empty())
            return;
        const auto plates = m_store.plates();
        const auto active = std::find_if(plates.begin(), plates.end(), [&](const ModelPlate& plate) {
            return plate.id == m_store.active_plate_id();
        });
        if (active != plates.end() && active->settings.locked) {
            m_notify("Unlock the build plate before auto-arranging its models.", NoticeKind::error);
            return;
        }
        m_store.reset_transforms_for_plate(m_store.active_plate_id());
        refresh_models();
        start_model_preview();
        m_notify("Model transforms cleared for automatic arrangement.", NoticeKind::information);
        return;
    }
    if (m_model_arrange_running || m_model_arrange_job.running()) {
        m_notify("Wait for the current arrangement to finish.", NoticeKind::information);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    if (models.empty()) {
        m_notify("Add at least one model before arranging the build plate.", NoticeKind::error);
        return;
    }
    const auto plates = m_store.plates();
    const auto active = std::find_if(plates.begin(), plates.end(), [&](const ModelPlate& plate) {
        return plate.id == plate_id;
    });
    if (active != plates.end() && active->settings.locked) {
        m_notify("Unlock the build plate before auto-arranging its models.", NoticeKind::error);
        return;
    }

    ModelArrangeRequest request;
    request.plate_id = plate_id;
    request.profiles = m_settings.snapshot();
    request.plate_settings = active == plates.end() ? PlateSettings{} : active->settings;
    request.model_ids.reserve(models.size());
    for (const ModelFile& model : models)
        request.model_ids.push_back(model.id);

    const std::uint64_t generation = ++m_model_arrange_generation;
    m_model_arrange_plate_id = plate_id;
    m_model_arrange_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_arrange_running = true;
    m_model_arrange_status = "Arranging " + std::to_string(models.size()) +
                             (models.size() == 1 ? " model..." : " models...");
    m_model_arrange_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_arrange_job.start(
        models, request,
        [this, alive, session_id, generation, updates](ModelArrangeResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_model_arrange(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_model_arrange_running = false;
        m_model_arrange_status = "An arrangement is already running.";
        m_model_arrange_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_model_arrange(std::uint64_t generation, ModelArrangeResult result)
{
    if (generation != m_model_arrange_generation)
        return;
    m_model_arrange_running = false;
    if (!result.success) {
        m_model_arrange_status = result.error.empty() ? "The models could not be arranged on the build plate."
                                                      : result.error;
        m_model_arrange_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    if (active_plate != m_model_arrange_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_arrange_input_fingerprint) {
        m_model_arrange_status = "The model or plate changed while arranging. Arrange the plate again.";
        m_model_arrange_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<ModelInstanceArrangementUpdate> updates;
    updates.reserve(result.placements.size());
    for (const ModelArrangePlacement& placement : result.placements) {
        updates.push_back({placement.model_id, placement.object_index, placement.instance_index,
                           placement.offset_x_mm, placement.offset_y_mm, placement.rotation_z_degrees});
    }
    if (updates.empty() || !m_store.set_model_instance_arrangements(updates)) {
        m_model_arrange_status = "The arranged positions could not be applied to the project.";
        m_model_arrange_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
        return;
    }

    m_model_arrange_plate_id = active_plate;
    m_model_arrange_input_fingerprint = m_store.slice_fingerprint(active_plate);
    m_model_arrange_status = updates.size() == 1
                                 ? "Arranged 1 printable instance on the build plate."
                                 : "Arranged " + std::to_string(updates.size()) +
                                       " printable instances on the build plate.";
    m_model_arrange_status_kind = NoticeKind::success;
    refresh_models();
    start_model_preview();
    m_notify(m_model_arrange_status.c_str(), NoticeKind::success);
}

void PreparePanel::fill_bed()
{
    if (!ModelArrangeJob::available()) {
        m_notify("Native bed filling is unavailable in this web build.", NoticeKind::error);
        return;
    }
    if (m_model_arrange_running || m_model_arrange_job.running()) {
        m_notify("Wait for the current arrangement to finish.", NoticeKind::information);
        return;
    }
    if (m_selected_model_ids.size() != 1 || m_selected_model_id == 0) {
        m_notify("Select exactly one model whose first printable instance should fill the bed.", NoticeKind::error);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    if (models.empty()) {
        m_notify("Add at least one model before filling the build plate.", NoticeKind::error);
        return;
    }
    const auto plates = m_store.plates();
    const auto active = std::find_if(plates.begin(), plates.end(), [&](const ModelPlate& plate) {
        return plate.id == plate_id;
    });
    if (active != plates.end() && active->settings.locked) {
        m_notify("Unlock the build plate before filling it.", NoticeKind::error);
        return;
    }

    ModelFillBedRequest request;
    request.plate_id = plate_id;
    request.template_model_id = m_selected_model_id;
    request.profiles = m_settings.snapshot();
    request.plate_settings = active == plates.end() ? PlateSettings{} : active->settings;

    const std::uint64_t generation = ++m_model_arrange_generation;
    m_model_arrange_plate_id = plate_id;
    m_model_arrange_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_arrange_running = true;
    m_model_arrange_status = "Filling the build plate with copies of the selected model...";
    m_model_arrange_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_arrange_job.start_fill_bed(
        models, request,
        [this, alive, session_id, generation, updates](ModelFillBedResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_model_fill_bed(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_model_arrange_running = false;
        m_model_arrange_status = "A bed-filling job is already running.";
        m_model_arrange_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_model_fill_bed(std::uint64_t generation, ModelFillBedResult result)
{
    if (generation != m_model_arrange_generation)
        return;
    m_model_arrange_running = false;
    if (!result.success || result.copies.empty()) {
        m_model_arrange_status = result.error.empty() ? "No additional copies fit on the build plate." : result.error;
        m_model_arrange_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    if (active_plate != m_model_arrange_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_arrange_input_fingerprint) {
        m_model_arrange_status = "The model or plate changed while filling the bed. Fill it again.";
        m_model_arrange_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t model_id = result.copies.front().model_id;
    const std::size_t object_index = result.copies.front().object_index;
    std::vector<ModelInstanceState> instances;
    instances.reserve(result.copies.size());
    for (const ModelFillBedPlacement& placement : result.copies) {
        if (placement.model_id != model_id || placement.object_index != object_index) {
            m_model_arrange_status = "The filled placements do not identify one model object.";
            m_model_arrange_status_kind = NoticeKind::error;
            refresh_models();
            m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
            return;
        }
        instances.push_back({true, true, placement.offset_x_mm, placement.offset_y_mm,
                             placement.rotation_z_degrees});
    }
    if (!m_store.add_model_object_instances(model_id, object_index, instances)) {
        m_model_arrange_status = "The filled-bed copies could not be added to the project.";
        m_model_arrange_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_arrange_status.c_str(), NoticeKind::error);
        return;
    }

    m_model_arrange_plate_id = active_plate;
    m_model_arrange_input_fingerprint = m_store.slice_fingerprint(active_plate);
    m_model_arrange_status = instances.size() == 1
                                 ? "Added 1 copy to fill the build plate."
                                 : "Added " + std::to_string(instances.size()) +
                                       " copies to fill the build plate.";
    m_model_arrange_status_kind = NoticeKind::success;
    refresh_models();
    start_model_preview();
    m_notify(m_model_arrange_status.c_str(), NoticeKind::success);
}

void PreparePanel::remove_selected_models()
{
    if (m_selected_model_ids.empty()) {
        m_notify("Select one or more models to delete.", NoticeKind::error);
        return;
    }
    const std::vector<std::uint64_t> removed = m_selected_model_ids;
    if (!m_store.remove_models(removed)) {
        m_notify("The selected models are no longer part of this project.", NoticeKind::error);
        refresh_models();
        return;
    }
    if (std::find(removed.begin(), removed.end(), m_selected_model_id) != removed.end())
        m_selected_model_id = 0;
    m_selected_model_ids.clear();
    refresh_models();
    start_model_preview();
    const std::size_t count = removed.size();
    const std::string message = count == 1
                                    ? "Model removed from the project."
                                    : std::to_string(count) + " models removed from the project.";
    m_notify(message.c_str(), NoticeKind::information);
}

void PreparePanel::place_selected_models(ModelPlacement placement)
{
    if (m_selected_model_ids.empty()) {
        m_notify("Select one or more models before arranging them.", NoticeKind::error);
        return;
    }
    if (!m_model_preview_data ||
        (placement == ModelPlacement::center && m_model_preview_data->bed_vertex_count == 0) ||
        (placement == ModelPlacement::fit && !m_model_preview_data->bed_rectangular)) {
        const char* message = placement == ModelPlacement::fit
                                  ? "Wait for the rectangular printer bed before fitting models."
                                  : "Wait for the model and printer bed preview before arranging models.";
        m_notify(message, NoticeKind::error);
        return;
    }

    const auto models = m_store.models();
    std::vector<ModelTransformUpdate> updates;
    updates.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
            return candidate.id == id;
        });
        const auto range = std::find_if(m_model_preview_data->model_ranges.begin(),
                                        m_model_preview_data->model_ranges.end(),
                                        [id](const ModelPreviewRange& candidate) {
                                            return candidate.model_id == id;
                                        });
        if (model == models.end() || range == m_model_preview_data->model_ranges.end()) {
            m_notify("One or more selected models are no longer available for placement.", NoticeKind::error);
            refresh_models();
            return;
        }

        ModelTransform transform;
        if (placement == ModelPlacement::center) {
            transform = with_model_centered_on_bed(
                model->transform, range->minimum[0], range->maximum[0], range->minimum[1], range->maximum[1],
                m_model_preview_data->bed_center[0], m_model_preview_data->bed_center[1]);
        } else if (placement == ModelPlacement::drop) {
            transform = with_model_bottom_on_bed(model->transform, range->minimum[2]);
        } else {
            const auto fitted = with_model_fitted_on_bed(
                model->transform, range->minimum[0], range->maximum[0], range->minimum[1], range->maximum[1],
                range->minimum[2], m_model_preview_data->bed_minimum[0], m_model_preview_data->bed_maximum[0],
                m_model_preview_data->bed_minimum[1], m_model_preview_data->bed_maximum[1]);
            if (!fitted) {
                m_notify("One or more selected models could not be fitted within the build plate.", NoticeKind::error);
                return;
            }
            transform = *fitted;
        }
        updates.push_back({id, std::move(transform)});
    }

    if (!m_store.update_transforms(updates)) {
        m_notify("The selected models could not be arranged on the build plate.", NoticeKind::error);
        refresh_models();
        return;
    }
    refresh_models();
    start_model_preview();
    const std::size_t count = updates.size();
    std::string message;
    if (placement == ModelPlacement::center)
        message = count == 1 ? "Model centered on the printer bed."
                             : std::to_string(count) + " models centered on the printer bed.";
    else if (placement == ModelPlacement::drop)
        message = count == 1 ? "Model moved onto the build plate."
                             : std::to_string(count) + " models moved onto the build plate.";
    else
        message = count == 1 ? "Model scaled and centered to fit the build plate."
                             : std::to_string(count) + " models scaled and centered to fit the build plate.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::rotate_selected_models(double degrees)
{
    if (m_selected_model_ids.empty()) {
        m_notify("Select one or more models to rotate.", NoticeKind::error);
        return;
    }
    const auto models = m_store.models();
    std::vector<ModelTransformUpdate> updates;
    updates.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
            return candidate.id == id;
        });
        if (model == models.end()) {
            m_notify("One or more selected models are no longer available.", NoticeKind::error);
            refresh_models();
            return;
        }
        updates.push_back({id, with_model_rotated_z(model->transform, degrees)});
    }
    if (!m_store.update_transforms(updates)) {
        m_notify("The selected models could not be rotated.", NoticeKind::error);
        return;
    }
    refresh_models();
    start_model_preview();
    const std::string message = updates.size() == 1
                                    ? "Model rotated around the Z axis."
                                    : std::to_string(updates.size()) + " models rotated around the Z axis.";
    m_notify(message.c_str(), NoticeKind::success);
}

bool PreparePanel::selection_pivot(std::array<double, 3>& center) const
{
    if (!m_model_preview_data)
        return false;
    const auto selected_center = model_selection_center(*m_model_preview_data, m_selected_model_ids);
    if (!selected_center)
        return false;
    center = *selected_center;
    return true;
}

bool PreparePanel::apply_selected_move(double x_mm, double y_mm, std::size_t& count)
{
    count = 0;
    if (m_selected_model_ids.empty() || !std::isfinite(x_mm) || !std::isfinite(y_mm) || std::abs(x_mm) > 10000.0 ||
        std::abs(y_mm) > 10000.0)
        return false;
    const auto models = m_store.models();
    std::vector<ModelTransformUpdate> updates;
    updates.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
            return candidate.id == id;
        });
        if (model == models.end()) {
            m_notify("One or more selected models are no longer available.", NoticeKind::error);
            refresh_models();
            return false;
        }
        ModelTransform transform = model->transform;
        transform.x_mm += x_mm;
        transform.y_mm += y_mm;
        updates.push_back({id, std::move(transform)});
    }
    if (!m_store.update_transforms(updates)) {
        m_notify("The selected models could not be moved.", NoticeKind::error);
        return false;
    }
    count = updates.size();
    return true;
}

bool PreparePanel::apply_selected_rotation_z(double degrees, std::size_t& count)
{
    count = 0;
    if (m_selected_model_ids.empty() || !std::isfinite(degrees) || std::abs(degrees) > 3600.0)
        return false;
    std::array<double, 3> pivot{};
    if (!selection_pivot(pivot)) {
        m_notify("Select one or more visible models to rotate.", NoticeKind::error);
        return false;
    }
    const auto models = m_store.models();
    std::vector<ModelTransformUpdate> updates;
    updates.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
            return candidate.id == id;
        });
        if (model == models.end()) {
            m_notify("One or more selected models are no longer available.", NoticeKind::error);
            refresh_models();
            return false;
        }
        ModelTransform transform = with_model_rotated_about_z(model->transform, degrees, pivot);
        if (!std::isfinite(transform.x_mm) || !std::isfinite(transform.y_mm)) {
            m_notify("The selected models could not be rotated.", NoticeKind::error);
            return false;
        }
        updates.push_back({id, std::move(transform)});
    }
    if (!m_store.update_transforms(updates)) {
        m_notify("The selected models could not be rotated.", NoticeKind::error);
        return false;
    }
    count = updates.size();
    return true;
}

bool PreparePanel::apply_selected_scale(double factor, std::size_t& count)
{
    count = 0;
    if (m_selected_model_ids.empty() || !std::isfinite(factor) || factor <= 0.001 || factor > 1000.0)
        return false;
    std::array<double, 3> pivot{};
    if (!selection_pivot(pivot)) {
        m_notify("Select one or more visible models to scale.", NoticeKind::error);
        return false;
    }
    const auto models = m_store.models();
    std::vector<ModelTransformUpdate> updates;
    updates.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
            return candidate.id == id;
        });
        if (model == models.end()) {
            m_notify("One or more selected models are no longer available.", NoticeKind::error);
            refresh_models();
            return false;
        }
        ModelTransform transform = with_model_scaled_about(model->transform, factor, pivot);
        if (!std::isfinite(transform.scale) || transform.scale <= 0.0 || transform.scale > 1000.0) {
            m_notify("The selected models could not be scaled.", NoticeKind::error);
            return false;
        }
        updates.push_back({id, std::move(transform)});
    }
    if (!m_store.update_transforms(updates)) {
        m_notify("The selected models could not be scaled.", NoticeKind::error);
        return false;
    }
    count = updates.size();
    return true;
}

void PreparePanel::move_selected_models(double x_mm, double y_mm)
{
    std::size_t count = 0;
    if (!apply_selected_move(x_mm, y_mm, count))
        return;
    refresh_models();
    start_model_preview();
    const std::string amount = format_number(std::hypot(x_mm, y_mm));
    const std::string message = count == 1
                                    ? "Model moved by " + amount + " mm."
                                    : std::to_string(count) + " models moved by " + amount + " mm.";
    m_notify(message.c_str(), NoticeKind::success);
}

bool PreparePanel::commit_viewport_move(double x_mm, double y_mm, const ModelPickMatrix4& camera)
{
    std::size_t count = 0;
    if (!apply_selected_move(x_mm, y_mm, count))
        return false;
    m_preview_camera_override = camera;
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    post_to_session(session_id, alive, [this, x_mm, y_mm, count]() {
        refresh_models();
        start_model_preview();
        const std::string amount = format_number(std::hypot(x_mm, y_mm));
        const std::string message = count == 1
                                        ? "Model moved by " + amount + " mm."
                                        : std::to_string(count) + " models moved by " + amount + " mm.";
        m_notify(message.c_str(), NoticeKind::success);
    }, [updates]() { updates->release(); });
    return true;
}

bool PreparePanel::commit_viewport_rotate(double degrees, const ModelPickMatrix4& camera)
{
    std::size_t count = 0;
    if (!apply_selected_rotation_z(degrees, count))
        return false;
    m_preview_camera_override = camera;
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    post_to_session(session_id, alive, [this, degrees, count]() {
        refresh_models();
        start_model_preview();
        const std::string amount = format_number(std::abs(degrees));
        const std::string message = count == 1
                                        ? "Model rotated by " + amount + " degrees."
                                        : std::to_string(count) + " models rotated by " + amount + " degrees.";
        m_notify(message.c_str(), NoticeKind::success);
    }, [updates]() { updates->release(); });
    return true;
}

bool PreparePanel::commit_viewport_scale(double factor, const ModelPickMatrix4& camera)
{
    std::size_t count = 0;
    if (!apply_selected_scale(factor, count))
        return false;
    m_preview_camera_override = camera;
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    post_to_session(session_id, alive, [this, factor, count]() {
        refresh_models();
        start_model_preview();
        const std::string amount = format_number(factor);
        const std::string message = count == 1
                                        ? "Model scaled by " + amount + "x."
                                        : std::to_string(count) + " models scaled by " + amount + "x.";
        m_notify(message.c_str(), NoticeKind::success);
    }, [updates]() { updates->release(); });
    return true;
}

bool PreparePanel::commit_viewport_lay_on_face(const ModelPickHit& hit, const ModelPickMatrix4& camera)
{
    if (hit.model_id == 0)
        return true;
    if (hit.modifier_kind != 0) {
        m_notify("Choose a visible model face rather than a modifier overlay.", NoticeKind::information);
        return false;
    }
    if (!m_model_preview_data)
        return false;
    const auto models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [&](const ModelFile& candidate) {
        return candidate.id == hit.model_id;
    });
    const auto range = std::find_if(
        m_model_preview_data->model_ranges.begin(), m_model_preview_data->model_ranges.end(),
        [&](const ModelPreviewRange& candidate) { return candidate.model_id == hit.model_id; });
    if (model == models.end() || range == m_model_preview_data->model_ranges.end() || range->vertex_count < 3) {
        m_notify("The selected face is no longer available.", NoticeKind::error);
        return false;
    }
    const auto face_rotation = model_face_down_rotation(hit.normal);
    if (!face_rotation) {
        m_notify("The selected face could not be oriented.", NoticeKind::error);
        return false;
    }
    const std::array<double, 3> pivot{(range->minimum[0] + range->maximum[0]) * 0.5,
                                      (range->minimum[1] + range->maximum[1]) * 0.5,
                                      (range->minimum[2] + range->maximum[2]) * 0.5};
    auto transformed = with_model_rotation_on_bed(model->transform, *face_rotation, pivot,
                                                   m_model_preview_data->vertices, range->first_vertex,
                                                   range->vertex_count);
    if (!transformed) {
        m_notify("The selected face could not be placed on the bed.", NoticeKind::error);
        return false;
    }
    if (!m_store.update_transforms({{hit.model_id, std::move(*transformed)}})) {
        m_notify("The selected face could not be placed on the bed.", NoticeKind::error);
        return false;
    }

    m_selected_model_id = hit.model_id;
    m_selected_model_ids = {hit.model_id};
    m_viewport_tool = ModelViewport::ViewportTool::none;
    if (m_model_viewport)
        m_model_viewport->set_tool(m_viewport_tool);
    update_viewport_tool_buttons();
    m_preview_camera_override = camera;
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    post_to_session(session_id, alive, [this]() {
        refresh_models();
        start_model_preview();
        m_notify("Model laid on the selected face.", NoticeKind::success);
    }, [updates]() { updates->release(); });
    return true;
}

void PreparePanel::apply_selected_transform_delta()
{
    if (m_selected_model_ids.empty())
        return;
    ModelTransformDeltaInput input;
    input.x = m_batch_x->text().toUTF8();
    input.y = m_batch_y->text().toUTF8();
    input.z = m_batch_z->text().toUTF8();
    input.rotation_x = m_batch_rotation_x->text().toUTF8();
    input.rotation_y = m_batch_rotation_y->text().toUTF8();
    input.rotation_z = m_batch_rotation_z->text().toUTF8();
    input.scale = m_batch_scale->text().toUTF8();
    input.mirror_x = m_batch_mirror_x->isChecked() ? "true" : "false";
    input.mirror_y = m_batch_mirror_y->isChecked() ? "true" : "false";
    input.mirror_z = m_batch_mirror_z->isChecked() ? "true" : "false";
    const ParsedModelTransformDelta parsed = parse_model_transform_delta(input);
    if (!parsed.ok) {
        m_notify(parsed.error.c_str(), NoticeKind::error);
        return;
    }

    const auto models = m_store.models();
    std::vector<ModelTransformUpdate> updates;
    updates.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
            return candidate.id == id;
        });
        if (model == models.end()) {
            m_notify("One or more selected models are no longer available.", NoticeKind::error);
            refresh_models();
            return;
        }
        const auto transformed = with_model_transform_delta(model->transform, parsed.delta);
        if (!transformed) {
            m_notify("One or more selected model transforms would exceed the supported bounds.", NoticeKind::error);
            return;
        }
        updates.push_back({id, *transformed});
    }
    if (!m_store.update_transforms(updates)) {
        m_notify("The selected models could not be transformed.", NoticeKind::error);
        return;
    }
    refresh_models();
    start_model_preview();
    const std::string message = updates.size() == 1
                                    ? "Model transform delta applied."
                                    : std::to_string(updates.size()) + " model transform deltas applied.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::reset_selected_models()
{
    if (m_selected_model_ids.empty()) {
        m_notify("Select one or more models to reset.", NoticeKind::error);
        return;
    }
    std::vector<ModelTransformUpdate> updates;
    updates.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids)
        updates.push_back({id, ModelTransform{}});
    if (!m_store.update_transforms(updates)) {
        m_notify("The selected model transforms could not be reset.", NoticeKind::error);
        refresh_models();
        return;
    }
    refresh_models();
    start_model_preview();
    const std::string message = updates.size() == 1
                                    ? "Model transform reset."
                                    : std::to_string(updates.size()) + " model transforms reset.";
    m_notify(message.c_str(), NoticeKind::information);
}

void PreparePanel::refresh_mesh_boolean_controls()
{
    if (!m_mesh_boolean_host)
        return;
    m_mesh_boolean_host->clear();
    if (!m_mesh_boolean_open)
        return;

    auto* card = add_container(*m_mesh_boolean_host, "mesh-boolean-card");
    add_text(*card, "Mesh boolean", "mesh-boolean-title");
    if (m_model_boolean_running) {
        add_text(*card, m_model_boolean_status.empty() ? "Combining the selected models..." : m_model_boolean_status,
                 "mesh-boolean-status");
        return;
    }

    const std::vector<ModelFile> models = m_store.models_for_plate(m_store.active_plate_id());
    std::vector<const ModelFile*> selected;
    selected.reserve(2);
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto found = std::find_if(models.begin(), models.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (found != models.end())
            selected.push_back(&*found);
    }
    if (selected.size() != 2) {
        add_text(*card, "Select exactly two models. The first selection is source A and the second is tool B.",
                 "mesh-boolean-help");
        return;
    }

    add_text(*card, "Source A: " + selected[0]->client_name, "mesh-boolean-order");
    add_text(*card, "Tool B: " + selected[1]->client_name, "mesh-boolean-order");
    add_text(*card,
             "Each model is reduced to its printable solid in world coordinates. The result replaces both inputs "
             "as one undoable model.",
             "mesh-boolean-help");

    auto* operation_field = add_container(*card, "mesh-boolean-field");
    add_text(*operation_field, "Operation", "transform-label");
    auto* operation = operation_field->addNew<Wt::WComboBox>();
    operation->addStyleClass("profile-combo mesh-boolean-operation");
    operation->addItem("Union (A + B)");
    operation->addItem("Difference (A - B)");
    operation->addItem("Intersection (A and B)");
    operation->setCurrentIndex(std::clamp(m_mesh_boolean_operation, 0, 2));
    operation->setAttributeValue("aria-label", "Mesh boolean operation");
    operation->changed().connect([this, operation]() {
        m_mesh_boolean_operation = operation->currentIndex();
    });

    if (!m_model_boolean_status.empty()) {
        auto* status = add_text(*card, m_model_boolean_status, "mesh-boolean-status");
        if (m_model_boolean_status_kind == NoticeKind::error)
            status->addStyleClass("mesh-boolean-status-error");
        else if (m_model_boolean_status_kind == NoticeKind::success)
            status->addStyleClass("mesh-boolean-status-success");
    }

    auto* actions = add_container(*card, "mesh-boolean-actions");
    auto* close = actions->addNew<Wt::WPushButton>("Close");
    close->addStyleClass("button button-quiet");
    close->clicked().connect([this]() {
        m_mesh_boolean_open = false;
        refresh_mesh_boolean_controls();
    });
    auto* apply = actions->addNew<Wt::WPushButton>("Apply mesh boolean");
    apply->addStyleClass("button button-primary mesh-boolean-apply");
    apply->clicked().connect([this]() { start_mesh_boolean(); });
}

void PreparePanel::start_mesh_boolean()
{
    if (!ModelBooleanJob::available()) {
        m_notify("This web build does not include the native mesh boolean engine.", NoticeKind::error);
        return;
    }
    if (m_model_boolean_running || m_model_boolean_job.running()) {
        m_notify("Wait for the current mesh boolean operation to finish.", NoticeKind::information);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    std::vector<const ModelFile*> selected;
    selected.reserve(2);
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto found = std::find_if(models.begin(), models.end(), [id](const ModelFile& model) {
            return model.id == id;
        });
        if (found != models.end())
            selected.push_back(&*found);
    }
    if (selected.size() != 2 || selected[0]->id == selected[1]->id) {
        m_notify("Select exactly two models for mesh boolean.", NoticeKind::error);
        return;
    }

    ModelBooleanRequest request;
    request.source_id = selected[0]->id;
    request.tool_id = selected[1]->id;
    switch (std::clamp(m_mesh_boolean_operation, 0, 2)) {
    case 0: request.operation = ModelBooleanOperation::union_operation; break;
    case 1: request.operation = ModelBooleanOperation::difference; break;
    default: request.operation = ModelBooleanOperation::intersection; break;
    }

    const std::uint64_t generation = ++m_model_boolean_generation;
    m_model_boolean_plate_id = plate_id;
    m_model_boolean_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_boolean_source_id = request.source_id;
    m_model_boolean_tool_id = request.tool_id;
    m_model_boolean_running = true;
    m_model_boolean_status = "Combining " + selected[0]->client_name + " and " + selected[1]->client_name + "...";
    m_model_boolean_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_boolean_job.start(
        *selected[0], *selected[1], request, m_store.root(), "boolean-" + std::to_string(generation),
        [this, alive, session_id, generation, updates](ModelBooleanResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_mesh_boolean(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_model_boolean_running = false;
        m_model_boolean_status = "A mesh boolean operation is already running.";
        m_model_boolean_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_boolean_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_mesh_boolean(std::uint64_t generation, ModelBooleanResult result)
{
    if (generation != m_model_boolean_generation)
        return;
    m_model_boolean_running = false;
    const auto remove_output = [&result]() {
        if (result.path.empty())
            return;
        std::error_code error;
        std::filesystem::remove(result.path, error);
    };
    if (!result.success || result.path.empty()) {
        remove_output();
        m_model_boolean_status = result.error.empty() ? "The mesh boolean operation failed." : result.error;
        m_model_boolean_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_boolean_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    const std::vector<ModelFile> current = active_plate == m_model_boolean_plate_id
                                               ? m_store.models_for_plate(active_plate)
                                               : std::vector<ModelFile>{};
    const auto contains = [&current](std::uint64_t id) {
        return std::any_of(current.begin(), current.end(), [id](const ModelFile& model) { return model.id == id; });
    };
    if (active_plate != m_model_boolean_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_boolean_input_fingerprint ||
        !contains(m_model_boolean_source_id) || !contains(m_model_boolean_tool_id)) {
        remove_output();
        m_model_boolean_status = "The models or plate changed while combining them. Apply the operation again.";
        m_model_boolean_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_boolean_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<DerivedModelSource> sources;
    sources.push_back({result.path, result.client_name, "model/3mf", result.bytes});
    const auto replacements = m_store.replace_models_with_derived_sources(
        {m_model_boolean_source_id, m_model_boolean_tool_id}, std::move(sources));
    if (!replacements || replacements->size() != 1) {
        remove_output();
        m_model_boolean_status = "The mesh boolean result could not be added to the project.";
        m_model_boolean_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_boolean_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t replacement_id = replacements->front().id;
    m_mesh_boolean_open = false;
    m_model_boolean_status.clear();
    m_model_boolean_source_id = 0;
    m_model_boolean_tool_id = 0;
    m_selected_model_ids = {replacement_id};
    m_selected_model_id = replacement_id;
    refresh_models();
    start_model_preview();
    const std::string message = "Mesh boolean complete: " + std::to_string(result.triangles) + " triangles.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::update_model_batch_controls(const std::vector<ModelFile>& models)
{
    if (!m_batch_selection_status)
        return;
    std::size_t selected = 0;
    for (const ModelFile& model : models) {
        if (std::find(m_selected_model_ids.begin(), m_selected_model_ids.end(), model.id) !=
            m_selected_model_ids.end())
            ++selected;
    }
    if (models.empty()) {
        m_batch_selection_status->setText("Add models to use batch actions");
    } else if (selected == 0) {
        m_batch_selection_status->setText("No models selected");
    } else {
        m_batch_selection_status->setText(
            std::to_string(selected) + " of " + std::to_string(models.size()) +
            (models.size() == 1 ? " model selected" : " models selected"));
    }
    if (selected == 0 && m_batch_transform_panel)
        m_batch_transform_panel->setHidden(true);
    for (Wt::WPushButton* button : m_batch_action_buttons) {
        if (selected > 0)
            button->enable();
        else
            button->disable();
    }
    if (m_auto_orient_button && m_auto_orient_running)
        m_auto_orient_button->disable();
    if (m_mesh_boolean_button) {
        if (selected == 2 && !m_model_boolean_running)
            m_mesh_boolean_button->enable();
        else
            m_mesh_boolean_button->disable();
    }
    for (Wt::WPushButton* button : {m_copy_button, m_cut_button}) {
        if (!button)
            continue;
        if (selected > 0)
            button->enable();
        else
            button->disable();
    }
    if (m_paste_button) {
        if (m_store.clipboard_available())
            m_paste_button->enable();
        else
            m_paste_button->disable();
    }
    if (m_move_plate_button) {
        if (selected > 0 && m_store.plates().size() > 1)
            m_move_plate_button->enable();
        else
            m_move_plate_button->disable();
    }
    if (m_select_all_button) {
        if (!models.empty() && selected < models.size())
            m_select_all_button->enable();
        else
            m_select_all_button->disable();
    }
    if (m_clear_selection_button) {
        if (selected > 0)
            m_clear_selection_button->enable();
        else
            m_clear_selection_button->disable();
    }
    refresh_mesh_boolean_controls();
}

void PreparePanel::center_model_on_bed(std::uint64_t id)
{
    if (!m_model_preview_data || m_model_preview_data->bed_vertex_count == 0) {
        m_notify("Wait for the model and printer bed preview before centering.", NoticeKind::error);
        return;
    }
    const auto range = std::find_if(m_model_preview_data->model_ranges.begin(),
                                    m_model_preview_data->model_ranges.end(),
                                    [id](const ModelPreviewRange& candidate) { return candidate.model_id == id; });
    const auto models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (range == m_model_preview_data->model_ranges.end() || model == models.end()) {
        m_notify("The model is no longer available for placement.", NoticeKind::error);
        return;
    }
    ModelTransform transform = with_model_centered_on_bed(
        model->transform, range->minimum[0], range->maximum[0], range->minimum[1], range->maximum[1],
        m_model_preview_data->bed_center[0], m_model_preview_data->bed_center[1]);
    if (!m_store.update_transform(id, transform)) {
        m_notify("The model could not be centered on the bed.", NoticeKind::error);
        return;
    }
    refresh_models();
    start_model_preview();
    m_notify("Model centered on the printer bed.", NoticeKind::success);
}

void PreparePanel::drop_model_to_bed(std::uint64_t id)
{
    if (!m_model_preview_data) {
        m_notify("Wait for the model preview before placing it on the bed.", NoticeKind::error);
        return;
    }
    const auto range = std::find_if(m_model_preview_data->model_ranges.begin(),
                                    m_model_preview_data->model_ranges.end(),
                                    [id](const ModelPreviewRange& candidate) { return candidate.model_id == id; });
    const auto models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (range == m_model_preview_data->model_ranges.end() || model == models.end()) {
        m_notify("The model is no longer available for placement.", NoticeKind::error);
        return;
    }
    ModelTransform transform = with_model_bottom_on_bed(model->transform, range->minimum[2]);
    if (!m_store.update_transform(id, transform)) {
        m_notify("The model could not be placed on the build plate.", NoticeKind::error);
        return;
    }
    refresh_models();
    start_model_preview();
    m_notify("Model moved onto the build plate.", NoticeKind::success);
}

void PreparePanel::fit_model_to_bed(std::uint64_t id)
{
    if (!m_model_preview_data || !m_model_preview_data->bed_rectangular) {
        m_notify("Fit to bed requires a rectangular printer bed and completed preview bounds.", NoticeKind::error);
        return;
    }
    const auto range = std::find_if(m_model_preview_data->model_ranges.begin(),
                                    m_model_preview_data->model_ranges.end(),
                                    [id](const ModelPreviewRange& candidate) { return candidate.model_id == id; });
    const auto models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (range == m_model_preview_data->model_ranges.end() || model == models.end()) {
        m_notify("The model is no longer available for placement.", NoticeKind::error);
        return;
    }
    const auto fitted = with_model_fitted_on_bed(
        model->transform, range->minimum[0], range->maximum[0], range->minimum[1], range->maximum[1],
        range->minimum[2], m_model_preview_data->bed_minimum[0], m_model_preview_data->bed_maximum[0],
        m_model_preview_data->bed_minimum[1], m_model_preview_data->bed_maximum[1]);
    if (!fitted || !m_store.update_transform(id, *fitted)) {
        m_notify("The model could not be fitted within the build plate.", NoticeKind::error);
        return;
    }
    refresh_models();
    start_model_preview();
    m_notify("Model scaled and centered to fit the build plate.", NoticeKind::success);
}

void PreparePanel::rotate_model(std::uint64_t id, double degrees)
{
    const auto models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == models.end() || !m_store.update_transform(id, with_model_rotated_z(model->transform, degrees))) {
        m_notify("The model could not be rotated.", NoticeKind::error);
        return;
    }
    refresh_models();
    start_model_preview();
    m_notify("Model rotated around the Z axis.", NoticeKind::success);
}

void PreparePanel::reset_model_transform(std::uint64_t id)
{
    if (!m_store.update_transform(id, ModelTransform{})) {
        m_notify("The model transform could not be reset.", NoticeKind::error);
        return;
    }
    refresh_models();
    start_model_preview();
    m_notify("Model transform reset.", NoticeKind::information);
}

void PreparePanel::create_layer_profile_controls(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                                 std::size_t object_index, const ModelObjectState& object)
{
    auto* editor = add_container(*parent, "layer-profile-editor");
    auto* heading = add_container(*editor, "layer-profile-heading");
    add_text(*heading, "Variable layer height", "layer-profile-title");
    add_text(*heading, layer_profile_summary(object), "layer-profile-summary");

    const bool available = LayerHeightProfileJob::available();
    if (!available)
        add_text(*editor, "Adaptive and smooth generation requires the native slicing engine; reset remains available.",
                 "layer-profile-hint");

    auto* adaptive_row = add_container(*editor, "layer-profile-row");
    add_text(*adaptive_row, "Adaptive quality", "layer-profile-label");
    auto* quality = adaptive_row->addNew<Wt::WLineEdit>("0.50");
    quality->addStyleClass("transform-input layer-profile-input");
    quality->setAttributeValue("aria-label", "Adaptive layer height quality from 0 to 1");
    auto* adaptive = adaptive_row->addNew<Wt::WPushButton>("Generate adaptive");
    adaptive->addStyleClass("button button-secondary layer-profile-action");
    if (!available)
        adaptive->disable();
    adaptive->clicked().connect([this, model_id, object_index, quality]() {
        double parsed = 0.0;
        if (!parse_decimal_in_range(quality->text().toUTF8(), 0.0, 1.0, parsed)) {
            m_notify("Adaptive quality must be a number between 0 and 1.", NoticeKind::error);
            return;
        }
        start_layer_profile(model_id, object_index, LayerProfileOperation::adaptive,
                            static_cast<float>(parsed), 5, false);
    });

    auto* smooth_row = add_container(*editor, "layer-profile-row");
    add_text(*smooth_row, "Smoothing radius", "layer-profile-label");
    auto* radius = smooth_row->addNew<Wt::WLineEdit>("5");
    radius->addStyleClass("transform-input layer-profile-input layer-profile-radius");
    radius->setAttributeValue("aria-label", "Layer height smoothing radius from 1 to 10");
    auto* keep_min = smooth_row->addNew<Wt::WCheckBox>("Keep minimum");
    keep_min->addStyleClass("layer-profile-check");
    auto* smooth = smooth_row->addNew<Wt::WPushButton>("Smooth profile");
    smooth->addStyleClass("button button-secondary layer-profile-action");
    if (!available)
        smooth->disable();
    smooth->clicked().connect([this, model_id, object_index, radius, keep_min]() {
        int parsed = 0;
        if (!parse_whole_number(radius->text().toUTF8(), 1, 10, parsed)) {
            m_notify("Smoothing radius must be a whole number between 1 and 10.", NoticeKind::error);
            return;
        }
        start_layer_profile(model_id, object_index, LayerProfileOperation::smooth, 0.5f,
                            static_cast<unsigned int>(parsed), keep_min->isChecked());
    });

    auto* actions = add_container(*editor, "layer-profile-actions");
    auto* reset = actions->addNew<Wt::WPushButton>("Reset profile");
    reset->addStyleClass("button button-quiet layer-profile-action");
    reset->clicked().connect([this, model_id, object_index]() {
        reset_layer_profile(model_id, object_index);
    });

    if (!m_layer_profile_status.empty() && m_layer_profile_model_id == model_id &&
        m_layer_profile_object_index == object_index) {
        auto* status = add_text(*editor, m_layer_profile_status, "layer-profile-status");
        if (m_layer_profile_running)
            status->addStyleClass("layer-profile-status-running");
        else if (m_layer_profile_status_kind == NoticeKind::error)
            status->addStyleClass("layer-profile-status-error");
        else if (m_layer_profile_status_kind == NoticeKind::success)
            status->addStyleClass("layer-profile-status-success");
    }
}

void PreparePanel::start_layer_profile(std::uint64_t model_id, std::size_t object_index,
                                       LayerProfileOperation operation, float quality, unsigned int radius,
                                       bool keep_min)
{
    if (!LayerHeightProfileJob::available()) {
        m_notify("This web build does not include the native variable layer height engine.", NoticeKind::error);
        return;
    }
    if (m_layer_profile_running || m_layer_profile_job.running()) {
        m_notify("Wait for the current variable layer height calculation to finish.", NoticeKind::information);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    const auto model = std::find_if(models.begin(), models.end(), [model_id](const ModelFile& candidate) {
        return candidate.id == model_id;
    });
    if (model == models.end() || object_index >= model->objects.size()) {
        m_notify("The selected object is no longer available.", NoticeKind::error);
        return;
    }
    const std::vector<ModelPlate> plates = m_store.plates();
    const auto plate = std::find_if(plates.begin(), plates.end(), [plate_id](const ModelPlate& candidate) {
        return candidate.id == plate_id;
    });
    if (plate == plates.end()) {
        m_notify("The active build plate is no longer available.", NoticeKind::error);
        return;
    }

    LayerProfileRequest request;
    request.models = models;
    request.target_model_id = model_id;
    request.target_object_index = object_index;
    request.profiles = m_settings.snapshot();
    request.plate_settings = plate->settings;
    request.operation = operation;
    request.adaptive_quality = quality;
    request.smoothing_radius = radius;
    request.smoothing_keep_min = keep_min;

    const std::uint64_t generation = ++m_layer_profile_generation;
    m_layer_profile_plate_id = plate_id;
    m_layer_profile_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_layer_profile_settings_revision = m_settings.revision();
    m_layer_profile_model_id = model_id;
    m_layer_profile_object_index = object_index;
    m_layer_profile_running = true;
    m_layer_profile_status = operation == LayerProfileOperation::adaptive
                                 ? "Calculating an adaptive variable layer height profile..."
                                 : "Smoothing the variable layer height profile...";
    m_layer_profile_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_layer_profile_job.start(
        std::move(request),
        [this, alive, session_id, generation, updates](LayerProfileResult result) {
            post_to_session(session_id, alive, [this, generation, result = std::move(result)]() mutable {
                finish_layer_profile(generation, std::move(result));
            }, [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_layer_profile_running = false;
        m_layer_profile_status = "A variable layer height calculation is already running.";
        m_layer_profile_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_layer_profile_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::reset_layer_profile(std::uint64_t model_id, std::size_t object_index)
{
    ++m_layer_profile_generation;
    m_layer_profile_job.cancel_and_wait();
    m_layer_profile_running = false;
    if (!m_store.set_model_object_layer_profile(model_id, object_index, {})) {
        m_notify("The selected object is no longer available.", NoticeKind::error);
        return;
    }
    m_layer_profile_model_id = model_id;
    m_layer_profile_object_index = object_index;
    m_layer_profile_status = "Variable layer height reset to the selected layer height.";
    m_layer_profile_status_kind = NoticeKind::success;
    refresh_models();
    m_notify(m_layer_profile_status.c_str(), NoticeKind::success);
}

void PreparePanel::finish_layer_profile(std::uint64_t generation, LayerProfileResult result)
{
    if (generation != m_layer_profile_generation)
        return;
    m_layer_profile_running = false;
    if (!result.success) {
        m_layer_profile_status = result.error.empty()
                                     ? "The variable layer height profile could not be calculated."
                                     : result.error;
        m_layer_profile_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_layer_profile_status.c_str(), NoticeKind::error);
        return;
    }
    const std::uint64_t active_plate = m_store.active_plate_id();
    if (active_plate != m_layer_profile_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_layer_profile_input_fingerprint ||
        m_settings.revision() != m_layer_profile_settings_revision) {
        m_layer_profile_status = "The model or its settings changed before the profile finished. Generate it again.";
        m_layer_profile_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_layer_profile_status.c_str(), NoticeKind::error);
        return;
    }
    if (!m_store.set_model_object_layer_profile(m_layer_profile_model_id, m_layer_profile_object_index,
                                                std::move(result.profile))) {
        m_layer_profile_status = "The selected object is unavailable or its profile is too large to store.";
        m_layer_profile_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_layer_profile_status.c_str(), NoticeKind::error);
        return;
    }
    m_layer_profile_status = (result.operation == LayerProfileOperation::adaptive
                                  ? "Adaptive profile applied: "
                                  : "Smoothed profile applied: ") +
                             layer_profile_result_summary(result);
    m_layer_profile_status_kind = NoticeKind::success;
    refresh_models();
    m_notify(m_layer_profile_status.c_str(), NoticeKind::success);
}

void PreparePanel::auto_orient_selected()
{
    if (m_selected_model_ids.empty()) {
        m_notify("Select one or more models to auto-orient.", NoticeKind::error);
        return;
    }
    if (!m_model_preview_data) {
        m_notify("Wait for the model preview before auto-orienting.", NoticeKind::information);
        return;
    }
    if (!AutoOrientJob::available()) {
        m_notify("This web build does not include the auto-orientation engine.", NoticeKind::error);
        return;
    }
    if (m_auto_orient_running) {
        m_notify("Auto-orientation is already running.", NoticeKind::information);
        return;
    }

    const auto models = m_store.models();
    std::vector<AutoOrientMesh> meshes;
    std::map<std::uint64_t, ModelTransform> baseline;
    meshes.reserve(m_selected_model_ids.size());
    for (const std::uint64_t id : m_selected_model_ids) {
        const auto model = std::find_if(models.begin(), models.end(), [&](const ModelFile& candidate) {
            return candidate.id == id;
        });
        const auto range = std::find_if(
            m_model_preview_data->model_ranges.begin(), m_model_preview_data->model_ranges.end(),
            [&](const ModelPreviewRange& candidate) { return candidate.model_id == id; });
        if (model == models.end() || range == m_model_preview_data->model_ranges.end() ||
            range->vertex_count < 3)
            continue;
        const std::size_t total_vertices = m_model_preview_data->vertices.size() / 6;
        if (range->first_vertex > total_vertices || range->vertex_count > total_vertices - range->first_vertex)
            continue;
        AutoOrientMesh mesh;
        mesh.model_id = id;
        mesh.vertices.reserve(range->vertex_count * 3);
        const std::size_t end = range->first_vertex + range->vertex_count;
        for (std::size_t vertex = range->first_vertex; vertex < end; ++vertex) {
            const std::size_t offset = vertex * 6;
            mesh.vertices.insert(mesh.vertices.end(), {m_model_preview_data->vertices[offset],
                                                       m_model_preview_data->vertices[offset + 1],
                                                       m_model_preview_data->vertices[offset + 2]});
        }
        baseline.emplace(id, model->transform);
        meshes.push_back(std::move(mesh));
    }
    if (meshes.empty()) {
        m_notify("The selected models do not have orientable preview geometry.", NoticeKind::error);
        return;
    }

    m_auto_orient_running = true;
    if (m_auto_orient_button)
        m_auto_orient_button->disable();
    const std::uint64_t generation = ++m_auto_orient_generation;
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    auto preview = m_model_preview_data;
    const std::size_t count = meshes.size();
    m_updates.acquire();
    const bool started = m_auto_orient_job.start(
        std::move(meshes),
        [this, alive, session_id, generation, updates, preview = std::move(preview), baseline = std::move(baseline)](
            AutoOrientResult result) mutable {
            post_to_session(
                session_id, alive,
                [this, generation, result = std::move(result), preview = std::move(preview),
                 baseline = std::move(baseline)]() mutable {
                    finish_auto_orient(generation, std::move(result), std::move(preview), std::move(baseline));
                },
                [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_auto_orient_running = false;
        update_model_batch_controls(models);
        m_notify("Auto-orientation is already running.", NoticeKind::information);
        return;
    }
    const std::string message = count == 1
                                    ? "Auto-orienting the selected model."
                                    : "Auto-orienting " + std::to_string(count) + " selected models.";
    m_notify(message.c_str(), NoticeKind::information);
}

void PreparePanel::finish_auto_orient(std::uint64_t generation, AutoOrientResult result,
                                      std::shared_ptr<const ModelPreviewData> preview,
                                      std::map<std::uint64_t, ModelTransform> baseline)
{
    if (generation != m_auto_orient_generation)
        return;
    m_auto_orient_running = false;
    if (!result.success || result.updates.empty()) {
        update_model_batch_controls(m_store.models_for_plate(m_store.active_plate_id()));
        m_notify(result.error.empty() ? "The selected models could not be auto-oriented." : result.error.c_str(),
                 NoticeKind::error);
        return;
    }
    if (!preview || m_model_preview_data != preview || result.updates.size() != baseline.size()) {
        update_model_batch_controls(m_store.models_for_plate(m_store.active_plate_id()));
        m_notify("Models changed while auto-orienting. Select them and try again.", NoticeKind::error);
        return;
    }

    const auto models = m_store.models();
    std::vector<ModelTransformUpdate> updates;
    updates.reserve(result.updates.size());
    for (const AutoOrientUpdate& orientation : result.updates) {
        const auto expected = baseline.find(orientation.model_id);
        const auto model = std::find_if(models.begin(), models.end(), [&](const ModelFile& candidate) {
            return candidate.id == orientation.model_id;
        });
        const auto range = std::find_if(
            preview->model_ranges.begin(), preview->model_ranges.end(),
            [&](const ModelPreviewRange& candidate) { return candidate.model_id == orientation.model_id; });
        if (expected == baseline.end() || model == models.end() || range == preview->model_ranges.end() ||
            !same_model_transform(expected->second, model->transform)) {
            update_model_batch_controls(m_store.models_for_plate(m_store.active_plate_id()));
            m_notify("Models changed while auto-orienting. Select them and try again.", NoticeKind::error);
            return;
        }
        const std::array<double, 3> pivot{(range->minimum[0] + range->maximum[0]) * 0.5,
                                          (range->minimum[1] + range->maximum[1]) * 0.5,
                                          (range->minimum[2] + range->maximum[2]) * 0.5};
        auto transformed = with_model_rotation_on_bed(model->transform, orientation.world_rotation, pivot,
                                                       preview->vertices, range->first_vertex, range->vertex_count);
        if (!transformed) {
            update_model_batch_controls(m_store.models_for_plate(m_store.active_plate_id()));
            m_notify("The selected models could not be auto-oriented.", NoticeKind::error);
            return;
        }
        updates.push_back({orientation.model_id, std::move(*transformed)});
    }
    if (!m_store.update_transforms(updates)) {
        update_model_batch_controls(m_store.models_for_plate(m_store.active_plate_id()));
        m_notify("The selected models could not be auto-oriented.", NoticeKind::error);
        return;
    }
    refresh_models();
    start_model_preview();
    const std::string message = updates.size() == 1
                                    ? "Model auto-oriented."
                                    : std::to_string(updates.size()) + " models auto-oriented.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::create_model_cut_controls(Wt::WContainerWidget* parent, const ModelFile& model,
                                             std::size_t object_index, const ModelObjectState& object)
{
    if (!ModelCutJob::available())
        return;

    const ModelCutTarget target{model.id, object_index};
    const bool open = m_model_cut_target && *m_model_cut_target == target;
    auto* entry = add_container(*parent, "model-cut-entry");
    auto* toggle = entry->addNew<Wt::WPushButton>(open ? "Close plane cut" : "Plane cut...");
    toggle->addStyleClass("button button-quiet structure-action model-cut-toggle");
    toggle->setEnabled(!m_model_cut_running);
    toggle->clicked().connect([this, target]() {
        if (m_model_cut_target && *m_model_cut_target == target)
            m_model_cut_target.reset();
        else
            m_model_cut_target = target;
        refresh_models();
    });
    if (!open)
        return;

    auto* card = add_container(*parent, "model-cut-card");
    add_text(*card, "Plane cut", "model-cut-title");
    add_text(*card,
             "Split the solid geometry with an axis-aligned plane. The plane position is measured from the object's "
             "minimum bound to its maximum bound in the current transformed position.",
             "model-cut-help");
    if (model.objects.size() != 1) {
        add_text(*card, "Plane cutting currently requires a model file with one object.", "model-cut-warning");
        return;
    }
    if (object.instances.empty()) {
        add_text(*card, "The selected object does not have a printable instance to cut.", "model-cut-warning");
        return;
    }

    auto* row = add_container(*card, "model-cut-controls");
    auto* axis_field = add_container(*row, "model-cut-field");
    add_text(*axis_field, "Plane axis", "transform-label");
    auto* axis = axis_field->addNew<Wt::WComboBox>();
    axis->addStyleClass("profile-combo model-cut-axis");
    axis->addItem("X");
    axis->addItem("Y");
    axis->addItem("Z");
    axis->setCurrentIndex(2);
    axis->setAttributeValue("aria-label", "Cut plane axis");

    auto* position_field = add_container(*row, "model-cut-field");
    add_text(*position_field, "Position (0-100%)", "transform-label");
    auto* position = position_field->addNew<Wt::WLineEdit>("50");
    position->addStyleClass("transform-input model-cut-position");
    position->setAttributeValue("aria-label", "Cut plane position from 0 to 100 percent");

    auto* flags = add_container(*card, "model-cut-flags");
    auto* keep_upper = flags->addNew<Wt::WCheckBox>("Keep upper side");
    auto* keep_lower = flags->addNew<Wt::WCheckBox>("Keep lower side");
    auto* keep_as_parts = flags->addNew<Wt::WCheckBox>("Keep halves as parts of one model");
    keep_upper->setChecked(true);
    keep_lower->setChecked(true);
    keep_as_parts->addStyleClass("model-cut-parts-toggle");
    for (Wt::WCheckBox* box : {keep_upper, keep_lower, keep_as_parts})
        box->setEnabled(!m_model_cut_running);

    if (!m_model_cut_status.empty() && m_model_cut_model_id == model.id) {
        auto* status = add_text(*card, m_model_cut_status, "model-cut-status");
        if (m_model_cut_status_kind == NoticeKind::error)
            status->addStyleClass("model-cut-status-error");
        else if (m_model_cut_status_kind == NoticeKind::success)
            status->addStyleClass("model-cut-status-success");
    }

    auto* actions = add_container(*card, "model-cut-actions");
    auto* close = actions->addNew<Wt::WPushButton>("Close");
    close->addStyleClass("button button-quiet");
    close->setEnabled(!m_model_cut_running);
    close->clicked().connect([this]() {
        m_model_cut_target.reset();
        refresh_models();
    });
    auto* apply = actions->addNew<Wt::WPushButton>(m_model_cut_running ? "Cutting..." : "Apply plane cut");
    apply->addStyleClass("button button-primary model-cut-apply");
    apply->setEnabled(!m_model_cut_running);
    axis->setEnabled(!m_model_cut_running);
    position->setEnabled(!m_model_cut_running);
    apply->clicked().connect([this, model_id = model.id, object_index, axis, position, keep_upper, keep_lower,
                              keep_as_parts]() {
        double percent = 0.0;
        if (!parse_decimal_in_range(position->text().toUTF8(), 0.0, 100.0, percent)) {
            m_notify("Cut plane position must be a number from 0 to 100 percent.", NoticeKind::error);
            return;
        }
        const int axis_index = axis->currentIndex();
        const ModelCutAxis cut_axis = axis_index == 0 ? ModelCutAxis::x
                                      : axis_index == 1 ? ModelCutAxis::y
                                                        : ModelCutAxis::z;
        start_model_cut(model_id, object_index, cut_axis, percent / 100.0, keep_upper->isChecked(),
                        keep_lower->isChecked(), keep_as_parts->isChecked());
    });
}

void PreparePanel::start_model_cut(std::uint64_t model_id, std::size_t object_index, ModelCutAxis axis,
                                   double position, bool keep_upper, bool keep_lower, bool keep_as_parts)
{
    if (!ModelCutJob::available()) {
        m_notify("This web build does not include the native plane-cut engine.", NoticeKind::error);
        return;
    }
    if (m_model_cut_running || m_model_cut_job.running()) {
        m_notify("Wait for the current plane cut to finish.", NoticeKind::information);
        return;
    }
    if (!keep_upper && !keep_lower) {
        m_notify("Keep at least one side of the cut.", NoticeKind::error);
        return;
    }
    if (keep_as_parts && (!keep_upper || !keep_lower)) {
        m_notify("Keeping halves as parts requires both sides of the cut.", NoticeKind::error);
        return;
    }
    if (!std::isfinite(position) || position < 0.0 || position > 1.0) {
        m_notify("Cut plane position must be between 0 and 100 percent.", NoticeKind::error);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    const auto model = std::find_if(models.begin(), models.end(), [model_id](const ModelFile& candidate) {
        return candidate.id == model_id;
    });
    if (model == models.end() || object_index >= model->objects.size()) {
        m_notify("The selected object is no longer available.", NoticeKind::error);
        return;
    }
    if (model->objects.size() != 1) {
        m_notify("Plane cutting currently requires a model file with one object.", NoticeKind::error);
        return;
    }

    ModelCutRequest request;
    request.model_id = model_id;
    request.object_index = object_index;
    request.axis = axis;
    request.position = position;
    request.keep_upper = keep_upper;
    request.keep_lower = keep_lower;
    request.keep_as_parts = keep_as_parts;

    const std::uint64_t generation = ++m_model_cut_generation;
    m_model_cut_plate_id = plate_id;
    m_model_cut_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_cut_model_id = model_id;
    m_model_cut_running = true;
    m_model_cut_status = "Cutting the selected object...";
    m_model_cut_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_cut_job.start(
        *model, request, m_store.root(), "cut-" + std::to_string(generation),
        [this, alive, session_id, generation, updates](ModelCutResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_model_cut(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_model_cut_running = false;
        m_model_cut_status = "A plane cut is already running.";
        m_model_cut_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_cut_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_model_cut(std::uint64_t generation, ModelCutResult result)
{
    if (generation != m_model_cut_generation)
        return;
    m_model_cut_running = false;
    const auto remove_outputs = [&result]() {
        for (const ModelCutOutput& output : result.outputs) {
            std::error_code error;
            std::filesystem::remove(output.path, error);
        }
    };
    if (!result.success || result.outputs.empty()) {
        remove_outputs();
        m_model_cut_status = result.error.empty() ? "The selected object could not be cut." : result.error;
        m_model_cut_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_cut_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    const std::vector<ModelFile> current = active_plate == m_model_cut_plate_id
                                               ? m_store.models_for_plate(active_plate)
                                               : std::vector<ModelFile>{};
    const bool model_still_present = std::any_of(current.begin(), current.end(),
                                                 [this](const ModelFile& model) {
                                                     return model.id == m_model_cut_model_id;
                                                 });
    if (active_plate != m_model_cut_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_cut_input_fingerprint || !model_still_present) {
        remove_outputs();
        m_model_cut_status = "The model or plate changed while cutting. Apply the cut again.";
        m_model_cut_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_cut_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<DerivedModelSource> sources;
    sources.reserve(result.outputs.size());
    for (const ModelCutOutput& output : result.outputs)
        sources.push_back({output.path, output.client_name, "model/3mf", output.bytes});
    const auto replacements = m_store.replace_model_with_derived_sources(m_model_cut_model_id, std::move(sources));
    if (!replacements) {
        remove_outputs();
        m_model_cut_status = "The cut results could not be added to the project.";
        m_model_cut_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_cut_status.c_str(), NoticeKind::error);
        return;
    }

    m_model_cut_target.reset();
    m_model_cut_status.clear();
    m_model_cut_model_id = 0;
    m_selected_model_ids.clear();
    for (const ModelFile& model : *replacements)
        m_selected_model_ids.push_back(model.id);
    m_selected_model_id = replacements->front().id;
    refresh_models();
    start_model_preview();
    const std::string message = replacements->size() == 1
                                    ? "Model plane-cut."
                                    : "Model cut into " + std::to_string(replacements->size()) + " models.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::create_model_split_controls(Wt::WContainerWidget* parent, const ModelFile& model,
                                               std::size_t object_index, const ModelObjectState& object)
{
    if (!ModelSplitJob::available())
        return;

    const ModelSplitTarget target{model.id, object_index};
    const bool open = m_model_split_target && *m_model_split_target == target;
    auto* entry = add_container(*parent, "model-split-entry");
    auto* toggle = entry->addNew<Wt::WPushButton>(open ? "Close split" : "Split...");
    toggle->addStyleClass("button button-quiet structure-action model-split-toggle");
    toggle->setEnabled(!m_model_split_running);
    toggle->clicked().connect([this, target]() {
        if (m_model_split_target && *m_model_split_target == target)
            m_model_split_target.reset();
        else
            m_model_split_target = target;
        refresh_models();
    });
    if (!open)
        return;

    auto* card = add_container(*parent, "model-split-card");
    add_text(*card, "Split geometry", "model-split-title");
    add_text(*card,
             "Objects mode separates disconnected shells and separate solid parts into independently movable models. "
             "Parts mode splits the selected part's disconnected shells inside this object.",
             "model-split-help");

    auto* controls = add_container(*card, "model-split-controls");
    auto* mode_field = add_container(*controls, "model-split-field");
    add_text(*mode_field, "Split mode", "transform-label");
    auto* mode = mode_field->addNew<Wt::WComboBox>();
    mode->addStyleClass("profile-combo model-split-mode");
    mode->addItem("Separate objects");
    mode->addItem("Separate parts");
    mode->setAttributeValue("aria-label", "Split geometry mode");

    auto* part_field = add_container(*controls, "model-split-field");
    add_text(*part_field, "Part for parts mode", "transform-label");
    auto* part = part_field->addNew<Wt::WComboBox>();
    part->addStyleClass("profile-combo model-split-part");
    part->setAttributeValue("aria-label", "Model part to split");
    for (std::size_t index = 0; index < object.parts.size(); ++index)
        part->addItem(std::to_string(index + 1) + ". " + object.parts[index].name);
    if (object.parts.empty())
        part->addItem("No model parts available");

    if (!m_model_split_status.empty() && m_model_split_model_id == model.id) {
        auto* status = add_text(*card, m_model_split_status, "model-split-status");
        if (m_model_split_status_kind == NoticeKind::error)
            status->addStyleClass("model-split-status-error");
        else if (m_model_split_status_kind == NoticeKind::success)
            status->addStyleClass("model-split-status-success");
    }

    mode->setEnabled(!m_model_split_running);
    part->setEnabled(!m_model_split_running);
    auto* actions = add_container(*card, "model-split-actions");
    auto* close = actions->addNew<Wt::WPushButton>("Close");
    close->addStyleClass("button button-quiet");
    close->setEnabled(!m_model_split_running);
    close->clicked().connect([this]() {
        m_model_split_target.reset();
        refresh_models();
    });
    auto* apply = actions->addNew<Wt::WPushButton>(m_model_split_running ? "Splitting..." : "Apply split");
    apply->addStyleClass("button button-primary model-split-apply");
    apply->setEnabled(!m_model_split_running);
    apply->clicked().connect([this, model_id = model.id, object_index, mode, part, has_parts = !object.parts.empty()]() {
        const ModelSplitMode split_mode = mode->currentIndex() == 1 ? ModelSplitMode::parts : ModelSplitMode::objects;
        if (split_mode == ModelSplitMode::parts && !has_parts) {
            m_notify("The selected object has no model part to split.", NoticeKind::error);
            return;
        }
        const int part_index = part->currentIndex();
        if (split_mode == ModelSplitMode::parts && part_index < 0) {
            m_notify("Choose a model part to split.", NoticeKind::error);
            return;
        }
        start_model_split(model_id, object_index,
                          part_index < 0 ? 0 : static_cast<std::size_t>(part_index), split_mode);
    });
}

void PreparePanel::start_model_split(std::uint64_t model_id, std::size_t object_index,
                                     std::size_t part_index, ModelSplitMode mode)
{
    if (!ModelSplitJob::available()) {
        m_notify("This web build does not include the native mesh splitting engine.", NoticeKind::error);
        return;
    }
    if (m_model_split_running || m_model_split_job.running()) {
        m_notify("Wait for the current split operation to finish.", NoticeKind::information);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    const auto model = std::find_if(models.begin(), models.end(), [model_id](const ModelFile& candidate) {
        return candidate.id == model_id;
    });
    if (model == models.end() || object_index >= model->objects.size() ||
        (mode == ModelSplitMode::parts && part_index >= model->objects[object_index].parts.size())) {
        m_notify("The selected model geometry is no longer available.", NoticeKind::error);
        return;
    }

    ModelSplitRequest request;
    request.model_id = model_id;
    request.object_index = object_index;
    request.part_index = part_index;
    request.mode = mode;

    const std::uint64_t generation = ++m_model_split_generation;
    m_model_split_plate_id = plate_id;
    m_model_split_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_split_model_id = model_id;
    m_model_split_running = true;
    m_model_split_status = mode == ModelSplitMode::objects ? "Separating connected objects..."
                                                           : "Separating disconnected shells into parts...";
    m_model_split_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_split_job.start(
        *model, request, m_store.root(), "split-" + std::to_string(generation),
        [this, alive, session_id, generation, updates](ModelSplitResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_model_split(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_model_split_running = false;
        m_model_split_status = "A split operation is already running.";
        m_model_split_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_split_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_model_split(std::uint64_t generation, ModelSplitResult result)
{
    if (generation != m_model_split_generation)
        return;
    m_model_split_running = false;
    const auto remove_outputs = [&result]() {
        for (const ModelSplitOutput& output : result.outputs) {
            std::error_code error;
            std::filesystem::remove(output.path, error);
        }
    };
    if (!result.success || result.outputs.empty() || result.piece_count < 2) {
        remove_outputs();
        m_model_split_status = result.error.empty() ? "The selected geometry could not be split." : result.error;
        m_model_split_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_split_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    const std::vector<ModelFile> current = active_plate == m_model_split_plate_id
                                               ? m_store.models_for_plate(active_plate)
                                               : std::vector<ModelFile>{};
    const bool model_still_present = std::any_of(current.begin(), current.end(),
                                                 [this](const ModelFile& model) {
                                                     return model.id == m_model_split_model_id;
                                                 });
    if (active_plate != m_model_split_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_split_input_fingerprint || !model_still_present) {
        remove_outputs();
        m_model_split_status = "The model or plate changed while splitting. Apply the split again.";
        m_model_split_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_split_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<DerivedModelSource> sources;
    sources.reserve(result.outputs.size());
    for (const ModelSplitOutput& output : result.outputs)
        sources.push_back({output.path, output.client_name, "model/3mf", output.bytes});
    const auto replacements = m_store.replace_model_with_derived_sources(m_model_split_model_id,
                                                                         std::move(sources));
    if (!replacements || replacements->empty()) {
        remove_outputs();
        m_model_split_status = "The split geometry could not be added to the project.";
        m_model_split_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_split_status.c_str(), NoticeKind::error);
        return;
    }

    m_model_split_target.reset();
    m_model_split_status.clear();
    m_model_split_model_id = 0;
    m_selected_model_ids.clear();
    for (const ModelFile& replacement : *replacements)
        m_selected_model_ids.push_back(replacement.id);
    m_selected_model_id = replacements->front().id;
    refresh_models();
    start_model_preview();
    const std::string message = replacements->size() == 1
                                    ? "Model part split into " + std::to_string(result.piece_count) + " parts."
                                    : "Model split into " + std::to_string(replacements->size()) + " objects.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::create_model_repair_controls(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                                std::size_t object_index,
                                                std::optional<std::size_t> part_index)
{
    if (!ModelRepairJob::available())
        return;
    auto* entry = add_container(*parent, "model-repair-entry");
    auto* repair = entry->addNew<Wt::WPushButton>(part_index ? "Repair part" : "Repair object");
    repair->addStyleClass("button button-quiet structure-action model-repair-button");
    repair->setEnabled(!m_model_repair_running);
    repair->setToolTip("Rebuild the selected mesh as a closed, consistently oriented solid.");
    repair->clicked().connect([this, model_id, object_index, part_index]() {
        start_model_repair(model_id, object_index, part_index);
    });
    if (!m_model_repair_status.empty() && m_model_repair_model_id == model_id &&
        m_model_repair_object_index == object_index && m_model_repair_part_index == part_index) {
        auto* status = add_text(*entry, m_model_repair_status, "model-repair-status");
        if (m_model_repair_status_kind == NoticeKind::error)
            status->addStyleClass("model-repair-status-error");
        else if (m_model_repair_status_kind == NoticeKind::success)
            status->addStyleClass("model-repair-status-success");
    }
}

void PreparePanel::start_model_repair(std::uint64_t model_id, std::size_t object_index,
                                      std::optional<std::size_t> part_index)
{
    if (!ModelRepairJob::available()) {
        m_notify("This web build does not include the native mesh repair engine.", NoticeKind::error);
        return;
    }
    if (m_model_repair_running || m_model_repair_job.running()) {
        m_notify("Wait for the current mesh repair to finish.", NoticeKind::information);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    const auto model = std::find_if(models.begin(), models.end(), [model_id](const ModelFile& candidate) {
        return candidate.id == model_id;
    });
    if (model == models.end() || object_index >= model->objects.size() ||
        (part_index && *part_index >= model->objects[object_index].parts.size())) {
        m_notify("The selected mesh is no longer available.", NoticeKind::error);
        return;
    }

    ModelRepairRequest request;
    request.model_id = model_id;
    request.object_index = object_index;
    request.part_index = part_index;

    const std::uint64_t generation = ++m_model_repair_generation;
    m_model_repair_plate_id = plate_id;
    m_model_repair_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_repair_model_id = model_id;
    m_model_repair_object_index = object_index;
    m_model_repair_part_index = part_index;
    m_model_repair_running = true;
    m_model_repair_status = part_index ? "Repairing the selected part..." : "Repairing the object mesh...";
    m_model_repair_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_repair_job.start(
        *model, request, m_store.root(), "repair-" + std::to_string(generation),
        [this, alive, session_id, generation, updates](ModelRepairResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_model_repair(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_model_repair_running = false;
        m_model_repair_status = "A mesh repair is already running.";
        m_model_repair_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_repair_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_model_repair(std::uint64_t generation, ModelRepairResult result)
{
    if (generation != m_model_repair_generation)
        return;
    m_model_repair_running = false;
    const auto remove_output = [&result]() {
        if (result.path.empty())
            return;
        std::error_code error;
        std::filesystem::remove(result.path, error);
    };
    if (!result.success) {
        remove_output();
        m_model_repair_status = result.error.empty() ? "The selected mesh could not be repaired." : result.error;
        m_model_repair_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_repair_status.c_str(), NoticeKind::error);
        return;
    }
    if (!result.modified) {
        m_model_repair_status = "Mesh repair found no changes to make.";
        m_model_repair_status_kind = NoticeKind::information;
        refresh_models();
        m_notify(m_model_repair_status.c_str(), NoticeKind::information);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    const std::vector<ModelFile> current = active_plate == m_model_repair_plate_id
                                               ? m_store.models_for_plate(active_plate)
                                               : std::vector<ModelFile>{};
    const bool model_still_present = std::any_of(current.begin(), current.end(),
                                                 [this](const ModelFile& model) {
                                                     return model.id == m_model_repair_model_id;
                                                 });
    if (result.path.empty() || active_plate != m_model_repair_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_repair_input_fingerprint || !model_still_present) {
        remove_output();
        m_model_repair_status = "The model or plate changed while repairing. Start the repair again.";
        m_model_repair_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_repair_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<DerivedModelSource> sources;
    sources.push_back({result.path, result.client_name, "model/3mf", result.bytes});
    const auto replacements = m_store.replace_model_with_derived_sources(m_model_repair_model_id,
                                                                         std::move(sources));
    if (!replacements || replacements->size() != 1) {
        remove_output();
        m_model_repair_status = "The repaired mesh could not be added to the project.";
        m_model_repair_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_repair_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<std::string> changes;
    const auto add_change = [&](std::size_t count, const char* singular, const char* plural) {
        if (count != 0)
            changes.push_back(std::to_string(count) + " " + (count == 1 ? singular : plural));
    };
    add_change(result.welded_vertices, "welded vertex", "welded vertices");
    add_change(result.removed_triangles, "removed triangle", "removed triangles");
    add_change(result.reversed_shells, "reversed shell", "reversed shells");
    add_change(result.filled_holes, "filled hole", "filled holes");
    add_change(result.removed_shells, "removed shell", "removed shells");
    add_change(result.self_intersections, "fixed self-intersection", "fixed self-intersections");
    std::string summary = "Mesh repaired";
    if (!changes.empty()) {
        summary += ": ";
        for (std::size_t index = 0; index < changes.size(); ++index) {
            if (index != 0)
                summary += ", ";
            summary += changes[index];
        }
    }
    summary += '.';
    m_model_repair_status = summary;
    m_model_repair_status_kind = NoticeKind::success;
    m_selected_model_id = replacements->front().id;
    refresh_models();
    start_model_preview();
    m_notify(summary.c_str(), NoticeKind::success);
}

void PreparePanel::create_model_replace_controls(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                                 std::size_t object_index, std::size_t part_index,
                                                 const ModelPartState& part)
{
    if (!ModelReplaceJob::available())
        return;

    auto* entry = add_container(*parent, "model-replace-entry");
    auto* upload = entry->addNew<Wt::WFileUpload>();
    upload->addStyleClass("model-replace-file");
    upload->setFilters(".3mf,.amf,.drc,.fbx,.glb,.gltf,.obj,.ply,.step,.stl,.stp");
    upload->setDisabled(m_model_replace_running);
    auto* replace = entry->addNew<Wt::WPushButton>(
        m_model_replace_running ? "Replacing..." : "Replace part with file");
    replace->addStyleClass("button button-quiet structure-action model-replace-button");
    replace->setEnabled(!m_model_replace_running);
    replace->setToolTip("Replace " + part.name + " with a 3D file containing one object and one part.");
    replace->clicked().connect([upload, replace]() {
        replace->disable();
        upload->upload();
    });
    upload->uploaded().connect([this, upload, replace, model_id, object_index, part_index]() {
        replace->enable();
        start_model_replace(model_id, object_index, part_index, upload);
    });
    upload->fileTooLarge().connect([replace]() { replace->enable(); });

    if (!m_model_replace_status.empty() && m_model_replace_model_id == model_id &&
        m_model_replace_object_index == object_index && m_model_replace_part_index == part_index) {
        auto* status = add_text(*entry, m_model_replace_status, "model-replace-status");
        if (m_model_replace_status_kind == NoticeKind::error)
            status->addStyleClass("model-replace-status-error");
        else if (m_model_replace_status_kind == NoticeKind::success)
            status->addStyleClass("model-replace-status-success");
    }
}

void PreparePanel::start_model_replace(std::uint64_t model_id, std::size_t object_index,
                                       std::size_t part_index, Wt::WFileUpload* upload)
{
    if (!ModelReplaceJob::available()) {
        m_notify("This web build does not include the native model replacement engine.", NoticeKind::error);
        return;
    }
    if (m_model_replace_running || m_model_replace_job.running()) {
        m_notify("Wait for the current model part replacement to finish.", NoticeKind::information);
        return;
    }
    if (upload == nullptr || upload->uploadedFiles().size() != 1) {
        m_notify("Choose one 3D model file to replace the selected part.", NoticeKind::error);
        return;
    }

    const Wt::Http::UploadedFile& file = upload->uploadedFiles().front();
    const std::string client_name = clean_replacement_file_name(file.clientFileName());
    const std::string extension = replacement_extension(client_name);
    if (client_name.empty() || !supported_replacement_extension(extension)) {
        m_notify("Choose a supported 3D model file: 3MF, STL, OBJ, AMF, STEP, PLY, DRC, GLTF, GLB or FBX.",
                 NoticeKind::error);
        return;
    }

    std::error_code size_error;
    const std::uint64_t replacement_bytes = std::filesystem::file_size(file.spoolFileName(), size_error);
    if (size_error || replacement_bytes == 0 || replacement_bytes > SessionStore::max_file_size) {
        m_notify("The replacement file must be larger than 0 bytes and no larger than 1 GiB.", NoticeKind::error);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    const auto model = std::find_if(models.begin(), models.end(), [model_id](const ModelFile& candidate) {
        return candidate.id == model_id;
    });
    if (model == models.end() || object_index >= model->objects.size() ||
        part_index >= model->objects[object_index].parts.size()) {
        m_notify("The selected model part is no longer available.", NoticeKind::error);
        return;
    }

    const std::uint64_t generation = ++m_model_replace_generation;
    const std::filesystem::path staged_path =
        m_store.root() / ("replacement-" + std::to_string(model_id) + "-" + std::to_string(generation) + extension);
    std::error_code copy_error;
    std::filesystem::copy_file(file.spoolFileName(), staged_path,
                               std::filesystem::copy_options::overwrite_existing, copy_error);
    if (copy_error) {
        m_model_replace_status = "The replacement file could not be copied into the browser session.";
        m_model_replace_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_replace_status.c_str(), NoticeKind::error);
        return;
    }
    std::error_code copied_size_error;
    const std::uint64_t copied_bytes = std::filesystem::file_size(staged_path, copied_size_error);
    if (copied_size_error || copied_bytes != replacement_bytes) {
        std::error_code remove_error;
        std::filesystem::remove(staged_path, remove_error);
        m_model_replace_status = "The replacement file was not copied completely.";
        m_model_replace_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_replace_status.c_str(), NoticeKind::error);
        return;
    }

    ModelReplaceRequest request;
    request.model_id = model_id;
    request.object_index = object_index;
    request.part_index = part_index;
    request.replacement_path = staged_path;
    request.replacement_client_name = client_name;

    std::string output_prefix = "replace-" + std::to_string(model_id) + "-" + std::to_string(generation);
    unsigned unique_suffix = 2;
    while (std::filesystem::exists(m_store.root() / (output_prefix + "-1.3mf")))
        output_prefix = "replace-" + std::to_string(model_id) + "-" + std::to_string(generation) + "-" +
                        std::to_string(unique_suffix++);

    m_model_replace_plate_id = plate_id;
    m_model_replace_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_replace_model_id = model_id;
    m_model_replace_object_index = object_index;
    m_model_replace_part_index = part_index;
    m_model_replace_running = true;
    m_model_replace_status = "Replacing " + model->objects[object_index].parts[part_index].name + "...";
    m_model_replace_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_replace_job.start(
        *model, request, m_store.root(), output_prefix,
        [this, alive, session_id, generation, updates, staged_path](ModelReplaceResult result) {
            std::error_code cleanup_error;
            std::filesystem::remove(staged_path, cleanup_error);
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_model_replace(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        std::error_code remove_error;
        std::filesystem::remove(staged_path, remove_error);
        m_updates.release();
        m_model_replace_running = false;
        m_model_replace_status = "A model part replacement is already running.";
        m_model_replace_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_replace_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_model_replace(std::uint64_t generation, ModelReplaceResult result)
{
    if (generation != m_model_replace_generation) {
        if (!result.path.empty()) {
            std::error_code error;
            std::filesystem::remove(result.path, error);
        }
        return;
    }
    m_model_replace_running = false;
    const auto remove_output = [&result]() {
        if (result.path.empty())
            return;
        std::error_code error;
        std::filesystem::remove(result.path, error);
    };
    if (!result.success || result.path.empty()) {
        remove_output();
        m_model_replace_status = result.error.empty() ? "The selected model part could not be replaced."
                                                      : result.error;
        m_model_replace_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_replace_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    const std::vector<ModelFile> current = active_plate == m_model_replace_plate_id
                                               ? m_store.models_for_plate(active_plate)
                                               : std::vector<ModelFile>{};
    const auto current_model = std::find_if(current.begin(), current.end(), [this](const ModelFile& model) {
        return model.id == m_model_replace_model_id;
    });
    const bool target_still_present =
        current_model != current.end() && m_model_replace_object_index < current_model->objects.size() &&
        m_model_replace_part_index < current_model->objects[m_model_replace_object_index].parts.size();
    if (active_plate != m_model_replace_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_replace_input_fingerprint || !target_still_present) {
        remove_output();
        m_model_replace_status = "The model or plate changed while replacing the part. Choose the file again.";
        m_model_replace_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_replace_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<DerivedModelSource> sources;
    sources.push_back({result.path, result.client_name, "model/3mf", result.bytes});
    const auto replacements = m_store.replace_model_with_derived_sources(m_model_replace_model_id,
                                                                         std::move(sources));
    if (!replacements || replacements->size() != 1) {
        remove_output();
        m_model_replace_status = "The replaced model could not be added to the project.";
        m_model_replace_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_replace_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t replacement_id = replacements->front().id;
    m_model_replace_status.clear();
    m_model_replace_model_id = 0;
    m_selected_model_id = replacement_id;
    m_selected_model_ids = {replacement_id};
    refresh_models();
    start_model_preview();
    m_notify("Model part replaced from the uploaded file.", NoticeKind::success);
}

void PreparePanel::create_model_simplify_controls(Wt::WContainerWidget* parent, const ModelFile& model,
                                                  std::size_t object_index, std::size_t part_index,
                                                  const ModelPartState& part)
{
    if (!ModelSimplifyJob::available())
        return;

    const ModelSimplifyTarget target{model.id, object_index, part_index};
    const bool open = m_model_simplify_target && *m_model_simplify_target == target;
    auto* entry = add_container(*parent, "model-simplify-entry");
    auto* toggle = entry->addNew<Wt::WPushButton>(open ? "Close simplify" : "Simplify...");
    toggle->addStyleClass("button button-quiet structure-action model-simplify-toggle");
    toggle->setEnabled(!m_model_simplify_running);
    toggle->clicked().connect([this, target]() {
        if (m_model_simplify_target && *m_model_simplify_target == target)
            m_model_simplify_target.reset();
        else
            m_model_simplify_target = target;
        refresh_models();
    });
    if (!open)
        return;

    auto* card = add_container(*parent, "model-simplify-card");
    add_text(*card, "Simplify " + part.name, "model-simplify-title");
    add_text(*card,
             "Reduce this part's triangle count with OrcaSlicer's quadric edge-collapse engine. Existing native paint "
             "mappings are preserved through the simplification.",
             "model-simplify-help");

    auto* controls = add_container(*card, "model-simplify-controls");
    auto* ratio_field = add_container(*controls, "model-simplify-field");
    add_text(*ratio_field, "Triangle reduction (%)", "transform-label");
    auto* ratio = ratio_field->addNew<Wt::WLineEdit>("50");
    ratio->addStyleClass("transform-input model-simplify-ratio");
    ratio->setAttributeValue("aria-label", "Triangle reduction percentage");
    ratio->setEnabled(!m_model_simplify_running);

    if (!m_model_simplify_status.empty() && m_model_simplify_model_id == model.id &&
        m_model_simplify_object_index == object_index && m_model_simplify_part_index == part_index) {
        auto* status = add_text(*card, m_model_simplify_status, "model-simplify-status");
        if (m_model_simplify_status_kind == NoticeKind::error)
            status->addStyleClass("model-simplify-status-error");
        else if (m_model_simplify_status_kind == NoticeKind::success)
            status->addStyleClass("model-simplify-status-success");
    }

    auto* actions = add_container(*card, "model-simplify-actions");
    auto* close = actions->addNew<Wt::WPushButton>("Close");
    close->addStyleClass("button button-quiet");
    close->setEnabled(!m_model_simplify_running);
    close->clicked().connect([this]() {
        m_model_simplify_target.reset();
        refresh_models();
    });
    auto* apply = actions->addNew<Wt::WPushButton>(m_model_simplify_running ? "Simplifying..." : "Apply simplification");
    apply->addStyleClass("button button-primary model-simplify-apply");
    apply->setEnabled(!m_model_simplify_running);
    apply->clicked().connect([this, model_id = model.id, object_index, part_index, ratio]() {
        double percent = 0.0;
        if (!parse_decimal_in_range(ratio->text().toUTF8(), 0.01, 99.99, percent)) {
            m_notify("Simplification ratio must be greater than 0 and less than 100 percent.", NoticeKind::error);
            return;
        }
        start_model_simplify(model_id, object_index, part_index, percent);
    });
}

void PreparePanel::start_model_simplify(std::uint64_t model_id, std::size_t object_index,
                                        std::size_t part_index, double decimate_ratio_percent)
{
    if (!ModelSimplifyJob::available()) {
        m_notify("This web build does not include the native mesh simplification engine.", NoticeKind::error);
        return;
    }
    if (m_model_simplify_running || m_model_simplify_job.running()) {
        m_notify("Wait for the current mesh simplification to finish.", NoticeKind::information);
        return;
    }
    if (!std::isfinite(decimate_ratio_percent) || decimate_ratio_percent <= 0.0 ||
        decimate_ratio_percent >= 100.0) {
        m_notify("Simplification ratio must be greater than 0 and less than 100 percent.", NoticeKind::error);
        return;
    }

    const std::uint64_t plate_id = m_store.active_plate_id();
    const std::vector<ModelFile> models = m_store.models_for_plate(plate_id);
    const auto model = std::find_if(models.begin(), models.end(), [model_id](const ModelFile& candidate) {
        return candidate.id == model_id;
    });
    if (model == models.end() || object_index >= model->objects.size() ||
        part_index >= model->objects[object_index].parts.size()) {
        m_notify("The selected model part is no longer available.", NoticeKind::error);
        return;
    }

    ModelSimplifyRequest request;
    request.model_id = model_id;
    request.object_index = object_index;
    request.part_index = part_index;
    request.decimate_ratio_percent = decimate_ratio_percent;

    const std::uint64_t generation = ++m_model_simplify_generation;
    m_model_simplify_plate_id = plate_id;
    m_model_simplify_input_fingerprint = m_store.slice_fingerprint(plate_id);
    m_model_simplify_model_id = model_id;
    m_model_simplify_object_index = object_index;
    m_model_simplify_part_index = part_index;
    m_model_simplify_running = true;
    m_model_simplify_status = "Simplifying " + model->objects[object_index].parts[part_index].name + "...";
    m_model_simplify_status_kind = NoticeKind::information;

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_model_simplify_job.start(
        *model, request, m_store.root(), "simplify-" + std::to_string(generation),
        [this, alive, session_id, generation, updates](ModelSimplifyResult result) {
            post_to_session(session_id, alive,
                            [this, generation, result = std::move(result)]() mutable {
                                finish_model_simplify(generation, std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        m_model_simplify_running = false;
        m_model_simplify_status = "A mesh simplification is already running.";
        m_model_simplify_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_simplify_status.c_str(), NoticeKind::error);
        return;
    }
    refresh_models();
}

void PreparePanel::finish_model_simplify(std::uint64_t generation, ModelSimplifyResult result)
{
    if (generation != m_model_simplify_generation)
        return;
    m_model_simplify_running = false;
    const auto remove_output = [&result]() {
        if (result.path.empty())
            return;
        std::error_code error;
        std::filesystem::remove(result.path, error);
    };
    if (!result.success || result.path.empty()) {
        remove_output();
        m_model_simplify_status = result.error.empty()
                                      ? "The selected model part could not be simplified."
                                      : result.error;
        m_model_simplify_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_simplify_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t active_plate = m_store.active_plate_id();
    const std::vector<ModelFile> current = active_plate == m_model_simplify_plate_id
                                               ? m_store.models_for_plate(active_plate)
                                               : std::vector<ModelFile>{};
    const bool model_still_present = std::any_of(current.begin(), current.end(),
                                                 [this](const ModelFile& model) {
                                                     return model.id == m_model_simplify_model_id;
                                                 });
    if (active_plate != m_model_simplify_plate_id ||
        m_store.slice_fingerprint(active_plate) != m_model_simplify_input_fingerprint || !model_still_present) {
        remove_output();
        m_model_simplify_status = "The model or plate changed while simplifying. Apply it again.";
        m_model_simplify_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_simplify_status.c_str(), NoticeKind::error);
        return;
    }

    std::vector<DerivedModelSource> sources;
    sources.push_back({result.path, result.client_name, "model/3mf", result.bytes});
    const auto replacements = m_store.replace_model_with_derived_sources(m_model_simplify_model_id,
                                                                         std::move(sources));
    if (!replacements || replacements->size() != 1) {
        remove_output();
        m_model_simplify_status = "The simplified model could not be added to the project.";
        m_model_simplify_status_kind = NoticeKind::error;
        refresh_models();
        m_notify(m_model_simplify_status.c_str(), NoticeKind::error);
        return;
    }

    const std::uint64_t replacement_id = replacements->front().id;
    m_model_simplify_target.reset();
    m_model_simplify_status.clear();
    m_model_simplify_model_id = 0;
    m_selected_model_id = replacement_id;
    refresh_models();
    start_model_preview();
    const std::string message = "Mesh simplified from " + std::to_string(result.original_triangles) + " to " +
                                std::to_string(result.simplified_triangles) + " triangles.";
    m_notify(message.c_str(), NoticeKind::success);
}

void PreparePanel::create_primitive_controls(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                             std::size_t object_index, bool structure_resolved)
{
    auto* card = add_container(*parent, "primitive-add-card");
    add_text(*card, "Add primitive volume", "primitive-add-title");
    if (!structure_resolved) {
        add_text(*card, "Primitive controls become available when the native model structure is ready.",
                 "primitive-add-help");
        return;
    }
    add_text(*card, "Create an editable model part, negative cut, parameter modifier or support volume.",
             "primitive-add-help");
    auto* controls = add_container(*card, "primitive-add-controls");
    auto* kind = controls->addNew<Wt::WComboBox>();
    kind->addStyleClass("profile-combo primitive-kind-combo");
    kind->setAttributeValue("aria-label", "Primitive volume kind");
    for (std::size_t index = 0; index < std::size(editable_part_kind_values); ++index)
        kind->addItem(editable_part_kind_labels[index]);
    kind->setCurrentIndex(1);

    double default_size = 10.0;
    if (m_model_preview_data && m_model_preview_data->bed_vertex_count > 0) {
        const double width = m_model_preview_data->bed_maximum[0] - m_model_preview_data->bed_minimum[0];
        const double height = m_model_preview_data->bed_maximum[1] - m_model_preview_data->bed_minimum[1];
        if (std::isfinite(width) && std::isfinite(height) && width > 0.0 && height > 0.0)
            default_size = std::clamp(0.1 * std::max(width, height), 5.0, 100.0);
    }
    add_text(*controls, "Base size", "primitive-add-label");
    auto* size = controls->addNew<Wt::WLineEdit>(format_number(default_size));
    size->addStyleClass("transform-input primitive-add-size");
    size->setAttributeValue("aria-label", "Primitive base size in millimeters");
    for (std::size_t shape_index = 0; shape_index < std::size(primitive_shape_values); ++shape_index) {
        auto* add = controls->addNew<Wt::WPushButton>(std::string("Add ") + primitive_shape_labels[shape_index]);
        add->addStyleClass("button button-secondary primitive-add-action");
        add->clicked().connect([this, model_id, object_index, shape_index, kind, size]() {
            double value = 0.0;
            if (!parse_decimal_in_range(size->text().toUTF8(), 0.1, 10000.0, value)) {
                m_notify("Primitive size must be a number from 0.1 to 10000 mm.", NoticeKind::error);
                return;
            }
            const int kind_index = kind->currentIndex();
            if (kind_index < 0 || static_cast<std::size_t>(kind_index) >= std::size(editable_part_kind_values)) {
                m_notify("Choose a primitive volume kind.", NoticeKind::error);
                return;
            }
            ModelPartState primitive;
            primitive.kind = editable_part_kind_values[kind_index];
            primitive.primitive_shape = primitive_shape_values[shape_index];
            if (primitive.primitive_shape == "cube")
                primitive.primitive_size = {value, value, value};
            else if (primitive.primitive_shape == "cylinder" || primitive.primitive_shape == "cone")
                primitive.primitive_size = {value, value};
            else if (primitive.primitive_shape == "sphere")
                primitive.primitive_size = {value};
            else
                primitive.primitive_size = {value, std::max(0.5, value * 0.25)};
            if (!m_store.add_model_primitive(model_id, object_index, std::move(primitive))) {
                m_notify("The primitive volume could not be added to this object.", NoticeKind::error);
                return;
            }
            refresh_models();
            start_model_preview();
            const std::string message = primitive_shape_label(primitive_shape_values[shape_index]) +
                                        std::string(" volume added.");
            m_notify(message.c_str(), NoticeKind::success);
        });
    }
}

void PreparePanel::render_primitive_editor(Wt::WContainerWidget* parent, std::uint64_t model_id,
                                           std::size_t object_index, std::size_t part_index,
                                           const ModelPartState& part)
{
    auto* editor = add_container(*parent, "primitive-editor");
    add_text(*editor, primitive_geometry_summary(part), "primitive-editor-title");
    add_text(*editor, "Dimensions and offsets use the uploaded model coordinates; file transforms move the primitive with the object.",
             "primitive-editor-help");
    auto* grid = add_container(*editor, "primitive-editor-grid");
    auto add_input = [&](const std::string& label, double value, Wt::WLineEdit*& target) {
        auto* field = add_container(*grid, "primitive-field");
        add_text(*field, label, "primitive-field-label");
        target = field->addNew<Wt::WLineEdit>(format_number(value));
        target->addStyleClass("transform-input primitive-input");
        target->setAttributeValue("aria-label", label);
    };
    std::size_t shape_index = 0;
    while (shape_index < std::size(primitive_shape_values) &&
           part.primitive_shape != primitive_shape_values[shape_index])
        ++shape_index;
    const std::size_t dimension_count = model_primitive_dimensions(part.primitive_shape);
    std::vector<Wt::WLineEdit*> dimensions;
    dimensions.reserve(dimension_count);
    for (std::size_t index = 0; index < dimension_count; ++index) {
        Wt::WLineEdit* input = nullptr;
        const char* label = shape_index < std::size(primitive_shape_values)
                                ? primitive_dimension_labels[shape_index][index]
                                : "Size";
        add_input(label, part.primitive_size[index], input);
        dimensions.push_back(input);
    }
    std::array<Wt::WLineEdit*, 3> offsets{};
    std::array<Wt::WLineEdit*, 3> rotations{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const char* axis_name = axis == 0 ? "X" : axis == 1 ? "Y" : "Z";
        add_input(std::string("Offset ") + axis_name, part.primitive_offset[axis], offsets[axis]);
    }
    for (std::size_t axis = 0; axis < 3; ++axis) {
        const char* axis_name = axis == 0 ? "X" : axis == 1 ? "Y" : "Z";
        add_input(std::string("Rotate ") + axis_name, part.primitive_rotation[axis], rotations[axis]);
    }

    auto* actions = add_container(*editor, "primitive-editor-actions");
    auto* close = actions->addNew<Wt::WPushButton>("Close geometry");
    close->addStyleClass("button button-quiet");
    close->clicked().connect([this]() {
        m_primitive_editor_target.reset();
        refresh_models();
    });
    auto* remove = actions->addNew<Wt::WPushButton>("Remove primitive");
    remove->addStyleClass("button button-quiet");
    remove->clicked().connect([this, model_id, object_index, part_index]() {
        if (!m_store.remove_model_primitive(model_id, object_index, part_index)) {
            m_notify("The primitive could not be removed; each object must keep a model part.", NoticeKind::error);
            return;
        }
        m_primitive_editor_target.reset();
        refresh_models();
        start_model_preview();
        m_notify("Primitive volume removed.", NoticeKind::success);
    });
    auto* apply = actions->addNew<Wt::WPushButton>("Apply geometry");
    apply->addStyleClass("button button-primary");
    apply->clicked().connect([this, model_id, object_index, part_index, dimensions, offsets, rotations]() {
        std::vector<double> sizes;
        sizes.reserve(dimensions.size());
        for (Wt::WLineEdit* input : dimensions) {
            double value = 0.0;
            if (!parse_decimal_in_range(input->text().toUTF8(), 0.001, 10000.0, value)) {
                m_notify("Primitive dimensions must be greater than 0 and no more than 10000 mm.",
                         NoticeKind::error);
                return;
            }
            sizes.push_back(value);
        }
        std::array<double, 3> offset{};
        std::array<double, 3> rotation{};
        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (!parse_decimal_in_range(offsets[axis]->text().toUTF8(), -10000.0, 10000.0, offset[axis])) {
                m_notify("Primitive offsets must be between -10000 and 10000 mm.", NoticeKind::error);
                return;
            }
            if (!parse_decimal_in_range(rotations[axis]->text().toUTF8(), -3600.0, 3600.0, rotation[axis])) {
                m_notify("Primitive rotations must be between -3600 and 3600 degrees.", NoticeKind::error);
                return;
            }
        }
        if (!m_store.set_model_primitive_geometry(model_id, object_index, part_index, std::move(sizes), offset,
                                                  rotation)) {
            m_notify("The primitive geometry could not be updated.", NoticeKind::error);
            return;
        }
        refresh_models();
        start_model_preview();
        m_notify("Primitive geometry updated.", NoticeKind::success);
    });
}

void PreparePanel::refresh_models()
{
    refresh_plate_bar();
    m_model_settings_editor = nullptr;
    m_model_list->clear();
    const auto active_plate_id = m_store.active_plate_id();
    const auto models = m_store.models_for_plate(active_plate_id);
    if (models.empty()) {
        m_model_settings_target.reset();
        m_primitive_editor_target.reset();
        m_selected_model_id = 0;
        m_selected_model_ids.clear();
        add_text(*m_model_list, "No models on this plate", "empty-state-title");
        add_text(*m_model_list, "Upload a model or move one here from another build plate.", "muted-copy");
        update_history_buttons();
        update_model_batch_controls(models);
        if (m_project_changed)
            m_project_changed();
        return;
    }
    m_selected_model_ids.erase(
        std::remove_if(m_selected_model_ids.begin(), m_selected_model_ids.end(), [&](std::uint64_t id) {
            return std::none_of(models.begin(), models.end(), [id](const ModelFile& model) { return model.id == id; });
        }),
        m_selected_model_ids.end());
    if (std::none_of(models.begin(), models.end(), [this](const ModelFile& model) {
            return model.id == m_selected_model_id;
        }))
        m_selected_model_id = 0;

    if (m_model_settings_target) {
        const auto target_model = std::find_if(models.begin(), models.end(), [&](const ModelFile& model) {
            return model.id == m_model_settings_target->model_id;
        });
        bool valid = target_model != models.end() && m_model_settings_target->object_index < target_model->objects.size();
        if (valid && m_model_settings_target->part_index) {
            valid = *m_model_settings_target->part_index <
                    target_model->objects[m_model_settings_target->object_index].parts.size();
            if (valid) {
                valid = target_model->objects[m_model_settings_target->object_index]
                            .parts[*m_model_settings_target->part_index]
                            .kind != "negative_part";
            }
        }
        if (!valid)
            m_model_settings_target.reset();
    }
    if (m_primitive_editor_target) {
        const auto target_model = std::find_if(models.begin(), models.end(), [&](const ModelFile& model) {
            return model.id == m_primitive_editor_target->model_id;
        });
        bool valid = target_model != models.end() &&
                     m_primitive_editor_target->object_index < target_model->objects.size() &&
                     m_primitive_editor_target->part_index &&
                     *m_primitive_editor_target->part_index <
                         target_model->objects[m_primitive_editor_target->object_index].parts.size();
        if (valid) {
            const ModelPartState& part =
                target_model->objects[m_primitive_editor_target->object_index]
                    .parts[*m_primitive_editor_target->part_index];
            valid = !part.primitive_shape.empty();
        }
        if (!valid)
            m_primitive_editor_target.reset();
    }
    if (m_model_cut_target) {
        const auto target_model = std::find_if(models.begin(), models.end(), [&](const ModelFile& model) {
            return model.id == m_model_cut_target->model_id;
        });
        if (target_model == models.end() || m_model_cut_target->object_index >= target_model->objects.size())
            m_model_cut_target.reset();
    }
    if (m_model_split_target) {
        const auto target_model = std::find_if(models.begin(), models.end(), [&](const ModelFile& model) {
            return model.id == m_model_split_target->model_id;
        });
        if (target_model == models.end() || m_model_split_target->object_index >= target_model->objects.size())
            m_model_split_target.reset();
    }
    if (m_model_simplify_target) {
        const auto target_model = std::find_if(models.begin(), models.end(), [&](const ModelFile& model) {
            return model.id == m_model_simplify_target->model_id;
        });
        if (target_model == models.end() || m_model_simplify_target->object_index >= target_model->objects.size() ||
            m_model_simplify_target->part_index >=
                target_model->objects[m_model_simplify_target->object_index].parts.size())
            m_model_simplify_target.reset();
    }

    const auto add_settings_editor = [this](Wt::WContainerWidget* host, const ModelFile& model,
                                            std::size_t object_index, std::optional<std::size_t> part_index,
                                            const std::string& title) {
        const NativeSettingScope scope =
            part_index ? NativeSettingScope::part : NativeSettingScope::object;
        const std::uint64_t id = model.id;
        NativeSettingsCallbacks callbacks;
        callbacks.definitions = [this, scope]() {
            return model_setting_definitions(m_settings.snapshot(), scope);
        };
        callbacks.context_key = [this, id, object_index, part_index, scope]() {
            std::string key = profile_selection_key(m_settings.snapshot());
            key.push_back('\x1e');
            key += std::to_string(id);
            key.push_back(':');
            key += std::to_string(object_index);
            key.push_back(':');
            key += part_index ? std::to_string(*part_index) : std::string("-");
            key.push_back(scope == NativeSettingScope::part ? 'p' : 'o');
            return key;
        };
        callbacks.overrides = [this, id, object_index, part_index]() {
            const auto config = part_index ? m_store.model_part_config(id, object_index, *part_index)
                                           : m_store.model_object_config(id, object_index);
            return config.value_or(NativeOverrideMap{});
        };
        callbacks.validate = [this, scope](const NativeOverrideMap& overrides, std::string& error) {
            return validate_model_overrides(m_settings.snapshot(), scope, overrides, error);
        };
        callbacks.commit = [this, id, object_index, part_index](const NativeOverrideMap& overrides,
                                                                std::string& error) {
            const bool saved = part_index ? m_store.set_model_part_config(id, object_index, *part_index, overrides)
                                          : m_store.set_model_object_config(id, object_index, overrides);
            if (!saved) {
                error = "The selected object or part is no longer available.";
                return false;
            }
            update_history_buttons();
            if (m_project_changed)
                m_project_changed();
            error.clear();
            return true;
        };
        auto* editor = host->addNew<NativeSettingsEditor>(
            std::move(callbacks), m_notify, title,
            "Override native print settings for this target. Blank values inherit the object, part or global settings.",
            "Inherited");
        editor->addStyleClass("model-settings-editor");
        m_model_settings_editor = editor;
    };

    for (const auto& model : models) {
        auto* item = add_container(*m_model_list, "model-item");
        if (model.id == m_selected_model_id)
            item->addStyleClass("model-item-selected");
        auto* row = add_container(*item, "model-row");
        auto* batch_select = row->addNew<Wt::WCheckBox>();
        batch_select->addStyleClass("model-batch-check");
        batch_select->setChecked(std::find(m_selected_model_ids.begin(), m_selected_model_ids.end(), model.id) !=
                                 m_selected_model_ids.end());
        batch_select->setAttributeValue("aria-label", std::string("Select ") + model.client_name +
                                                         " for batch actions");
        batch_select->changed().connect([this, id = model.id, batch_select]() {
            set_model_batch_selected(id, batch_select->isChecked());
        });
        auto* badge = add_container(*row, "file-badge");
        const auto extension = model.stored_path.extension().string();
        add_text(*badge, extension.empty() ? "3D" : extension.substr(1), "file-badge-text");

        auto* details = add_container(*row, "model-details");
        add_text(*details, model.client_name, "model-name");
        add_text(*details, model_structure_summary(model), "model-meta");
        auto* select = row->addNew<Wt::WPushButton>(model.id == m_selected_model_id ? "Focused" : "Focus");
        select->addStyleClass("button button-quiet model-select");
        select->clicked().connect([this, id = model.id]() { select_model(id); });

        auto* rename_row = add_container(*item, "model-rename model-rename-top");
        auto* rename_input = rename_row->addNew<Wt::WLineEdit>(model.client_name);
        rename_input->addStyleClass("transform-input model-rename-input");
        rename_input->setPlaceholderText("Model name");
        auto* rename = rename_row->addNew<Wt::WPushButton>("Rename");
        rename->addStyleClass("button button-quiet transform-object-action");
        rename->clicked().connect([this, id = model.id, rename_input]() {
            if (!m_store.rename_model(id, rename_input->text().toUTF8())) {
                m_notify("Enter a non-empty model name.", NoticeKind::error);
                return;
            }
            refresh_models();
            m_notify("Model renamed.", NoticeKind::success);
        });
        auto* file_state = add_container(*item, "model-file-state");
        auto* file_visible = file_state->addNew<Wt::WCheckBox>("Visible");
        file_visible->addStyleClass("structure-toggle");
        file_visible->setChecked(model.visible);
        file_visible->changed().connect([this, id = model.id, file_visible]() {
            if (!m_store.set_model_visible(id, file_visible->isChecked()))
                return;
            refresh_models();
            start_model_preview();
        });
        auto* file_printable = file_state->addNew<Wt::WCheckBox>("Printable");
        file_printable->addStyleClass("structure-toggle");
        file_printable->setChecked(model.printable);
        file_printable->changed().connect([this, id = model.id, file_printable]() {
            if (!m_store.set_model_printable(id, file_printable->isChecked()))
                return;
            refresh_models();
        });

        auto* structure = add_container(*item, "model-structure");
        if (model.objects.empty()) {
            add_text(*structure, "Object and part controls load with the native preview.", "structure-empty");
        } else {
            for (std::size_t object_index = 0; object_index < model.objects.size(); ++object_index) {
                const ModelObjectState& object = model.objects[object_index];
                auto* object_node = add_container(*structure, "object-node");
                auto* object_heading = add_container(*object_node, "object-heading");
                auto* object_badge = add_container(*object_heading, "structure-badge");
                add_text(*object_badge, "OBJECT", "structure-badge-text");
                add_text(*object_heading, object.name, "object-name");
                add_text(*object_heading,
                         std::to_string(object.instance_count) +
                             (object.instance_count == 1 ? " instance" : " instances"),
                         "object-meta");

                create_model_cut_controls(object_node, model, object_index, object);
                create_model_split_controls(object_node, model, object_index, object);
                create_model_repair_controls(object_node, model.id, object_index, std::nullopt);

                auto* object_states = add_container(*object_node, "object-states");
                auto* object_visible = object_states->addNew<Wt::WCheckBox>("Visible");
                object_visible->addStyleClass("structure-toggle");
                object_visible->setChecked(object.visible);
                object_visible->changed().connect(
                    [this, id = model.id, object_index, object_visible]() {
                        if (!m_store.set_model_object_visible(id, object_index, object_visible->isChecked()))
                            return;
                        refresh_models();
                        start_model_preview();
                    });
                auto* object_printable = object_states->addNew<Wt::WCheckBox>("Printable");
                object_printable->addStyleClass("structure-toggle");
                object_printable->setChecked(object.printable);
                object_printable->changed().connect(
                    [this, id = model.id, object_index, object_printable]() {
                        if (!m_store.set_model_object_printable(id, object_index, object_printable->isChecked()))
                            return;
                        refresh_models();
                    });

                if (object.instances.size() > 1) {
                    auto* instance_list = add_container(*object_node, "instance-list");
                    for (std::size_t instance_index = 0; instance_index < object.instances.size(); ++instance_index) {
                        const ModelInstanceState& instance = object.instances[instance_index];
                        auto* instance_row = add_container(*instance_list, "instance-node");
                        add_text(*instance_row, "INSTANCE " + std::to_string(instance_index + 1), "instance-index");
                        auto* instance_visible = instance_row->addNew<Wt::WCheckBox>("Visible");
                        instance_visible->addStyleClass("structure-toggle instance-toggle");
                        instance_visible->setChecked(instance.visible);
                        instance_visible->changed().connect(
                            [this, id = model.id, object_index, instance_index, instance_visible]() {
                                if (!m_store.set_model_instance_visible(id, object_index, instance_index,
                                                                        instance_visible->isChecked()))
                                    return;
                                refresh_models();
                                start_model_preview();
                            });
                        auto* instance_printable = instance_row->addNew<Wt::WCheckBox>("Printable");
                        instance_printable->addStyleClass("structure-toggle instance-toggle");
                        instance_printable->setChecked(instance.printable);
                        instance_printable->changed().connect(
                            [this, id = model.id, object_index, instance_index, instance_printable]() {
                                if (!m_store.set_model_instance_printable(id, object_index, instance_index,
                                                                          instance_printable->isChecked()))
                                    return;
                                refresh_models();
                            });
                    }
                }

                auto* object_rename = add_container(*object_node, "structure-rename");
                auto* object_name = object_rename->addNew<Wt::WLineEdit>(object.name);
                object_name->addStyleClass("transform-input structure-name-input");
                object_name->setPlaceholderText("Object name");
                object_name->setAttributeValue("aria-label", "Object name");
                auto* rename_object = object_rename->addNew<Wt::WPushButton>("Rename object");
                rename_object->addStyleClass("button button-quiet structure-action");
                rename_object->clicked().connect([this, id = model.id, object_index, object_name]() {
                    if (!m_store.rename_model_object(id, object_index, object_name->text().toUTF8())) {
                        m_notify("Enter a non-empty object name.", NoticeKind::error);
                        return;
                    }
                    refresh_models();
                });
                if (object.config_resolved) {
                    const ModelSettingsTarget target{model.id, object_index, std::nullopt};
                    const bool open = m_model_settings_target && *m_model_settings_target == target;
                    auto* object_settings =
                        object_rename->addNew<Wt::WPushButton>(open ? "Hide object settings" : "Object settings");
                    object_settings->addStyleClass("button button-quiet structure-action");
                    object_settings->clicked().connect([this, target]() {
                        if (m_model_settings_target && *m_model_settings_target == target)
                            m_model_settings_target.reset();
                        else
                            m_model_settings_target = target;
                        refresh_models();
                    });
                }

                create_layer_profile_controls(object_node, model.id, object_index, object);
                create_primitive_controls(object_node, model.id, object_index, model.structure_resolved);

                if (!object.parts.empty()) {
                    auto* parts = add_container(*object_node, "part-list");
                    for (std::size_t part_index = 0; part_index < object.parts.size(); ++part_index) {
                        const ModelPartState& part = object.parts[part_index];
                        auto* part_node = add_container(*parts, "part-node");
                        auto* part_heading = add_container(*part_node, "part-heading");
                        if (editable_part_kind(part.kind)) {
                            auto* kind_combo = part_heading->addNew<Wt::WComboBox>();
                            kind_combo->addStyleClass("profile-combo part-kind-combo");
                            int selected_kind = 0;
                            for (std::size_t kind_index = 0; kind_index < std::size(editable_part_kind_values);
                                 ++kind_index) {
                                kind_combo->addItem(editable_part_kind_labels[kind_index]);
                                if (part.kind == editable_part_kind_values[kind_index])
                                    selected_kind = static_cast<int>(kind_index);
                            }
                            kind_combo->setCurrentIndex(selected_kind);
                            kind_combo->changed().connect([this, id = model.id, object_index, part_index, kind_combo]() {
                                const int index = kind_combo->currentIndex();
                                if (index < 0 || static_cast<std::size_t>(index) >= std::size(editable_part_kind_values))
                                    return;
                                if (!m_store.set_model_part_kind(id, object_index, part_index,
                                                                 editable_part_kind_values[index])) {
                                    m_notify("Each object must keep at least one model part.", NoticeKind::error);
                                    refresh_models();
                                    return;
                                }
                                refresh_models();
                                start_model_preview();
                            });
                        } else {
                            add_text(*part_heading, part_kind_label(part.kind), "part-kind");
                        }
                        add_text(*part_heading, part.name, "part-name");
                        if (!part.primitive_shape.empty())
                            add_text(*part_heading, primitive_geometry_summary(part), "primitive-geometry-summary");
                        auto* part_visible = part_heading->addNew<Wt::WCheckBox>("Visible");
                        part_visible->addStyleClass("structure-toggle part-visible");
                        part_visible->setChecked(part.visible);
                        if (!part_preview_visible(part.kind)) {
                            part_visible->setEnabled(false);
                            part_visible->setToolTip("Seam-paint modifiers are not rendered in the WebGL preview yet.");
                        }
                        part_visible->changed().connect(
                            [this, id = model.id, object_index, part_index, part_visible]() {
                                if (!m_store.set_model_part_visible(id, object_index, part_index,
                                                                    part_visible->isChecked()))
                                    return;
                                refresh_models();
                                start_model_preview();
                            });

                        auto* part_rename = add_container(*part_node, "structure-rename part-rename");
                        auto* part_name = part_rename->addNew<Wt::WLineEdit>(part.name);
                        part_name->addStyleClass("transform-input structure-name-input");
                        part_name->setPlaceholderText("Part name");
                        part_name->setAttributeValue("aria-label", "Part name");
                        auto* rename_part = part_rename->addNew<Wt::WPushButton>("Rename part");
                        rename_part->addStyleClass("button button-quiet structure-action");
                        rename_part->clicked().connect(
                            [this, id = model.id, object_index, part_index, part_name]() {
                                if (!m_store.rename_model_part(id, object_index, part_index,
                                                               part_name->text().toUTF8())) {
                                    m_notify("Enter a non-empty part name.", NoticeKind::error);
                                    return;
                                }
                                refresh_models();
                            });
                        if (part.config_resolved && part.kind != "negative_part") {
                            const ModelSettingsTarget target{model.id, object_index, part_index};
                            const bool open = m_model_settings_target && *m_model_settings_target == target;
                            auto* part_settings =
                                part_rename->addNew<Wt::WPushButton>(open ? "Hide part settings" : "Part settings");
                            part_settings->addStyleClass("button button-quiet structure-action");
                            part_settings->clicked().connect([this, target]() {
                                if (m_model_settings_target && *m_model_settings_target == target)
                                    m_model_settings_target.reset();
                                else
                                    m_model_settings_target = target;
                                refresh_models();
                            });
                        }
                        if (!part.primitive_shape.empty()) {
                            const ModelSettingsTarget target{model.id, object_index, part_index};
                            const bool open = m_primitive_editor_target && *m_primitive_editor_target == target;
                            auto* geometry =
                                part_rename->addNew<Wt::WPushButton>(open ? "Hide geometry" : "Edit geometry");
                            geometry->addStyleClass("button button-quiet structure-action");
                            geometry->clicked().connect([this, target]() {
                                if (m_primitive_editor_target && *m_primitive_editor_target == target)
                                    m_primitive_editor_target.reset();
                                else
                                    m_primitive_editor_target = target;
                                refresh_models();
                            });
                        }
                        create_model_simplify_controls(part_node, model, object_index, part_index, part);
                        create_model_replace_controls(part_node, model.id, object_index, part_index, part);
                        create_model_repair_controls(part_node, model.id, object_index, part_index);
                        if (m_primitive_editor_target &&
                            *m_primitive_editor_target == ModelSettingsTarget{model.id, object_index, part_index}) {
                            render_primitive_editor(part_node, model.id, object_index, part_index, part);
                        }
                        if (m_model_settings_target &&
                            *m_model_settings_target == ModelSettingsTarget{model.id, object_index, part_index}) {
                            add_settings_editor(part_node, model, object_index, part_index,
                                                "Part settings: " + part.name);
                        }
                    }
                }
                if (m_model_settings_target &&
                    *m_model_settings_target == ModelSettingsTarget{model.id, object_index, std::nullopt}) {
                    add_settings_editor(object_node, model, object_index, std::nullopt,
                                        "Object settings: " + object.name);
                }
            }
        }
        auto* transform = add_container(*item, "model-transform");
        auto add_field = [&](const char* label, double value) {
            auto* field = add_container(*transform, "transform-field");
            add_text(*field, label, "transform-label");
            auto* input = field->addNew<Wt::WLineEdit>(format_number(value));
            input->addStyleClass("transform-input");
            return input;
        };
        auto* x = add_field("X mm", model.transform.x_mm);
        auto* y = add_field("Y mm", model.transform.y_mm);
        auto* z = add_field("Z mm", model.transform.z_mm);
        auto* rotation_x = add_field("Rotate X", model.transform.rotation_x_degrees);
        auto* rotation_y = add_field("Rotate Y", model.transform.rotation_y_degrees);
        auto* rotation = add_field("Rotate Z", model.transform.rotation_z_degrees);
        auto* scale = add_field("Scale", model.transform.scale);
        auto add_mirror = [&](const char* label, bool checked) {
            auto* mirror = transform->addNew<Wt::WCheckBox>(label);
            mirror->addStyleClass("mirror-toggle");
            mirror->setChecked(checked);
            return mirror;
        };
        auto* mirror_x = add_mirror("Mirror X", model.transform.mirror_x);
        auto* mirror_y = add_mirror("Mirror Y", model.transform.mirror_y);
        auto* mirror_z = add_mirror("Mirror Z", model.transform.mirror_z);
        auto* apply = transform->addNew<Wt::WPushButton>("Apply");
        apply->addStyleClass("button button-secondary transform-apply");
        auto* object_actions = add_container(*transform, "transform-object-actions");
        auto* duplicate = object_actions->addNew<Wt::WPushButton>("Duplicate");
        duplicate->addStyleClass("button button-quiet transform-object-action");
        duplicate->clicked().connect([this, id = model.id]() { duplicate_model(id); });
        auto* remove = object_actions->addNew<Wt::WPushButton>("Delete");
        remove->addStyleClass("button button-quiet transform-object-action");
        remove->clicked().connect([this, id = model.id]() {
            if (m_selected_model_id == id)
                m_selected_model_id = 0;
            m_store.remove_model(id);
            refresh_models();
            start_model_preview();
            m_notify("Model removed from the project.", NoticeKind::information);
        });
        auto* placement_actions = add_container(*transform, "transform-object-actions placement-actions");
        auto* center_on_bed = placement_actions->addNew<Wt::WPushButton>("Center on bed");
        center_on_bed->addStyleClass("button button-quiet transform-object-action");
        center_on_bed->clicked().connect([this, id = model.id]() { center_model_on_bed(id); });
        auto* drop_to_bed = placement_actions->addNew<Wt::WPushButton>("Drop to bed");
        drop_to_bed->addStyleClass("button button-quiet transform-object-action");
        drop_to_bed->clicked().connect([this, id = model.id]() { drop_model_to_bed(id); });
        auto* fit_to_bed = placement_actions->addNew<Wt::WPushButton>("Fit to bed");
        fit_to_bed->addStyleClass("button button-quiet transform-object-action");
        fit_to_bed->clicked().connect([this, id = model.id]() { fit_model_to_bed(id); });
        auto* rotate_z = placement_actions->addNew<Wt::WPushButton>("Rotate +90 Z");
        rotate_z->addStyleClass("button button-quiet transform-object-action");
        rotate_z->clicked().connect([this, id = model.id]() { rotate_model(id, 90.0); });
        auto* reset_transform = placement_actions->addNew<Wt::WPushButton>("Reset transform");
        reset_transform->addStyleClass("button button-quiet transform-object-action");
        reset_transform->clicked().connect([this, id = model.id]() { reset_model_transform(id); });
        apply->clicked().connect([this, id = model.id, x, y, z, rotation_x, rotation_y, rotation,
                                   scale, mirror_x, mirror_y, mirror_z]() {
            ModelTransformInput input;
            input.x = x->text().toUTF8();
            input.y = y->text().toUTF8();
            input.z = z->text().toUTF8();
            input.rotation_x = rotation_x->text().toUTF8();
            input.rotation_y = rotation_y->text().toUTF8();
            input.rotation_z = rotation->text().toUTF8();
            input.scale = scale->text().toUTF8();
            input.mirror_x = mirror_x->isChecked() ? "true" : "false";
            input.mirror_y = mirror_y->isChecked() ? "true" : "false";
            input.mirror_z = mirror_z->isChecked() ? "true" : "false";
            const ParsedModelTransform parsed = parse_model_transform(input);
            if (!parsed.ok) {
                m_notify(parsed.error.c_str(), NoticeKind::error);
                return;
            }
            if (!m_store.update_transform(id, parsed.transform)) {
                m_notify("The model is no longer part of this project.", NoticeKind::error);
                return;
            }
            update_history_buttons();
            if (m_project_changed)
                m_project_changed();
            m_notify("Model transform applied.", NoticeKind::success);
            start_model_preview();
        });
    }
    add_text(*m_model_list, plate_model_count(models.size()), "model-total");
    auto* arrange = m_model_list->addNew<Wt::WPushButton>("Auto-arrange");
    arrange->addStyleClass("button button-secondary arrange-button");
    arrange->setEnabled(!m_model_arrange_running);
    arrange->clicked().connect([this]() { arrange_models(); });
    auto* fill_bed_button = m_model_list->addNew<Wt::WPushButton>("Fill bed with copies");
    fill_bed_button->addStyleClass("button button-secondary arrange-button fill-bed-button");
    const bool can_fill_bed = !m_model_arrange_running && m_selected_model_ids.size() == 1 &&
                              m_selected_model_id != 0;
    fill_bed_button->setEnabled(can_fill_bed);
    fill_bed_button->setToolTip(can_fill_bed
                                    ? "Repeat the selected model's first printable instance across the available plate space."
                                    : "Select exactly one model to fill the build plate with copies.");
    fill_bed_button->clicked().connect([this]() { fill_bed(); });
    const bool show_arrange_status =
        !m_model_arrange_status.empty() &&
        (m_model_arrange_status_kind != NoticeKind::success ||
         (m_model_arrange_plate_id == active_plate_id &&
          m_model_arrange_input_fingerprint == m_store.slice_fingerprint(active_plate_id)));
    if (show_arrange_status) {
        auto* status = add_text(*m_model_list, m_model_arrange_status, "model-arrange-status");
        if (m_model_arrange_status_kind == NoticeKind::error)
            status->addStyleClass("model-arrange-status-error");
        else if (m_model_arrange_status_kind == NoticeKind::success)
            status->addStyleClass("model-arrange-status-success");
    }
    update_history_buttons();
    update_model_batch_controls(models);
    if (m_project_changed)
        m_project_changed();
    render_brim_ear_controls();
    update_brim_ear_view();
    render_paint_controls();
}

void PreparePanel::update_history_buttons()
{
    if (!m_undo_button || !m_redo_button)
        return;
    if (m_store.can_undo())
        m_undo_button->enable();
    else
        m_undo_button->disable();
    if (m_store.can_redo())
        m_redo_button->enable();
    else
        m_redo_button->disable();
}

void PreparePanel::update_settings_history_buttons()
{
    if (!m_settings_undo_button || !m_settings_redo_button)
        return;
    if (m_settings.can_undo())
        m_settings_undo_button->enable();
    else
        m_settings_undo_button->disable();
    if (m_settings.can_redo())
        m_settings_redo_button->enable();
    else
        m_settings_redo_button->disable();
}

void PreparePanel::refresh_saved_override_sets()
{
    if (!m_saved_override_combo)
        return;
    m_saved_override_combo->clear();
    const auto sets = m_settings.saved_sets();
    if (sets.empty()) {
        m_saved_override_combo->addItem("No saved setting sets");
        return;
    }
    for (const auto& set : sets)
        m_saved_override_combo->addItem(set.name);
    m_saved_override_combo->setCurrentIndex(0);
}

PreviewPanel::PreviewPanel(SessionStore& store, ProjectSettings& settings, const SliceViewState& state,
                           bool result_current,
                           const SliceViewState& imported_gcode_state,
                           std::function<void()> start_slice, std::function<void()> start_all_slices,
                           std::function<void()> cancel_slice,
                           std::function<bool(const std::filesystem::path&, const std::string&)> open_gcode,
                           std::function<void()> cancel_gcode_import)
    : m_settings(settings),
      m_plate_id(store.active_plate_id()),
      m_start_slice(std::move(start_slice)),
      m_start_all_slices(std::move(start_all_slices)),
      m_cancel_slice(std::move(cancel_slice)),
      m_open_gcode(std::move(open_gcode)),
      m_cancel_gcode_import(std::move(cancel_gcode_import)),
      m_gcode_import_available(GCodeImportJob::available())
{
    addStyleClass("workspace workspace-preview");
    auto* heading = add_container(*this, "workspace-heading");
    add_text(*heading, "Preview", "workspace-title");
    add_text(*heading, "Inspect layers and toolpaths before the print starts.", "workspace-subtitle");

    const auto models = store.models_for_plate(store.active_plate_id());
    std::size_t populated_plate_count = 0;
    for (const ModelPlate& plate : store.plates()) {
        if (!store.models_for_plate(plate.id).empty())
            ++populated_plate_count;
    }
    create_slice_controls(models, state, populated_plate_count);
    if (state.running)
        update_slice_progress(state.progress);
    else if (state.result) {
        if (result_current)
            show_slice_result(*state.result);
        else
            show_stale_slice_result();
    }
    create_gcode_import_area(imported_gcode_state);
    if (imported_gcode_state.running)
        show_imported_gcode_progress(imported_gcode_state.progress);
    else if (imported_gcode_state.result)
        show_imported_gcode_result(*imported_gcode_state.result);
}

void PreviewPanel::start_current_slice()
{
    if (m_start_button && m_start_button->isEnabled() && m_start_slice)
        m_start_slice();
}

void PreviewPanel::create_slice_controls(const std::vector<ModelFile>& models, const SliceViewState& state,
                                         std::size_t populated_plate_count)
{
    auto* card = add_container(*this, "panel-card slice-card");
    auto* heading = add_container(*card, "card-heading");
    auto* heading_copy = add_container(*heading, "slice-heading-copy");
    add_text(*heading_copy, "Slice", "card-title");
    const ProfileSelection profiles = m_settings.snapshot();
    add_text(*heading_copy, profiles.printer.empty() ? "No profile selected"
                                                     : profiles.printer + " · " + profiles.process,
             "muted-copy");
    add_text(*heading, plate_model_count(models.size()), "eyebrow");

    std::string ready_status;
    if (!SliceJob::slicing_available())
        ready_status = "This web build does not include the slicing engine.";
    else if (!models.empty())
        ready_status = "Ready to slice the active build plate.";
    else if (populated_plate_count > 0)
        ready_status = "This plate is empty. " + std::to_string(populated_plate_count) +
                       (populated_plate_count == 1 ? " other plate has models to slice."
                                                   : " other plates have models to slice.");
    else
        ready_status = "Add a model in Prepare before slicing.";
    m_slice_status = add_text(*card, ready_status,
                              "slice-status");

    m_progress = card->addNew<Wt::WProgressBar>();
    m_progress->addStyleClass("slice-progress");
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setHidden(true);

    m_slice_result = add_container(*this, "slice-result");
    const bool can_slice = !models.empty() && SliceJob::slicing_available();
    const bool can_slice_all = populated_plate_count > 1 && SliceJob::slicing_available();
    if (!can_slice && !can_slice_all && !state.running)
        return;

    auto* actions = add_container(*card, "slice-actions");
    if (can_slice) {
        m_start_button = actions->addNew<Wt::WPushButton>("Slice plate");
        m_start_button->addStyleClass("button button-primary");
        m_start_button->clicked().connect([this]() {
            if (m_start_slice)
                m_start_slice();
        });
    }
    if (can_slice_all) {
        auto* slice_all = actions->addNew<Wt::WPushButton>("Slice all plates");
        slice_all->addStyleClass("button button-secondary");
        slice_all->clicked().connect([this]() {
            if (m_start_all_slices)
                m_start_all_slices();
        });
    }

    m_cancel_button = actions->addNew<Wt::WPushButton>("Cancel");
    m_cancel_button->addStyleClass("button button-secondary");
    m_cancel_button->setHidden(true);
    m_cancel_button->clicked().connect([this]() {
        if (m_cancel_slice)
            m_cancel_slice();
        m_cancel_button->disable();
        m_slice_status->setText("Canceling the slice.");
    });
}

void PreviewPanel::create_gcode_import_area(const SliceViewState& state)
{
    auto* card = add_container(*this, "panel-card gcode-import-card");
    auto* heading = add_container(*card, "slice-heading-copy");
    add_text(*heading, "Open G-code", "card-title");
    add_text(*heading, "Inspect an existing .gcode file with the native toolpath processor.", "muted-copy");

    m_imported_gcode_status = add_text(
        *card,
        m_gcode_import_available ? "Choose a .gcode file to build a layer and travel preview."
                                 : "This web build does not include the native G-code processor.",
        "slice-status imported-gcode-status");

    m_imported_gcode_progress = card->addNew<Wt::WProgressBar>();
    m_imported_gcode_progress->addStyleClass("slice-progress");
    m_imported_gcode_progress->setRange(0, 100);
    m_imported_gcode_progress->setValue(0);
    m_imported_gcode_progress->setHidden(true);

    auto* actions = add_container(*card, "slice-actions imported-gcode-actions");
    m_gcode_upload = actions->addNew<Wt::WFileUpload>();
    m_gcode_upload->addStyleClass("model-upload-input device-gcode-file");
    m_gcode_upload->setFilters(".gcode");
    m_gcode_upload->setHidden(!m_gcode_import_available);
    m_open_gcode_button = actions->addNew<Wt::WPushButton>("Open G-code file");
    m_open_gcode_button->addStyleClass("button button-secondary");
    m_open_gcode_button->setHidden(!m_gcode_import_available || state.running);
    m_open_gcode_button->clicked().connect([this]() {
        if (m_gcode_upload)
            m_gcode_upload->upload();
        if (m_open_gcode_button)
            m_open_gcode_button->disable();
    });
    m_gcode_upload->uploaded().connect([this]() {
        if (m_open_gcode_button)
            m_open_gcode_button->enable();
        if (!m_gcode_upload || m_gcode_upload->uploadedFiles().empty() || !m_open_gcode) {
            if (m_imported_gcode_status)
                m_imported_gcode_status->setText("The selected G-code file did not upload.");
            return;
        }
        const Wt::Http::UploadedFile& file = m_gcode_upload->uploadedFiles().front();
        if (m_open_gcode(file.spoolFileName(), file.clientFileName()))
            file.stealSpoolFile();
    });
    m_gcode_upload->fileTooLarge().connect([this]() {
        if (m_open_gcode_button)
            m_open_gcode_button->enable();
        if (m_imported_gcode_status)
            m_imported_gcode_status->setText("The selected G-code file exceeds the server upload limit.");
    });
    m_cancel_gcode_button = actions->addNew<Wt::WPushButton>("Cancel import");
    m_cancel_gcode_button->addStyleClass("button button-quiet");
    m_cancel_gcode_button->clicked().connect([this]() {
        if (m_cancel_gcode_import)
            m_cancel_gcode_import();
        if (m_cancel_gcode_button)
            m_cancel_gcode_button->disable();
    });
    m_cancel_gcode_button->setHidden(!state.running);

    m_imported_gcode_result = add_container(*this, "slice-result imported-gcode-result");
}

void PreviewPanel::update_slice_progress(const SliceProgress& progress)
{
    if (!m_slice_status || !m_progress)
        return;
    if (m_start_button)
        m_start_button->disable();
    if (m_cancel_button) {
        m_cancel_button->enable();
        m_cancel_button->setHidden(false);
    }
    m_progress->setHidden(false);
    m_progress->setValue(progress.percent);
    m_slice_status->setText(progress.message);
}

void PreviewPanel::show_slice_result(const SliceResult& result)
{
    if (!m_slice_status || !m_progress || !m_slice_result)
        return;
    if (m_start_button)
        m_start_button->enable();
    if (m_cancel_button) {
        m_cancel_button->enable();
        m_cancel_button->setHidden(true);
    }
    m_slice_result->clear();
    m_toolpath_viewport = nullptr;
    m_camera_view_buttons.clear();
    m_download.reset();
    if (result.success && result.plate_id != 0 && result.plate_id != m_plate_id) {
        m_progress->setHidden(true);
        m_slice_status->setText("The latest G-code belongs to another build plate. Slice this plate to update the preview.");
        return;
    }
    if (result.success) {
        m_progress->setHidden(false);
        m_progress->setValue(100);
        m_slice_status->setText("Slice complete. The G-code is ready to download.");
        render_slice_result(result);
        return;
    }
    m_progress->setHidden(true);
    if (result.canceled) {
        m_slice_status->setText("Slice canceled. Adjust the project or slice it again.");
        return;
    }
    m_slice_status->setText(result.error.empty() ? "The plate could not be sliced." : result.error);
}

void PreviewPanel::show_stale_slice_result()
{
    if (!m_slice_status || !m_progress || !m_slice_result)
        return;
    if (m_start_button)
        m_start_button->enable();
    if (m_cancel_button) {
        m_cancel_button->enable();
        m_cancel_button->setHidden(true);
    }
    m_progress->setHidden(true);
    m_slice_result->clear();
    m_toolpath_viewport = nullptr;
    m_camera_view_buttons.clear();
    m_download.reset();
    m_slice_status->setText(
        "Project or slicing settings changed after this result. Slice this plate again before downloading or printing it.");
}

void PreviewPanel::show_imported_gcode_progress(const SliceProgress& progress)
{
    if (!m_imported_gcode_status || !m_imported_gcode_progress)
        return;
    if (m_open_gcode_button) {
        m_open_gcode_button->disable();
        m_open_gcode_button->setHidden(true);
    }
    if (m_cancel_gcode_button) {
        m_cancel_gcode_button->enable();
        m_cancel_gcode_button->setHidden(false);
    }
    m_imported_gcode_progress->setHidden(false);
    m_imported_gcode_progress->setValue(progress.percent);
    m_imported_gcode_status->setText(progress.message);
}

void PreviewPanel::show_imported_gcode_result(const SliceResult& result)
{
    if (!m_imported_gcode_status || !m_imported_gcode_progress || !m_imported_gcode_result)
        return;
    m_imported_gcode_progress->setHidden(true);
    if (m_cancel_gcode_button) {
        m_cancel_gcode_button->enable();
        m_cancel_gcode_button->setHidden(true);
    }
    if (m_open_gcode_button) {
        m_open_gcode_button->enable();
        m_open_gcode_button->setHidden(!m_gcode_import_available);
    }
    m_imported_gcode_result->clear();
    m_imported_toolpath_viewport = nullptr;
    m_imported_camera_view_buttons.clear();
    m_imported_download.reset();
    if (result.canceled) {
        m_imported_gcode_status->setText("G-code import canceled.");
        return;
    }
    if (!result.success) {
        m_imported_gcode_status->setText(result.error.empty() ? "The G-code file could not be opened." : result.error);
        return;
    }
    const std::string imported_name = result.display_name.empty() ? result.gcode_path.filename().string()
                                                                  : result.display_name;
    m_imported_gcode_status->setText((result.calibration ? "Calibration G-code ready: " : "Opened ") + imported_name +
                                     ". The toolpaths are ready to inspect.");
    render_result_card(result, m_imported_gcode_result, m_imported_download, m_imported_toolpath_viewport,
                       m_imported_camera_view_buttons, m_imported_camera_view);
}

void PreviewPanel::set_camera_view(ModelCameraView view)
{
    m_camera_view = view;
    m_imported_camera_view = view;
    if (m_toolpath_viewport)
        m_toolpath_viewport->set_camera_view(view);
    if (m_imported_toolpath_viewport)
        m_imported_toolpath_viewport->set_camera_view(view);
    for (std::size_t index = 0; index < m_camera_view_buttons.size() && index < std::size(camera_views); ++index) {
        if (camera_views[index] == view)
            m_camera_view_buttons[index]->addStyleClass("active");
        else
            m_camera_view_buttons[index]->removeStyleClass("active");
    }
    for (std::size_t index = 0; index < m_imported_camera_view_buttons.size() && index < std::size(camera_views);
         ++index) {
        if (camera_views[index] == view)
            m_imported_camera_view_buttons[index]->addStyleClass("active");
        else
            m_imported_camera_view_buttons[index]->removeStyleClass("active");
    }
}

void PreviewPanel::render_slice_result(const SliceResult& result)
{
    render_result_card(result, m_slice_result, m_download, m_toolpath_viewport, m_camera_view_buttons, m_camera_view);
}

void PreviewPanel::render_result_card(const SliceResult& result, Wt::WContainerWidget* target,
                                      std::shared_ptr<Wt::WFileResource>& download_target,
                                      ToolpathViewport*& viewport_target,
                                      std::vector<Wt::WPushButton*>& camera_buttons_target,
                                      ModelCameraView& camera_view)
{
    auto* summary = add_container(*target, "panel-card compact-card slice-summary");
    add_text(*summary,
             result.calibration ? "Calibration"
             : result.statistics.imported_gcode ? "Opened G-code"
                                                 : "Print estimate",
             "eyebrow");
    auto* metrics = add_container(*summary, "slice-metrics");
    auto add_metric = [&](const char* label, const std::string& value) {
        auto* metric = add_container(*metrics, "slice-metric");
        add_text(*metric, label, "slice-metric-label");
        add_text(*metric, value, "slice-metric-value");
    };
    add_metric("Estimated time", result.statistics.estimated_print_time.empty()
                                     ? "Calculated in G-code"
                                     : result.statistics.estimated_print_time);
    if (!result.statistics.imported_gcode)
        add_metric("Filament", format_filament_length(result.statistics.used_filament_mm) + " / " +
                                   format_number(result.statistics.filament_weight_g) + " g");
    add_metric("G-code", format_file_size(result.statistics.gcode_bytes));
    if (result.toolpaths) {
        add_metric("Layers", std::to_string(result.toolpaths->max_layer + 1));
        add_metric("Extrusion moves", std::to_string(result.toolpaths->extrusion_segments));
        add_metric("Travel moves", std::to_string(result.toolpaths->travel_segments));
    }

    download_target = std::make_shared<Wt::WFileResource>("text/x-gcode", result.gcode_path.string());
    auto* download = target->addNew<Wt::WAnchor>(Wt::WLink(download_target), "Download G-code");
    download->addStyleClass("button button-primary download-button");

    if (result.toolpaths && result.toolpaths->segment_count > 0) {
        auto* toolpath_card = target->addNew<Wt::WContainerWidget>();
        toolpath_card->addStyleClass("panel-card toolpath-card");
        auto* toolpath_heading = add_container(*toolpath_card, "card-heading");
        auto* toolpath_copy = add_container(*toolpath_heading, "slice-heading-copy");
        add_text(*toolpath_copy, "Layer preview", "card-title");
        const int last_layer = static_cast<int>(result.toolpaths->max_layer);
        auto* layer_label = add_text(*toolpath_copy, "Showing layers 0 - " + std::to_string(last_layer),
                                    "muted-copy");
        add_text(*toolpath_heading, format_file_size(result.toolpaths->segments.size() * sizeof(float)) + " toolpath data",
                 "eyebrow");

        add_text(*toolpath_card, "First visible layer", "override-label");
        auto* first_slider = toolpath_card->addNew<Wt::WSlider>(Wt::Orientation::Horizontal);
        first_slider->addStyleClass("layer-slider");
        first_slider->setNativeControl(true);
        first_slider->setRange(0, last_layer);
        first_slider->setValue(0);
        first_slider->setTickInterval(std::max(last_layer / 10, 1));
        add_text(*toolpath_card, "Last visible layer", "override-label");
        auto* last_slider = toolpath_card->addNew<Wt::WSlider>(Wt::Orientation::Horizontal);
        last_slider->addStyleClass("layer-slider");
        last_slider->setNativeControl(true);
        last_slider->setRange(0, last_layer);
        last_slider->setValue(last_layer);
        last_slider->setTickInterval(std::max(last_layer / 10, 1));
        add_text(*toolpath_card, "Color by", "override-label");
        auto* color_mode = toolpath_card->addNew<Wt::WComboBox>();
        color_mode->addStyleClass("profile-combo toolpath-color-mode");
        color_mode->addItem("Feature role");
        color_mode->addItem("Feature category");
        color_mode->addItem("Monochrome");
        color_mode->addItem("Print speed");
        color_mode->addItem("Volumetric flow");
        color_mode->addItem("Acceleration");
        color_mode->addItem("Temperature");
        color_mode->addItem("Layer time");
        color_mode->addItem("Height");
        auto* color_legend = add_text(*toolpath_card, "Detailed feature-role colors", "color-legend");
            auto* camera_controls = add_container(*toolpath_card, "camera-view-controls");
            camera_buttons_target.clear();
            viewport_target = toolpath_card->addNew<ToolpathViewport>(result.toolpaths, camera_view);
            for (const ModelCameraView view : camera_views) {
                auto* button = camera_controls->addNew<Wt::WPushButton>(camera_view_label(view));
                button->addStyleClass("camera-view-button");
                if (view == camera_view)
                    button->addStyleClass("active");
                button->clicked().connect([&viewport_target, &camera_buttons_target, &camera_view, view]() {
                    camera_view = view;
                    if (viewport_target)
                        viewport_target->set_camera_view(view);
                    for (std::size_t index = 0; index < camera_buttons_target.size() && index < std::size(camera_views);
                         ++index) {
                        if (camera_views[index] == view)
                            camera_buttons_target[index]->addStyleClass("active");
                        else
                            camera_buttons_target[index]->removeStyleClass("active");
                    }
                });
                camera_buttons_target.push_back(button);
            }
            ToolpathViewport* viewport = viewport_target;
        add_section_controls(*camera_controls, result.toolpaths->min_height, result.toolpaths->max_height,
                             m_section_enabled, m_section_fraction, [this](bool enabled, double height) {
                                 if (m_toolpath_viewport)
                                     m_toolpath_viewport->set_section_view(enabled, height);
                                 if (m_imported_toolpath_viewport)
                                     m_imported_toolpath_viewport->set_section_view(enabled, height);
                             });
        color_mode->changed().connect([color_mode, viewport, color_legend, data = result.toolpaths]() {
            const int mode = color_mode->currentIndex();
            viewport->setColorMode(mode);
            std::string legend = "Detailed feature-role colors";
            switch (mode) {
            case 1: legend = "Category colors: walls, infill, supports, adhesion and other"; break;
            case 2: legend = "Monochrome geometry"; break;
            case 3: legend = "0 - " + format_number(data->max_speed) + " mm/s"; break;
            case 4: legend = "0 - " + format_number(data->max_flow) + " mm3/s"; break;
            case 5: legend = "0 - " + format_number(data->max_acceleration) + " mm/s2"; break;
            case 6: legend = format_number(data->max_temperature) + " C"; break;
            case 7: legend = "0 - " + format_number(data->max_layer_time) + " s"; break;
            case 8: legend = format_number(data->min_height) + " - " + format_number(data->max_height) + " mm"; break;
            }
            color_legend->setText(legend);
        });
        first_slider->valueChanged().connect([first_slider, last_slider, viewport, layer_label](int layer) {
            int last = last_slider->value();
            if (layer > last) {
                last = layer;
                last_slider->setValue(last);
            }
            viewport->setVisibleRange(layer, last);
            layer_label->setText("Showing layers " + std::to_string(layer) + " - " + std::to_string(last));
        });
        last_slider->valueChanged().connect([first_slider, last_slider, viewport, layer_label](int layer) {
            int first = first_slider->value();
            if (layer < first) {
                first = layer;
                first_slider->setValue(first);
            }
            viewport->setVisibleRange(first, layer);
            layer_label->setText("Showing layers " + std::to_string(first) + " - " + std::to_string(layer));
        });
        if (result.toolpaths->travel_segments > 0) {
            auto* travels = toolpath_card->addNew<Wt::WCheckBox>("Show travel moves");
            travels->addStyleClass("travel-toggle");
            travels->changed().connect([travels, viewport]() {
                viewport->setShowTravels(travels->isChecked());
            });
        }
        auto* feature_toggles = add_container(*toolpath_card, "toolpath-feature-toggles");
        auto add_visible_feature = [&](std::size_t count, const char* label, auto setter) {
            if (count == 0)
                return;
            auto* toggle = feature_toggles->addNew<Wt::WCheckBox>(label);
            toggle->addStyleClass("travel-toggle");
            toggle->setChecked(true);
            toggle->changed().connect([toggle, viewport, setter]() { (viewport->*setter)(toggle->isChecked()); });
        };
        add_visible_feature(result.toolpaths->wall_segments, "Show walls", &ToolpathViewport::setShowWalls);
        add_visible_feature(result.toolpaths->infill_segments, "Show infill", &ToolpathViewport::setShowInfill);
        add_visible_feature(result.toolpaths->support_segments, "Show supports", &ToolpathViewport::setShowSupports);
        add_visible_feature(result.toolpaths->adhesion_segments, "Show skirt and brim", &ToolpathViewport::setShowAdhesion);
        if (result.toolpaths->truncated)
            add_text(*toolpath_card, "The toolpath preview is capped to keep the browser responsive.", "muted-copy");
    }
}

CalibrationPanel::CalibrationPanel(ProjectSettings& settings, const SliceViewState& state,
                                   std::function<bool(CalibrationRequest)> start,
                                   std::function<void()> cancel,
                                   std::function<void()> open_preview,
                                   std::function<void()> open_device,
                                   const CalibrationParameters* last_params,
                                   std::function<void(const ProfileSelection&)> store_profiles)
    : m_settings(settings),
      m_start(std::move(start)),
      m_cancel(std::move(cancel)),
      m_open_preview(std::move(open_preview)),
      m_open_device(std::move(open_device)),
      m_store_profiles(std::move(store_profiles))
{
    if (last_params != nullptr) {
        m_last_params = *last_params;
        m_has_last_params = true;
    }
    addStyleClass("workspace workspace-calibration");
    auto* heading = add_container(*this, "workspace-heading");
    add_text(*heading, "Calibration", "workspace-title");
    add_text(*heading, "Generate native OrcaSlicer calibration tests from the selected project profiles.",
             "workspace-subtitle");

    auto* grid = add_container(*this, "calibration-grid");
    auto* form = add_container(*grid, "panel-card calibration-form");
    add_text(*form, "Calibration test", "card-title");

    const ProfileSelection profiles = m_settings.snapshot();
    add_text(*form, profiles.printer.empty() ? "No printer profile selected"
                                             : profiles.printer + " / " + profiles.process,
             "muted-copy calibration-profile-summary");

    add_text(*form, "Test", "override-label");
    m_mode = form->addNew<Wt::WComboBox>();
    m_mode->addStyleClass("profile-combo calibration-mode");
    m_mode->addItem("Temperature tower");
    m_mode->addItem("Maximum volumetric speed");
    m_mode->addItem("Pressure advance (line)");
    m_mode->addItem("Pressure advance (tower)");
    m_mode->addItem("Pressure advance (pattern)");
    m_mode->addItem("Flow ratio calibration");
    m_mode->addItem("Retraction tower");
    m_mode->addItem("VFA tower");
    m_mode->addItem("Cornering");
    m_mode->addItem("Input shaping frequency");
    m_mode->addItem("Input shaping damping");

    add_text(*form, "Filament", "override-label");
    m_filament = form->addNew<Wt::WComboBox>();
    m_filament->addStyleClass("profile-combo calibration-filament");
    const std::vector<std::string> filaments = selected_filaments(profiles);
    if (filaments.empty())
        m_filament->addItem("No project filament selected");
    else
        for (const std::string& filament : filaments)
            m_filament->addItem(filament);
    m_filament->setCurrentIndex(0);

    m_description = add_text(*form, "", "muted-copy calibration-description");
    auto* fields = m_fields = add_container(*form, "calibration-fields");
    auto add_field = [&](const char* initial_label, Wt::WText*& label, Wt::WLineEdit*& input) {
        auto* field = add_container(*fields, "calibration-field");
        label = add_text(*field, initial_label, "override-label");
        input = field->addNew<Wt::WLineEdit>();
        input->addStyleClass("override-input calibration-input");
    };
    add_field("Start", m_start_label, m_start_value);
    add_field("End", m_end_label, m_end_value);
    add_field("Step", m_step_label, m_step_value);
    add_field("Accelerations (optional)", m_acceleration_label, m_acceleration_value);
    m_acceleration_value->setPlaceholderText("Profile default; comma-separated");
    add_field("Speeds (optional)", m_speed_label, m_speed_value);
    m_speed_value->setPlaceholderText("Profile default; comma-separated");
    add_field("Y start frequency (Hz)", m_secondary_start_label, m_secondary_start_value);
    add_field("Y end frequency (Hz)", m_secondary_end_label, m_secondary_end_value);
    add_field("Input-shaping value", m_shaping_value_label, m_shaping_value);
    auto add_combo_field = [&](const char* initial_label, Wt::WText*& label,
                               Wt::WComboBox*& input) {
        auto* field = add_container(*fields, "calibration-field");
        label = add_text(*field, initial_label, "override-label");
        input = field->addNew<Wt::WComboBox>();
        input->addStyleClass("profile-combo calibration-input");
    };
    add_combo_field("Calibration method", m_flow_method_label, m_flow_method);
    m_flow_method->addItem("Pass 1 (coarse)");
    m_flow_method->addItem("Pass 2 (fine)");
    m_flow_method->addItem("YOLO");
    m_flow_method->addItem("YOLO (perfectionist)");
    add_combo_field("Top surface pattern", m_flow_pattern_label, m_flow_pattern);
    m_flow_pattern->addItem("Archimedean chords");
    m_flow_pattern->addItem("Monotonic");
    add_combo_field("Input shaper type", m_shaper_type_label, m_shaper_type);

    m_print_numbers = form->addNew<Wt::WCheckBox>("Print pressure-advance numbers");
    m_print_numbers->addStyleClass("travel-toggle calibration-print-numbers");
    m_print_numbers->setChecked(true);

    m_vfa_auto_adjust = form->addNew<Wt::WCheckBox>("Auto-adjust to maximum volumetric speed");
    m_vfa_auto_adjust->addStyleClass("travel-toggle calibration-vfa-auto-adjust");
    m_vfa_auto_adjust->setChecked(true);

    m_resize = form->addNew<Wt::WCheckBox>("Scale to the selected nozzle diameter");
    m_resize->addStyleClass("travel-toggle calibration-resize");
    m_resize->setChecked(true);

    auto* actions = add_container(*form, "device-actions calibration-actions");
    m_generate = actions->addNew<Wt::WPushButton>("Generate calibration");
    m_generate->addStyleClass("button button-primary calibration-generate");
    m_generate->setEnabled(!filaments.empty() && CalibrationJob::available());
    m_generate->clicked().connect([this]() { generate(); });
    m_cancel_button = actions->addNew<Wt::WPushButton>("Cancel");
    m_cancel_button->addStyleClass("button button-secondary calibration-cancel");
    m_cancel_button->setHidden(true);
    m_cancel_button->clicked().connect([this]() {
        if (m_cancel)
            m_cancel();
        m_cancel_button->disable();
        if (m_status)
            m_status->setText("Canceling the calibration test.");
    });

    m_progress = form->addNew<Wt::WProgressBar>();
    m_progress->addStyleClass("slice-progress calibration-progress");
    m_progress->setRange(0, 100);
    m_progress->setValue(0);
    m_progress->setHidden(true);
    m_status = add_text(*form,
                        CalibrationJob::available()
                            ? "Choose a test and generate its G-code on the server."
                            : "This web build does not include the native calibration engine.",
                        "slice-status calibration-status");

    m_result_host = add_container(*this, "calibration-result-host");
    m_mode->changed().connect([this]() { refresh_mode_controls(); });
    refresh_mode_controls();
    if (state.running)
        show_progress(state.progress);
    else if (state.result)
        show_result(*state.result);
}

CalibrationKind CalibrationPanel::selected_mode() const
{
    switch (m_mode == nullptr ? 0 : m_mode->currentIndex()) {
    case 1: return CalibrationKind::max_volumetric_speed;
    case 2: return CalibrationKind::pressure_advance_line;
    case 3: return CalibrationKind::pressure_advance_tower;
    case 4: return CalibrationKind::pressure_advance_pattern;
    case 5: return CalibrationKind::flow_rate;
    case 6: return CalibrationKind::retraction_tower;
    case 7: return CalibrationKind::vfa_tower;
    case 8: return CalibrationKind::cornering;
    case 9: return CalibrationKind::input_shaping_frequency;
    case 10: return CalibrationKind::input_shaping_damping;
    default: return CalibrationKind::temperature_tower;
    }
}

void CalibrationPanel::refresh_mode_controls()
{
    const CalibrationKind mode = selected_mode();
    const bool shaping_mode = mode == CalibrationKind::input_shaping_frequency ||
                              mode == CalibrationKind::input_shaping_damping;
    if (shaping_mode)
        m_fields->addStyleClass("calibration-fields-two");
    else
        m_fields->removeStyleClass("calibration-fields-two");
    CalibrationParameters defaults;
    calibration_default_params(m_settings.snapshot(), mode, defaults);
    double start = defaults.start;
    double end = defaults.end;
    double step = defaults.step;
    double secondary_start = defaults.auxiliary_start;
    double secondary_end = defaults.auxiliary_end;
    double shaping_value = defaults.input_shaping_damping;
    auto set_field_hidden = [](Wt::WText* label, Wt::WWidget* control, bool hidden) {
        if (label != nullptr) {
            label->setHidden(hidden);
            if (Wt::WWidget* parent = label->parent())
                parent->setHidden(hidden);
        }
        if (control != nullptr) {
            control->setHidden(hidden);
            if (Wt::WWidget* parent = control->parent())
                parent->setHidden(hidden);
        }
    };
    set_field_hidden(m_start_label, m_start_value, false);
    set_field_hidden(m_end_label, m_end_value, false);
    set_field_hidden(m_step_label, m_step_value, false);
    set_field_hidden(m_acceleration_label, m_acceleration_value, true);
    set_field_hidden(m_speed_label, m_speed_value, true);
    set_field_hidden(m_secondary_start_label, m_secondary_start_value, true);
    set_field_hidden(m_secondary_end_label, m_secondary_end_value, true);
    set_field_hidden(m_shaping_value_label, m_shaping_value, true);
    set_field_hidden(m_shaper_type_label, m_shaper_type, true);
    m_print_numbers->setHidden(true);
    m_vfa_auto_adjust->setHidden(true);
    m_resize->setHidden(true);
    set_field_hidden(m_flow_method_label, m_flow_method, true);
    set_field_hidden(m_flow_pattern_label, m_flow_pattern, true);
    switch (mode) {
    case CalibrationKind::temperature_tower:
        m_start_label->setText("Start temperature (C)");
        m_end_label->setText("End temperature (C)");
        m_step_label->setText("Band step (C)");
        step = 5.0;
        m_step_value->disable();
        m_resize->setHidden(false);
        m_description->setText(
            "Slices OrcaSlicer's bundled temperature tower from the start temperature down to the end temperature in 5 C bands.");
        break;
    case CalibrationKind::max_volumetric_speed:
        m_start_label->setText("Start flow (mm3/s)");
        m_end_label->setText("End flow (mm3/s)");
        m_step_label->setText("Flow step (mm3/s)");
        m_step_value->enable();
        m_description->setText(
            "Slices the native spiral speed tower. Flow values are converted to the matching outer-wall speeds for the selected nozzle and filament.");
        break;
    case CalibrationKind::pressure_advance_line:
        m_start_label->setText("Start pressure advance");
        m_end_label->setText("End pressure advance");
        m_step_label->setText("Pressure advance step");
        m_step_value->enable();
        m_print_numbers->setHidden(false);
        m_print_numbers->setChecked(defaults.print_numbers);
        m_description->setText(
            "Generates OrcaSlicer's numbered pressure-advance lines with speeds capped by the selected filament's volumetric limit.");
        break;
    case CalibrationKind::pressure_advance_tower:
        m_start_label->setText("Start pressure advance");
        m_end_label->setText("End pressure advance");
        m_step_label->setText("Pressure advance step");
        m_step_value->enable();
        m_description->setText(
            "Slices OrcaSlicer's PA tower and steps the firmware pressure advance once per layer through libslic3r's native calibration path.");
        break;
    case CalibrationKind::pressure_advance_pattern:
        m_start_label->setText("Start pressure advance");
        m_end_label->setText("End pressure advance");
        m_step_label->setText("Pressure advance step");
        m_step_value->enable();
        set_field_hidden(m_acceleration_label, m_acceleration_value, false);
        set_field_hidden(m_speed_label, m_speed_value, false);
        m_acceleration_value->setText("");
        m_speed_value->setText("");
        m_description->setText(
            "Generates OrcaSlicer's native PA pattern handles and numbered G-code. Optional comma-separated speeds and accelerations create a batch; blank values use the selected process profile.");
        break;
    case CalibrationKind::flow_rate:
        set_field_hidden(m_start_label, m_start_value, true);
        set_field_hidden(m_end_label, m_end_value, true);
        set_field_hidden(m_step_label, m_step_value, true);
        set_field_hidden(m_flow_method_label, m_flow_method, false);
        set_field_hidden(m_flow_pattern_label, m_flow_pattern, false);
        m_flow_method->setCurrentIndex((defaults.flow_linear ? 2 : 0) + (defaults.flow_pass == 2 ? 1 : 0));
        m_flow_pattern->setCurrentIndex(defaults.flow_monotonic ? 1 : 0);
        m_description->setText(
            "Slices OrcaSlicer's coarse, fine, or YOLO flow-ratio calibration models. Each object prints with its native flow multiplier for visual selection.");
        break;
    case CalibrationKind::retraction_tower:
        m_start_label->setText("Start retraction length (mm)");
        m_end_label->setText("End retraction length (mm)");
        m_step_label->setText("Retraction step (mm)");
        m_step_value->enable();
        m_description->setText(
            "Slices the native retraction tower and applies the retraction length for each height band through libslic3r's calibration G-code path.");
        break;
    case CalibrationKind::vfa_tower:
        m_start_label->setText("Start speed (mm/s)");
        m_end_label->setText("End speed (mm/s)");
        m_step_label->setText("Speed step (mm/s)");
        m_step_value->enable();
        m_resize->setHidden(false);
        m_vfa_auto_adjust->setHidden(false);
        m_vfa_auto_adjust->setChecked(defaults.vfa_auto_adjust);
        m_description->setText(
            "Slices the native VFA tower over the selected outer-wall speed range. Each block spans the fixed number of layers used by OrcaSlicer's VFA G-code stepping.");
        break;
    case CalibrationKind::cornering:
        m_start_label->setText("Start cornering value");
        m_end_label->setText("End cornering value");
        set_field_hidden(m_step_label, m_step_value, true);
        m_description->setText(
            "Slices the ringing tower with the printer's native junction-deviation or jerk ramp and input shaping disabled.");
        break;
    case CalibrationKind::input_shaping_frequency:
        m_start_label->setText("X start frequency (Hz)");
        m_end_label->setText("X end frequency (Hz)");
        set_field_hidden(m_step_label, m_step_value, true);
        m_secondary_start_label->setText("Y start frequency (Hz)");
        m_secondary_end_label->setText("Y end frequency (Hz)");
        set_field_hidden(m_secondary_start_label, m_secondary_start_value,
                         defaults.input_shaping_single_axis);
        set_field_hidden(m_secondary_end_label, m_secondary_end_value,
                         defaults.input_shaping_single_axis);
        m_shaping_value_label->setText("Damping ratio");
        set_field_hidden(m_shaping_value_label, m_shaping_value, false);
        if (!defaults.shaper_types.empty()) {
            set_field_hidden(m_shaper_type_label, m_shaper_type, false);
            fill_combo(*m_shaper_type, defaults.shaper_types, defaults.shaper_type);
        }
        if (defaults.input_shaping_single_axis) {
            secondary_start = start;
            secondary_end = end;
        }
        m_description->setText(
            defaults.input_shaping_single_axis
                ? "Slices the ringing tower while sweeping one frequency range shared by both axes, using the native calibration damping ratio."
                : "Slices the ringing tower while sweeping X and Y frequencies independently at the selected damping ratio and firmware shaper type.");
        break;
    case CalibrationKind::input_shaping_damping:
        m_start_label->setText("Start damping ratio");
        m_end_label->setText("End damping ratio");
        set_field_hidden(m_step_label, m_step_value, true);
        m_secondary_start_label->setText("X frequency (Hz)");
        set_field_hidden(m_secondary_start_label, m_secondary_start_value, false);
        set_field_hidden(m_secondary_end_label, m_secondary_end_value, true);
        m_shaping_value_label->setText("Y frequency (Hz)");
        set_field_hidden(m_shaping_value_label, m_shaping_value,
                         defaults.input_shaping_single_axis);
        shaping_value = defaults.auxiliary_end;
        if (defaults.input_shaping_single_axis)
            shaping_value = secondary_start;
        if (!defaults.shaper_types.empty()) {
            set_field_hidden(m_shaper_type_label, m_shaper_type, false);
            fill_combo(*m_shaper_type, defaults.shaper_types, defaults.shaper_type);
        }
        m_description->setText(
            defaults.input_shaping_single_axis
                ? "Slices the ringing tower at one frequency shared by both axes while sweeping the input-shaping damping ratio."
                : "Slices the ringing tower at independent X and Y frequencies while sweeping the input-shaping damping ratio.");
        break;
    default: break;
    }
    m_start_value->setText(format_number(start));
    m_end_value->setText(format_number(end));
    m_step_value->setText(format_number(step));
    m_secondary_start_value->setText(format_number(secondary_start));
    m_secondary_end_value->setText(format_number(secondary_end));
    m_shaping_value->setText(format_number(shaping_value));
}

void CalibrationPanel::generate()
{
    if (!m_start || !m_generate || !m_generate->isEnabled())
        return;
    const CalibrationKind mode = selected_mode();
    double start = 0.0;
    double end = 0.0;
    double step = 0.0;
    double minimum = 0.0;
    double maximum = 1000.0;
    double minimum_step = 0.0001;
    double secondary_start = 0.0;
    double secondary_end = 0.0;
    double shaping_value = 0.0;
    std::vector<double> accelerations;
    std::vector<double> speeds;
    switch (mode) {
    case CalibrationKind::temperature_tower:
        minimum = 155.0;
        maximum = 500.0;
        step = 5.0;
        if (parse_decimal_in_range(m_start_value->text().toUTF8(), minimum, maximum, start) &&
            parse_decimal_in_range(m_end_value->text().toUTF8(), minimum, maximum, end)) {
            start = calibration_round_temperature(start);
            end = calibration_round_temperature(end);
        } else {
            m_status->setText("Temperatures must be numbers from 155 to 500 C.");
            return;
        }
        break;
    case CalibrationKind::max_volumetric_speed:
        if (!parse_decimal_in_range(m_start_value->text().toUTF8(), 0.001, 1000.0, start) ||
            !parse_decimal_in_range(m_end_value->text().toUTF8(), 0.001, 1000.0, end) ||
            !parse_decimal_in_range(m_step_value->text().toUTF8(), minimum_step, 1000.0, step)) {
            m_status->setText("Use positive volumetric-speed values within 0.001 to 1000 mm3/s.");
            return;
        }
        break;
    case CalibrationKind::pressure_advance_line:
    case CalibrationKind::pressure_advance_tower:
    case CalibrationKind::pressure_advance_pattern:
        if (!parse_decimal_in_range(m_start_value->text().toUTF8(), 0.0, 10.0, start) ||
            !parse_decimal_in_range(m_end_value->text().toUTF8(), 0.0, 10.0, end) ||
            !parse_decimal_in_range(m_step_value->text().toUTF8(), minimum_step, 10.0, step)) {
            m_status->setText("Use pressure-advance values from 0 to 10 with a positive step.");
            return;
        }
        break;
    case CalibrationKind::flow_rate:
        break;
    case CalibrationKind::retraction_tower:
        if (!parse_decimal_in_range(m_start_value->text().toUTF8(), 0.0, 100.0, start) ||
            !parse_decimal_in_range(m_end_value->text().toUTF8(), 0.0, 100.0, end) ||
            !parse_decimal_in_range(m_step_value->text().toUTF8(), minimum_step, 100.0, step)) {
            m_status->setText("Use retraction lengths from 0 to 100 mm with a positive step.");
            return;
        }
        break;
    case CalibrationKind::vfa_tower:
        if (!parse_decimal_in_range(m_start_value->text().toUTF8(), 0.001, 1000.0, start) ||
            !parse_decimal_in_range(m_end_value->text().toUTF8(), 0.001, 1000.0, end) ||
            !parse_decimal_in_range(m_step_value->text().toUTF8(), minimum_step, 1000.0, step)) {
            m_status->setText("Use positive VFA speeds and step within 0.001 to 1000 mm/s.");
            return;
        }
        break;
    case CalibrationKind::cornering:
        if (!parse_decimal_in_range(m_start_value->text().toUTF8(), 0.0, 100.0, start) ||
            !parse_decimal_in_range(m_end_value->text().toUTF8(), 0.0, 100.0, end)) {
            m_status->setText("Use non-negative cornering values within the printer's supported limit.");
            return;
        }
        step = 1.0;
        break;
    case CalibrationKind::input_shaping_frequency:
        if (!parse_decimal_in_range(m_start_value->text().toUTF8(), 0.0, 500.0, start) ||
            !parse_decimal_in_range(m_end_value->text().toUTF8(), 0.0, 500.0, end)) {
            m_status->setText("Use X-axis input-shaping frequencies from 0 to 500 Hz.");
            return;
        }
        if (m_secondary_start_value->isHidden()) {
            secondary_start = start;
            secondary_end = end;
        } else if (!parse_decimal_in_range(m_secondary_start_value->text().toUTF8(), 0.0, 500.0,
                                           secondary_start) ||
                   !parse_decimal_in_range(m_secondary_end_value->text().toUTF8(), 0.0, 500.0,
                                           secondary_end)) {
            m_status->setText("Use Y-axis input-shaping frequencies from 0 to 500 Hz.");
            return;
        }
        if (!parse_decimal_in_range(m_shaping_value->text().toUTF8(), 0.0, 1.0, shaping_value)) {
            m_status->setText("Use an input-shaping damping ratio from 0 to 1.");
            return;
        }
        step = 1.0;
        break;
    case CalibrationKind::input_shaping_damping:
        if (!parse_decimal_in_range(m_start_value->text().toUTF8(), 0.0, 1.0, start) ||
            !parse_decimal_in_range(m_end_value->text().toUTF8(), 0.0, 1.0, end)) {
            m_status->setText("Use input-shaping damping values from 0 to 1.");
            return;
        }
        if (!parse_decimal_in_range(m_secondary_start_value->text().toUTF8(), 0.0, 500.0,
                                    secondary_start)) {
            m_status->setText("Use an X-axis input-shaping frequency from 0 to 500 Hz.");
            return;
        }
        if (m_shaping_value->isHidden()) {
            shaping_value = secondary_start;
        } else if (!parse_decimal_in_range(m_shaping_value->text().toUTF8(), 0.0, 500.0,
                                           shaping_value)) {
            m_status->setText("Use a Y-axis input-shaping frequency from 0 to 500 Hz.");
            return;
        }
        step = 1.0;
        break;
    default: return;
    }
    if (mode == CalibrationKind::pressure_advance_pattern &&
        (!parse_decimal_list(m_acceleration_value->text().toUTF8(), 0.001, 1000000.0, 16,
                             accelerations) ||
         !parse_decimal_list(m_speed_value->text().toUTF8(), 0.001, 10000.0, 16, speeds))) {
        m_status->setText(
            "Enter optional comma-separated acceleration and speed lists containing up to 16 positive values.");
        return;
    }

    const ProfileSelection profiles = m_settings.snapshot();
    const std::vector<std::string> filaments = selected_filaments(profiles);
    const int filament_index = m_filament ? m_filament->currentIndex() : -1;
    if (filament_index < 0 || static_cast<std::size_t>(filament_index) >= filaments.size()) {
        m_status->setText("Select a project filament before generating the calibration test.");
        return;
    }
    const std::vector<std::uint32_t> extruder_map = normalized_filament_map(profiles);
    if (static_cast<std::size_t>(filament_index) >= extruder_map.size() || extruder_map[filament_index] == 0) {
        m_status->setText("The selected filament is not mapped to a printer extruder.");
        return;
    }

    CalibrationRequest request;
    if (!calibration_default_params(profiles, mode, request.params)) {
        m_status->setText("The selected project profiles could not resolve the calibration defaults.");
        return;
    }
    if (mode == CalibrationKind::flow_rate) {
        const int method = m_flow_method == nullptr ? 2 : m_flow_method->currentIndex();
        if (method < 0 || method > 3) {
            m_status->setText("Select a valid flow-ratio calibration method.");
            return;
        }
        request.params.flow_linear = method >= 2;
        request.params.flow_pass = method == 1 || method == 3 ? 2 : 1;
        request.params.flow_monotonic = m_flow_pattern != nullptr && m_flow_pattern->currentIndex() == 1;
    } else if (mode == CalibrationKind::input_shaping_frequency) {
        request.params.start = start;
        request.params.end = end;
        request.params.auxiliary_start = secondary_start;
        request.params.auxiliary_end = secondary_end;
        request.params.input_shaping_damping = shaping_value;
        request.params.step = step;
    } else if (mode == CalibrationKind::input_shaping_damping) {
        request.params.start = start;
        request.params.end = end;
        request.params.auxiliary_start = secondary_start;
        request.params.auxiliary_end = shaping_value;
        request.params.step = step;
    } else {
        request.params.start = start;
        request.params.end = end;
        request.params.step = step;
        if (mode == CalibrationKind::pressure_advance_pattern) {
            request.params.accelerations = std::move(accelerations);
            request.params.speeds = std::move(speeds);
        }
    }
    if (mode == CalibrationKind::input_shaping_frequency ||
        mode == CalibrationKind::input_shaping_damping) {
        request.params.shaper_type.clear();
        const int shaper_index = m_shaper_type == nullptr ? -1 : m_shaper_type->currentIndex();
        if (shaper_index >= 0 &&
            static_cast<std::size_t>(shaper_index) < request.params.shaper_types.size())
            request.params.shaper_type = request.params.shaper_types[static_cast<std::size_t>(shaper_index)];
    }
    request.params.filament_id = filament_index;
    request.params.extruder_id = static_cast<int>(extruder_map[filament_index]) - 1;
    request.params.nozzle_based_resize = m_resize && m_resize->isChecked();
    request.params.print_numbers = m_print_numbers && m_print_numbers->isChecked();
    request.params.vfa_auto_adjust = m_vfa_auto_adjust && m_vfa_auto_adjust->isChecked();
    request.profiles = profiles;
    switch (mode) {
    case CalibrationKind::temperature_tower: request.display_name = "temperature-tower.gcode"; break;
    case CalibrationKind::max_volumetric_speed: request.display_name = "max-volumetric-speed.gcode"; break;
    case CalibrationKind::pressure_advance_line: request.display_name = "pressure-advance-lines.gcode"; break;
    case CalibrationKind::pressure_advance_tower: request.display_name = "pressure-advance-tower.gcode"; break;
    case CalibrationKind::pressure_advance_pattern: request.display_name = "pressure-advance-pattern.gcode"; break;
    case CalibrationKind::flow_rate:
        request.display_name = request.params.flow_linear
                                   ? (request.params.flow_pass == 2 ? "flow-ratio-yolo-perfectionist.gcode"
                                                                    : "flow-ratio-yolo.gcode")
                                   : (request.params.flow_pass == 2 ? "flow-ratio-pass2.gcode"
                                                                    : "flow-ratio-pass1.gcode");
        break;
    case CalibrationKind::retraction_tower: request.display_name = "retraction-tower.gcode"; break;
    case CalibrationKind::vfa_tower: request.display_name = "vfa-tower.gcode"; break;
    case CalibrationKind::cornering: request.display_name = "cornering-tower.gcode"; break;
    case CalibrationKind::input_shaping_frequency: request.display_name = "input-shaping-frequency.gcode"; break;
    case CalibrationKind::input_shaping_damping: request.display_name = "input-shaping-damping.gcode"; break;
    default: break;
    }

    m_generate->disable();
    m_status->setText("Starting the calibration test.");
    const CalibrationParameters applied_params = request.params;
    if (!m_start(std::move(request))) {
        show_start_failure("Another calibration test is already running, or the calibration engine is unavailable.");
        return;
    }
    m_last_params = applied_params;
    m_has_last_params = true;
    m_progress->setHidden(false);
    m_progress->setValue(0);
    m_cancel_button->setHidden(false);
    m_cancel_button->enable();
}

void CalibrationPanel::show_progress(const SliceProgress& progress)
{
    if (m_progress) {
        m_progress->setHidden(false);
        m_progress->setValue(std::clamp(progress.percent, 0, 100));
    }
    if (m_generate)
        m_generate->disable();
    if (m_cancel_button) {
        m_cancel_button->setHidden(false);
        m_cancel_button->enable();
    }
    if (m_status) {
        m_status->setText(progress.message.empty() ? "Generating the calibration test." : progress.message);
    }
}

void CalibrationPanel::show_result(const SliceResult& result)
{
    if (m_progress)
        m_progress->setHidden(true);
    if (m_cancel_button) {
        m_cancel_button->disable();
        m_cancel_button->setHidden(true);
    }
    if (m_generate) {
        const std::vector<std::string> filaments = selected_filaments(m_settings.snapshot());
        m_generate->setEnabled(!filaments.empty() && CalibrationJob::available());
    }
    if (m_result_host)
        m_result_host->clear();
    m_download.reset();

    if (result.canceled) {
        if (m_status)
            m_status->setText("Calibration generation canceled.");
        return;
    }
    if (!result.success) {
        if (m_status)
            m_status->setText(result.error.empty() ? "The calibration test could not be generated." : result.error);
        return;
    }
    if (m_status)
        m_status->setText(result.display_name.empty() ? "Calibration G-code ready."
                                                      : result.display_name + " is ready.");
    if (!m_result_host)
        return;

    auto* card = add_container(*m_result_host, "panel-card calibration-result-card");
    add_text(*card, "Calibration result", "card-title");
    add_text(*card,
             result.display_name.empty() ? result.gcode_path.filename().string() : result.display_name,
             "muted-copy calibration-result-name");
    auto* metrics = add_container(*card, "slice-metrics calibration-metrics");
    auto add_metric = [&](const char* label, const std::string& value) {
        auto* metric = add_container(*metrics, "slice-metric");
        add_text(*metric, label, "slice-metric-label");
        add_text(*metric, value, "slice-metric-value");
    };
    add_metric("G-code", format_file_size(result.statistics.gcode_bytes));
    add_metric("Estimated time", result.statistics.estimated_print_time.empty()
                                     ? "Calculated in G-code"
                                     : result.statistics.estimated_print_time);
    add_metric("Filament", format_filament_length(result.statistics.used_filament_mm) + " / " +
                               format_number(result.statistics.filament_weight_g) + " g");
    if (result.toolpaths)
        add_metric("Layers", std::to_string(result.toolpaths->max_layer + 1));

    m_download = std::make_shared<Wt::WFileResource>("text/x-gcode", result.gcode_path.string());
    m_download->suggestFileName(result.display_name.empty() ? result.gcode_path.filename().string()
                                                            : result.display_name);
    auto* actions = add_container(*card, "project-model-actions calibration-result-actions");
    auto* download = actions->addNew<Wt::WAnchor>(Wt::WLink(m_download), "Download G-code");
    download->addStyleClass("button button-primary project-model-action");
    auto* preview = actions->addNew<Wt::WPushButton>("Open Preview");
    preview->addStyleClass("button button-secondary project-model-action");
    preview->clicked().connect([this]() {
        if (m_open_preview)
            m_open_preview();
    });
    auto* device = actions->addNew<Wt::WPushButton>("Open Device");
    device->addStyleClass("button button-secondary project-model-action");
    device->clicked().connect([this]() {
        if (m_open_device)
            m_open_device();
    });

    if (!m_has_last_params)
        return;
    const CalibrationParameters applied = m_last_params;
    const CalibrationResultSpec apply_spec = calibration_result_spec(applied);
    if (apply_spec.label.empty())
        return;

    auto* apply = add_container(*card, "calibration-apply");
    add_text(*apply, "Apply measured result", "card-title");
    add_text(*apply,
             "Print the calibration test, select the best result, and enter that measured value. It will be saved as an undoable project override.",
             "muted-copy");
    auto* apply_row = add_container(*apply, "calibration-apply-row");
    auto* apply_field = add_container(*apply_row, "calibration-field");
    add_text(*apply_field, apply_spec.label, "override-label");
    auto* apply_input = apply_field->addNew<Wt::WLineEdit>();
    apply_input->addStyleClass("override-input calibration-result-input");
    apply_input->setPlaceholderText("Enter the measured result");
    auto* apply_button = apply_row->addNew<Wt::WPushButton>("Apply to project");
    apply_button->addStyleClass("button button-secondary calibration-apply-button");
    auto* apply_status = add_text(*apply, "No measured result has been applied.",
                                  "muted-copy calibration-apply-status");
    apply_button->clicked().connect([this, apply_input, apply_status, applied, apply_spec]() {
        double measured = 0.0;
        if (!parse_decimal_in_range(apply_input->text().toUTF8(), apply_spec.minimum, apply_spec.maximum,
                                    measured)) {
            apply_status->setText("Enter a value within " + format_number(apply_spec.minimum) + " to " +
                                  format_number(apply_spec.maximum) + ".");
            return;
        }

        ProfileSelection selection = m_settings.snapshot();
        const CalibrationApplyResult applied_result =
            apply_calibration_result(selection, applied, measured);
        if (!applied_result.ok) {
            apply_status->setText(applied_result.error);
            return;
        }
        m_settings.commit(selection);
        if (m_store_profiles)
            m_store_profiles(m_settings.snapshot());
        apply_status->setText(applied_result.summary +
                              ". Applied to the project settings; Undo is available in Prepare.");
    });
}

void CalibrationPanel::show_start_failure(const char* message)
{
    if (m_progress)
        m_progress->setHidden(true);
    if (m_cancel_button)
        m_cancel_button->setHidden(true);
    if (m_generate) {
        const std::vector<std::string> filaments = selected_filaments(m_settings.snapshot());
        m_generate->setEnabled(!filaments.empty() && CalibrationJob::available());
    }
    if (m_status)
        m_status->setText(message == nullptr ? "The calibration test could not start." : message);
}

namespace {

int printer_host_combo_index(PrinterHostType host)
{
    switch (host) {
    case PrinterHostType::moonraker: return 0;
    case PrinterHostType::octoprint: return 1;
    case PrinterHostType::prusalink: return 2;
    case PrinterHostType::prusaconnect: return 3;
    case PrinterHostType::duet: return 4;
    case PrinterHostType::astrobox: return 5;
    case PrinterHostType::esp3d: return 6;
    case PrinterHostType::flashair: return 7;
    case PrinterHostType::flashforge: return 8;
    }
    return 0;
}

PrinterHostType printer_host_from_combo_index(int index)
{
    switch (index) {
    case 1: return PrinterHostType::octoprint;
    case 2: return PrinterHostType::prusalink;
    case 3: return PrinterHostType::prusaconnect;
    case 4: return PrinterHostType::duet;
    case 5: return PrinterHostType::astrobox;
    case 6: return PrinterHostType::esp3d;
    case 7: return PrinterHostType::flashair;
    case 8: return PrinterHostType::flashforge;
    default: return PrinterHostType::moonraker;
    }
}

bool printer_host_has_status_monitoring(const PrinterConnection& connection)
{
    return connection.host == PrinterHostType::moonraker ||
           connection.host == PrinterHostType::octoprint ||
           (connection.host == PrinterHostType::flashforge &&
            !connection.serial_number.empty() && !connection.api_key.empty());
}

bool printer_host_has_direct_job_control(const PrinterConnection& connection)
{
    return printer_host_has_status_monitoring(connection);
}

} // namespace

DevicePanel::DevicePanel(SessionStore& store, ProjectSettings& project_settings,
                         PrinterConnectionSettings& settings, SessionOutputSettings& output,
                         Wt::Http::Client& client, SessionUpdates& session_updates,
                         std::function<void()> persist_connection,
                         std::function<void(const ProfileSelection&)> persist_profile)
    : m_settings(settings),
      m_project_settings(project_settings),
      m_output(output),
      m_store(store),
      m_client(client),
      m_updates(session_updates),
      m_persist_connection(std::move(persist_connection)),
      m_persist_profile(std::move(persist_profile)),
      m_alive(std::make_shared<std::atomic_bool>(true))
{
    addStyleClass("workspace workspace-device");
    const PrinterConnection saved = m_settings.snapshot();
    auto* heading = add_container(*this, "workspace-heading");
    add_text(*heading, "Device", "workspace-title");
    add_text(*heading, "Monitor a printer and manage print jobs.", "workspace-subtitle");

    auto* grid = add_container(*this, "device-grid");
    auto* form = add_container(*grid, "panel-card device-form");
    m_form_title = add_text(*form, "Printer connection", "card-title");
    m_form_description = add_text(*form, "", "muted-copy");

    add_text(*form, "Printer host", "override-label");
    m_host_combo = form->addNew<Wt::WComboBox>();
    m_host_combo->addStyleClass("profile-combo device-host-combo");
    m_host_combo->addItem("Moonraker / Klipper");
    m_host_combo->addItem("OctoPrint");
    m_host_combo->addItem("PrusaLink");
    m_host_combo->addItem("PrusaConnect");
    m_host_combo->addItem("Duet");
    m_host_combo->addItem("AstroBox");
    m_host_combo->addItem("ESP3D");
    m_host_combo->addItem("FlashAir");
    m_host_combo->addItem("Flashforge");
    m_host_combo->setCurrentIndex(printer_host_combo_index(saved.host));
    m_host_combo->changed().connect([this]() {
        PrinterConnection connection = m_settings.snapshot();
        connection.host = printer_host_from_combo_index(m_host_combo->currentIndex());
        if (connection.host == PrinterHostType::prusaconnect && connection.endpoint.empty()) {
            connection.endpoint = "https://connect.prusa3d.com";
            if (m_endpoint)
                m_endpoint->setText(connection.endpoint);
        }
        connection.ready = false;
        m_settings.set(connection);
        if (m_persist_connection)
            m_persist_connection();
        m_ready = false;
        m_print_state.clear();
        m_flashforge_prepared = false;
        m_flashforge_filaments.clear();
        m_flashforge_slots.clear();
        m_flashforge_assignments.clear();
        m_flashforge_discovered.clear();
        if (m_flashforge_discovered_combo) {
            m_flashforge_discovered_combo->clear();
            m_flashforge_discovered_combo->addItem("No discovered printers");
            m_flashforge_discovered_combo->setHidden(true);
        }
        if (m_flashforge_discovery_status)
            m_flashforge_discovery_status->setText(
                "Discovery runs on the server's local network and does not contact any printer from the browser.");
        if (m_flashforge_slots_host) {
            m_flashforge_slots_host->clear();
            m_flashforge_slots_host->setHidden(true);
        }
        if (m_flashforge_mapping_host) {
            m_flashforge_mapping_host->clear();
            m_flashforge_mapping_host->setHidden(true);
        }
        if (m_flashforge_ifs)
            m_flashforge_ifs->disable();
        if (m_flashforge_flow)
            m_flashforge_flow->setHidden(true);
        if (m_flashforge_status)
            m_flashforge_status->setText(
                "Test the connection, then read the printer material configuration before uploading.");
        reset_monitor();
        update_host_controls();
        update_print_actions();
        show_status(false, "Printer host changed",
                    std::string("Enter the ") + printer_host_name(connection.host) +
                        " address and test the connection.");
    });

    add_text(*form, "Server address", "override-label");
    m_endpoint = form->addNew<Wt::WLineEdit>();
    m_endpoint->addStyleClass("override-input device-endpoint");
    m_endpoint->setPlaceholderText("http://printer.local:7125");

    m_serial_label = add_text(*form, "Serial number (local API)", "override-label");
    m_serial_number = form->addNew<Wt::WLineEdit>();
    m_serial_number->addStyleClass("override-input device-serial-number");
    m_serial_number->setPlaceholderText("Required with an access code for the local API");

    add_text(*form, "API key / access code / password (optional)", "override-label");
    m_api_key = form->addNew<Wt::WPasswordEdit>();
    m_api_key->addStyleClass("override-input device-api-key");
    m_api_key->setPlaceholderText("Stored only in this browser session");

    m_endpoint->setText(saved.endpoint);
    m_serial_number->setText(saved.serial_number);
    m_api_key->setText(saved.api_key);
    m_ready = saved.ready;

    add_text(*form, "G-code to print", "override-label");
    const PrintableOutput saved_output = m_output.snapshot();
    m_output_label = add_text(*form, saved_output.valid()
                                             ? saved_output.filename + " / " + format_file_size(saved_output.bytes)
                                             : "Complete a slice or choose a G-code file.",
                              "muted-copy");
    m_gcode_file = form->addNew<Wt::WFileUpload>();
    m_gcode_file->addStyleClass("model-upload-input device-gcode-file");
    m_gcode_file->setFilters(".gcode");
    m_gcode_file->setProgressBar(std::make_unique<Wt::WProgressBar>());
    m_gcode_file->uploaded().connect([this]() { use_uploaded_gcode(); });
    m_gcode_file->fileTooLarge().connect([this]() {
        show_status(false, "G-code file is too large", "The file exceeds the active server upload limit.");
    });
    m_use_gcode_button = form->addNew<Wt::WPushButton>("Use G-code file");
    m_use_gcode_button->addStyleClass("button button-secondary device-use-file");
    m_use_gcode_button->clicked().connect([this]() { m_gcode_file->upload(); });

    m_flashforge_options = add_container(*form, "device-flashforge-options");
    add_text(*m_flashforge_options, "Flashforge local API options", "override-section-label");
    add_text(*m_flashforge_options,
             "These options are sent through the server-side Flashforge client when both a serial number and access code are configured.",
             "muted-copy");
    m_flashforge_discover_button = m_flashforge_options->addNew<Wt::WPushButton>("Discover FlashForge printers");
    m_flashforge_discover_button->addStyleClass("button button-secondary device-flashforge-discover");
    m_flashforge_discover_button->clicked().connect([this]() { discover_flashforge(); });
    m_flashforge_discovered_combo = m_flashforge_options->addNew<Wt::WComboBox>();
    m_flashforge_discovered_combo->addStyleClass("profile-combo device-flashforge-discovered");
    m_flashforge_discovered_combo->addItem("No discovered printers");
    m_flashforge_discovered_combo->setHidden(true);
    m_flashforge_discovered_combo->changed().connect([this]() {
        select_flashforge_discovery(m_flashforge_discovered_combo->currentIndex());
    });
    m_flashforge_discovery_status = add_text(
        *m_flashforge_options,
        "Discovery runs on the server's local network and does not contact any printer from the browser.",
        "muted-copy device-flashforge-discovery-status");
    m_flashforge_leveling = m_flashforge_options->addNew<Wt::WCheckBox>("Level bed before print");
    m_flashforge_leveling->addStyleClass("travel-toggle device-flashforge-option");
    m_flashforge_leveling->setChecked(saved.flashforge_leveling_before_print);
    m_flashforge_timelapse = m_flashforge_options->addNew<Wt::WCheckBox>("Record a time-lapse video");
    m_flashforge_timelapse->addStyleClass("travel-toggle device-flashforge-option");
    m_flashforge_timelapse->setChecked(saved.flashforge_time_lapse_video);
    m_flashforge_ifs = m_flashforge_options->addNew<Wt::WCheckBox>("Enable IFS / material station");
    m_flashforge_ifs->addStyleClass("travel-toggle device-flashforge-option");
    m_flashforge_ifs->setChecked(saved.flashforge_use_material_station);
    m_flashforge_ifs->disable();
    m_flashforge_flow = m_flashforge_options->addNew<Wt::WCheckBox>("Run flow calibration before print");
    m_flashforge_flow->addStyleClass("travel-toggle device-flashforge-option");
    m_flashforge_flow->setChecked(saved.flashforge_flow_calibration);
    m_flashforge_flow->setHidden(true);
    m_flashforge_status =
        add_text(*m_flashforge_options,
                 "Test the connection, then read the printer material configuration before uploading.", "muted-copy");
    auto* ff_actions = add_container(*m_flashforge_options, "device-flashforge-actions");
    m_flashforge_refresh_button = ff_actions->addNew<Wt::WPushButton>("Read printer materials");
    m_flashforge_refresh_button->addStyleClass("button button-secondary device-flashforge-refresh");
    m_flashforge_refresh_button->clicked().connect([this]() { prepare_flashforge_upload(false); });
    m_flashforge_sync_button = ff_actions->addNew<Wt::WPushButton>("Sync filaments to Prepare");
    m_flashforge_sync_button->addStyleClass("button button-primary device-flashforge-sync");
    m_flashforge_sync_button->disable();
    m_flashforge_sync_button->clicked().connect([this]() { sync_flashforge_filaments_to_project(); });
    m_flashforge_slots_host = add_container(*m_flashforge_options, "device-flashforge-slots");
    m_flashforge_slots_host->setHidden(true);
    m_flashforge_mapping_host = add_container(*m_flashforge_options, "device-flashforge-mappings");
    m_flashforge_mapping_host->setHidden(true);
    const auto persist_flashforge_options = [this]() {
        PrinterConnection connection = m_settings.snapshot();
        connection.flashforge_leveling_before_print = m_flashforge_leveling->isChecked();
        connection.flashforge_time_lapse_video = m_flashforge_timelapse->isChecked();
        connection.flashforge_use_material_station = m_flashforge_ifs->isChecked();
        connection.flashforge_flow_calibration = m_flashforge_flow->isChecked();
        m_settings.set(std::move(connection));
        if (m_persist_connection)
            m_persist_connection();
    };
    m_flashforge_leveling->changed().connect(persist_flashforge_options);
    m_flashforge_timelapse->changed().connect(persist_flashforge_options);
    m_flashforge_flow->changed().connect(persist_flashforge_options);
    m_flashforge_ifs->changed().connect([this, persist_flashforge_options]() {
        persist_flashforge_options();
        if (m_flashforge_mapping_host)
            m_flashforge_mapping_host->setHidden(!m_flashforge_ifs->isChecked() ||
                                                 !m_flashforge_supports_material_station);
        rebuild_flashforge_mappings();
    });

    auto* actions = add_container(*form, "device-actions");
    m_test_button = actions->addNew<Wt::WPushButton>("Test connection");
    m_test_button->addStyleClass("button button-primary");
    m_test_button->clicked().connect([this]() { test_connection(); });
    m_refresh_button = actions->addNew<Wt::WPushButton>("Refresh status");
    m_refresh_button->addStyleClass("button button-secondary");
    m_refresh_button->clicked().connect([this]() { refresh_status(); });

    auto* status_card = add_container(*grid, "panel-card device-status-card");
    m_status_dot = add_container(*status_card, "status-dot status-offline");
    m_status_title = add_text(*status_card, "No printer connected", "empty-plate-title");
    m_status_detail = add_text(*status_card, "Enter a Moonraker server to test the connection.", "muted-copy");
    auto* monitor = add_container(*status_card, "device-monitor");
    auto add_monitor = [&](const char* label, Wt::WText*& target) {
        auto* reading = add_container(*monitor, "device-monitor-reading");
        add_text(*reading, label, "device-monitor-label");
        target = add_text(*reading, "--", "device-monitor-value");
    };
    add_monitor("Nozzle", m_nozzle_temperature);
    add_monitor("Bed", m_bed_temperature);
    add_monitor("Part fan", m_fan_speed);
    add_monitor("Print time", m_job_time);
    add_monitor("Job progress", m_job_progress);
    m_monitor_controls = add_container(*status_card, "device-monitor-controls");
    auto* temperature_controls = add_container(*m_monitor_controls, "device-monitor-control");
    add_text(*temperature_controls, "Target temperatures", "override-label");
    m_nozzle_target = temperature_controls->addNew<Wt::WLineEdit>();
    m_nozzle_target->addStyleClass("override-input device-target-input");
    m_nozzle_target->setPlaceholderText("Nozzle C");
    m_bed_target = temperature_controls->addNew<Wt::WLineEdit>();
    m_bed_target->addStyleClass("override-input device-target-input");
    m_bed_target->setPlaceholderText("Bed C");
    m_set_temperatures_button =
        temperature_controls->addNew<Wt::WPushButton>("Set temperatures");
    m_set_temperatures_button->addStyleClass("button button-secondary");
    m_set_temperatures_button->clicked().connect([this]() { set_temperatures(); });
    m_monitor_command_buttons.push_back(m_set_temperatures_button);
    auto* fan_controls = add_container(*m_monitor_controls, "device-monitor-control");
    add_text(*fan_controls, "Part fan", "override-label");
    m_fan_target = fan_controls->addNew<Wt::WLineEdit>();
    m_fan_target->addStyleClass("override-input device-target-input");
    m_fan_target->setPlaceholderText("Fan %");
    m_set_fan_button = fan_controls->addNew<Wt::WPushButton>("Set fan");
    m_set_fan_button->addStyleClass("button button-secondary");
    m_set_fan_button->clicked().connect([this]() { set_fan(); });
    m_monitor_command_buttons.push_back(m_set_fan_button);
    m_motion_actions = add_container(*status_card, "device-motion-actions");
    auto add_motion_button = [&](const char* label, const char* script, const char* busy_title,
                                 const char* style_class) {
        auto* button = m_motion_actions->addNew<Wt::WPushButton>(label);
        button->addStyleClass(style_class);
        button->clicked().connect([this, script, busy_title]() {
            send_gcode_script(script, Request::home_axes, busy_title);
        });
        m_monitor_command_buttons.push_back(button);
    };
    add_motion_button("Home X", "G28 X", "Homing X", "button button-secondary");
    add_motion_button("Home Y", "G28 Y", "Homing Y", "button button-secondary");
    add_motion_button("Home Z", "G28 Z", "Homing Z", "button button-secondary");
    add_motion_button("Home all", "G28", "Homing all axes", "button button-secondary");
    auto* disable_motors = m_motion_actions->addNew<Wt::WPushButton>("Disable motors");
    disable_motors->addStyleClass("button button-secondary");
    disable_motors->clicked().connect([this]() {
        send_gcode_script("M84", Request::disable_motors, "Disabling motors");
    });
    m_monitor_command_buttons.push_back(disable_motors);
    auto* emergency = m_motion_actions->addNew<Wt::WPushButton>("Emergency stop");
    emergency->addStyleClass("button button-danger");
    emergency->clicked().connect([this]() { confirm_emergency_stop(); });
    m_monitor_command_buttons.push_back(emergency);

    m_console_host = add_container(*status_card, "device-console-host");
    add_text(*m_console_host, "G-code console", "override-label");
    auto* console = add_container(*m_console_host, "device-console");
    m_console_command = console->addNew<Wt::WLineEdit>();
    m_console_command->addStyleClass("override-input device-console-input");
    m_console_command->setPlaceholderText("Send a G-code command");
    m_console_run_button = console->addNew<Wt::WPushButton>("Run command");
    m_console_run_button->addStyleClass("button button-secondary");
    m_console_run_button->clicked().connect([this]() { run_console_command(); });
    m_monitor_command_buttons.push_back(m_console_run_button);
    m_console_status = add_text(*m_console_host, "No console command sent.", "muted-copy console-status");
    m_last_updated = add_text(*status_card, "No status update received.", "muted-copy monitor-updated");
    m_status_auto_refresh = status_card->addNew<Wt::WCheckBox>("Auto-refresh status every 3 seconds");
    m_status_auto_refresh->addStyleClass("travel-toggle monitor-auto-refresh");
    m_status_auto_refresh->setChecked(saved.status_auto_refresh);
    m_status_timer = std::make_unique<Wt::WTimer>();
    m_status_timer->setInterval(std::chrono::seconds(saved.status_refresh_seconds));
    m_status_timer->timeout().connect([this]() {
        if (m_status_auto_refresh->isChecked() && m_ready && m_request == Request::none &&
            printer_host_has_status_monitoring(m_settings.snapshot()))
            refresh_status();
    });
    m_status_auto_refresh->changed().connect([this]() {
        PrinterConnection connection = m_settings.snapshot();
        connection.status_auto_refresh = m_status_auto_refresh->isChecked();
        m_settings.set(std::move(connection));
        if (m_status_auto_refresh->isChecked())
            m_status_timer->start();
        else
            m_status_timer->stop();
    });
    if (saved.status_auto_refresh)
        m_status_timer->start();

    auto* job_actions = add_container(*status_card, "device-job-actions");
    m_upload_print_button = job_actions->addNew<Wt::WPushButton>("Upload and start");
    m_upload_print_button->addStyleClass("button button-primary");
    m_upload_print_button->clicked().connect([this]() { upload_gcode(); });
    m_pause_button = job_actions->addNew<Wt::WPushButton>("Pause");
    m_pause_button->addStyleClass("button button-secondary");
    m_pause_button->clicked().connect([this]() { pause_print(); });
    m_resume_button = job_actions->addNew<Wt::WPushButton>("Resume");
    m_resume_button->addStyleClass("button button-secondary");
    m_resume_button->clicked().connect([this]() { resume_print(); });
    m_cancel_button = job_actions->addNew<Wt::WPushButton>("Cancel print");
    m_cancel_button->addStyleClass("button button-secondary");
    m_cancel_button->clicked().connect([this]() { cancel_print(); });

    m_queue_card = add_container(*this, "panel-card device-queue-card");
    auto* queue_heading = add_container(*m_queue_card, "card-heading");
    auto* queue_copy = add_container(*queue_heading, "slice-heading-copy");
    add_text(*queue_copy, "Print queue", "card-title");
    m_queue_label = add_text(*queue_copy, "Refresh after connecting to inspect queued jobs.", "muted-copy");
    m_refresh_queue_button = queue_heading->addNew<Wt::WPushButton>("Refresh queue");
    m_refresh_queue_button->addStyleClass("button button-secondary");
    m_refresh_queue_button->clicked().connect([this]() { refresh_queue(); });
    m_queue_combo = m_queue_card->addNew<Wt::WComboBox>();
    m_queue_combo->addStyleClass("profile-combo queue-combo");
    m_queue_combo->addItem("No queued jobs");
    auto* queue_actions = add_container(*m_queue_card, "device-job-actions");
    m_start_queue_button = queue_actions->addNew<Wt::WPushButton>("Start next job");
    m_start_queue_button->addStyleClass("button button-primary");
    m_start_queue_button->clicked().connect([this]() { start_queue(); });
    m_remove_queue_button = queue_actions->addNew<Wt::WPushButton>("Remove selected");
    m_remove_queue_button->addStyleClass("button button-secondary");
    m_remove_queue_button->clicked().connect([this]() { remove_queue(); });

    m_history_card = add_container(*this, "panel-card device-history-card");
    auto* history_heading = add_container(*m_history_card, "card-heading");
    auto* history_copy = add_container(*history_heading, "slice-heading-copy");
    add_text(*history_copy, "Recent jobs", "card-title");
    add_text(*history_copy, "Refresh to load Moonraker job history.", "muted-copy");
    m_refresh_history_button = history_heading->addNew<Wt::WPushButton>("Refresh history");
    m_refresh_history_button->addStyleClass("button button-secondary");
    m_refresh_history_button->clicked().connect([this]() { refresh_history(); });
    m_history_list = add_container(*m_history_card, "device-history-list");

    m_webcam_card = add_container(*this, "panel-card device-webcam-card");
    auto* webcam_heading = add_container(*m_webcam_card, "card-heading");
    auto* webcam_copy = add_container(*webcam_heading, "slice-heading-copy");
    add_text(*webcam_copy, "Webcam", "card-title");
    add_text(*webcam_copy, "Snapshots are proxied through the authenticated session.", "muted-copy");
    m_discover_webcam_button = webcam_heading->addNew<Wt::WPushButton>("Discover webcam");
    m_discover_webcam_button->addStyleClass("button button-secondary");
    m_discover_webcam_button->clicked().connect([this]() { discover_webcam(); });
    m_refresh_webcam_button = webcam_heading->addNew<Wt::WPushButton>("Refresh image");
    m_refresh_webcam_button->addStyleClass("button button-primary");
    m_refresh_webcam_button->clicked().connect([this]() { refresh_webcam(); });
    m_webcam_combo = m_webcam_card->addNew<Wt::WComboBox>();
    m_webcam_combo->addStyleClass("profile-combo webcam-combo");
    m_webcam_combo->addItem("No webcam discovered");
    m_webcam_combo->changed().connect([this]() {
        const int index = m_webcam_combo->currentIndex();
        if (index < 0 || static_cast<std::size_t>(index) >= m_webcam_options.size()) {
            m_webcam_snapshot_url.clear();
            update_print_actions();
            return;
        }
        m_webcam_snapshot_url = m_webcam_options[static_cast<std::size_t>(index)].second;
        m_webcam_host->clear();
        add_text(*m_webcam_host, m_webcam_options[static_cast<std::size_t>(index)].first +
                                      " is selected. Refresh the image to load a snapshot.",
                 "muted-copy");
    });
    m_webcam_timer = std::make_unique<Wt::WTimer>();
    m_webcam_timer->setInterval(std::chrono::seconds(saved.webcam_refresh_seconds));
    m_webcam_timer->timeout().connect([this]() {
        if (m_webcam_auto_refresh && m_webcam_auto_refresh->isChecked() && m_request == Request::none)
            refresh_webcam(false);
    });
    m_webcam_auto_refresh = m_webcam_card->addNew<Wt::WCheckBox>(
        "Auto-refresh every " + std::to_string(saved.webcam_refresh_seconds) + " seconds");
    m_webcam_auto_refresh->addStyleClass("travel-toggle webcam-auto-refresh");
    m_webcam_auto_refresh->setChecked(saved.webcam_auto_refresh);
    m_webcam_auto_refresh->changed().connect([this]() {
        PrinterConnection connection = m_settings.snapshot();
        connection.webcam_auto_refresh = m_webcam_auto_refresh->isChecked();
        m_settings.set(std::move(connection));
        if (m_webcam_auto_refresh->isChecked()) {
            m_webcam_timer->start();
            if (m_ready && !m_webcam_snapshot_url.empty() && m_request == Request::none)
                refresh_webcam(false);
        } else {
            m_webcam_timer->stop();
        }
    });
    if (saved.webcam_auto_refresh)
        m_webcam_timer->start();
    m_webcam_host = add_container(*m_webcam_card, "webcam-host");
    add_text(*m_webcam_host, "No webcam discovered", "muted-copy");

    m_client.setTimeout(std::chrono::seconds(8));
    m_client.setMaximumResponseSize(10 * 1024 * 1024);
    m_client_connection = m_client.done().connect([this](const Wt::AsioWrapper::error_code& error,
                                                       const Wt::Http::Message& message) {
        response(error, message);
    });
    update_host_controls();
    update_print_actions();
    if (saved.ready && saved.host == PrinterHostType::flashforge && !saved.serial_number.empty() &&
        !saved.api_key.empty()) {
        m_ready = true;
        update_print_actions();
        prepare_flashforge_upload(false);
    }
}

DevicePanel::~DevicePanel()
{
    m_alive->store(false, std::memory_order_release);
    const bool flashforge_control_pending = m_flashforge_control_job.running();
    m_printer_job.cancel_and_wait();
    m_flashforge_job.cancel_and_wait();
    m_flashforge_discovery_job.cancel_and_wait();
    m_flashforge_control_job.cancel_and_wait();
    m_client_connection.disconnect();
    if (m_request != Request::none && m_request != Request::test_connection &&
        m_request != Request::upload_gcode && m_request != Request::flashforge_prepare &&
        m_request != Request::flashforge_discovery && !flashforge_control_pending)
        m_updates.release();
    m_client.abort();
}

void DevicePanel::update_host_controls()
{
    const PrinterConnection connection = m_settings.snapshot();
    const PrinterHostType host_type = connection.host;
    if (m_host_combo && m_host_combo->currentIndex() != printer_host_combo_index(host_type))
        m_host_combo->setCurrentIndex(printer_host_combo_index(host_type));
    if (m_form_title) {
        switch (host_type) {
        case PrinterHostType::moonraker: m_form_title->setText("Moonraker connection"); break;
        case PrinterHostType::octoprint: m_form_title->setText("OctoPrint connection"); break;
        case PrinterHostType::prusalink: m_form_title->setText("PrusaLink connection"); break;
        case PrinterHostType::prusaconnect: m_form_title->setText("PrusaConnect connection"); break;
        case PrinterHostType::duet: m_form_title->setText("Duet connection"); break;
        case PrinterHostType::astrobox: m_form_title->setText("AstroBox connection"); break;
        case PrinterHostType::esp3d: m_form_title->setText("ESP3D connection"); break;
        case PrinterHostType::flashair: m_form_title->setText("FlashAir connection"); break;
        case PrinterHostType::flashforge: m_form_title->setText("Flashforge connection"); break;
        }
    }
    if (m_form_description) {
        switch (host_type) {
        case PrinterHostType::moonraker:
            m_form_description->setText("Connect to a Klipper printer through its Moonraker HTTP server.");
            break;
        case PrinterHostType::octoprint:
            m_form_description->setText("Connect to a printer through the OctoPrint REST API.");
            break;
        case PrinterHostType::prusalink:
            m_form_description->setText("Test and send files through OrcaSlicer's PrusaLink print host client.");
            break;
        case PrinterHostType::prusaconnect:
            m_form_description->setText("Test and send files through OrcaSlicer's PrusaConnect print host client.");
            break;
        case PrinterHostType::duet:
            m_form_description->setText("Test and send files through OrcaSlicer's Duet print host client.");
            break;
        case PrinterHostType::astrobox:
            m_form_description->setText("Test and send files through OrcaSlicer's AstroBox print host client.");
            break;
        case PrinterHostType::esp3d:
            m_form_description->setText("Test and send files through OrcaSlicer's ESP3D print host client.");
            break;
        case PrinterHostType::flashair:
            m_form_description->setText("Upload G-code files through OrcaSlicer's FlashAir print host client.");
            break;
        case PrinterHostType::flashforge:
            m_form_description->setText(
                "Use Flashforge's local HTTP API with a serial number and access code, or its serial TCP protocol.");
            break;
        }
    }
    if (m_endpoint) {
        switch (host_type) {
        case PrinterHostType::moonraker: m_endpoint->setPlaceholderText("http://printer.local:7125"); break;
        case PrinterHostType::octoprint: m_endpoint->setPlaceholderText("http://octoprint.local"); break;
        case PrinterHostType::prusalink: m_endpoint->setPlaceholderText("http://prusalink.local"); break;
        case PrinterHostType::prusaconnect: m_endpoint->setPlaceholderText("https://connect.prusa3d.com"); break;
        case PrinterHostType::duet: m_endpoint->setPlaceholderText("http://duet.local"); break;
        case PrinterHostType::astrobox: m_endpoint->setPlaceholderText("http://astrobox.local"); break;
        case PrinterHostType::esp3d: m_endpoint->setPlaceholderText("http://esp3d.local"); break;
        case PrinterHostType::flashair: m_endpoint->setPlaceholderText("http://flashair.local"); break;
        case PrinterHostType::flashforge: m_endpoint->setPlaceholderText("http://flashforge.local"); break;
        }
    }
    const bool flashforge = host_type == PrinterHostType::flashforge;
    if (m_serial_label)
        m_serial_label->setHidden(!flashforge);
    if (m_serial_number)
        m_serial_number->setHidden(!flashforge);
    if (m_flashforge_options)
        m_flashforge_options->setHidden(!flashforge);
    if (!m_ready && m_status_detail)
        m_status_detail->setText(std::string("Enter a ") + printer_host_name(host_type) + " address to test the connection.");

    const bool moonraker = host_type == PrinterHostType::moonraker;
    const bool flashforge_local = host_type == PrinterHostType::flashforge &&
                                  !connection.serial_number.empty() && !connection.api_key.empty();
    if (m_monitor_controls)
        m_monitor_controls->setHidden(!moonraker && !flashforge_local);
    for (Wt::WContainerWidget* host_card : {m_motion_actions, m_console_host, m_queue_card,
                                            m_history_card, m_webcam_card}) {
        if (host_card)
            host_card->setHidden(!moonraker);
    }
    const bool has_status = printer_host_has_status_monitoring(connection);
    const bool has_job_control = printer_host_has_direct_job_control(connection);
    if (m_refresh_button)
        m_refresh_button->setHidden(!has_status);
    if (m_status_auto_refresh)
        m_status_auto_refresh->setHidden(!has_status);
    if (m_upload_print_button)
        m_upload_print_button->setText(printer_host_starts_print(host_type) ? "Upload and start" : "Upload G-code");
    for (Wt::WPushButton* button : {m_pause_button, m_resume_button, m_cancel_button}) {
        if (button)
            button->setHidden(!has_job_control);
    }
}

void DevicePanel::test_connection()
{
    if (m_request != Request::none)
        return;
    const PrinterConnection current = m_settings.snapshot();
    const NormalizedEndpoint normalized = normalize_printer_endpoint(m_endpoint->text().toUTF8(), current.host);
    if (!normalized.valid) {
        show_status(false, "Invalid server address", normalized.error);
        return;
    }
    m_endpoint->setText(normalized.endpoint);
    PrinterConnection connection = m_settings.snapshot();
    connection.endpoint = normalized.endpoint;
    connection.api_key = m_api_key->text().toUTF8();
    connection.serial_number = m_serial_number->text().toUTF8();
    connection.host = current.host;
    connection.ready = false;
    m_settings.set(connection);
    m_flashforge_prepared = false;
    m_flashforge_filaments.clear();
    m_flashforge_slots.clear();
    m_flashforge_assignments.clear();
    m_request = Request::test_connection;
    m_request_host = connection.host;
    set_busy(true);
    show_status(false, "Testing connection",
                std::string("Testing ") + printer_host_name(connection.host) +
                    " through OrcaSlicer's print host backend.");

    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_printer_job.start_test(
        {connection.host, connection.endpoint, connection.api_key, connection.serial_number},
        [this, alive, session_id, updates](PrinterHostResult result) {
            post_to_session(session_id, alive,
                            [this, result = std::move(result)]() mutable {
                                finish_test_connection(std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_request = Request::none;
        m_updates.release();
        set_busy(false);
        show_status(false, "Printer backend unavailable",
                    "The native print host client is unavailable in this web build.");
    }
}

void DevicePanel::finish_test_connection(PrinterHostResult result)
{
    m_request = Request::none;
    PrinterConnection connection = m_settings.snapshot();
    if (!result.ok) {
        m_ready = false;
        m_print_state.clear();
        connection.ready = false;
        m_settings.set(connection);
        reset_monitor();
        show_status(false, "Printer connection failed", result.message);
        set_busy(false);
        return;
    }

    m_ready = true;
    m_print_state.clear();
    connection.ready = true;
    m_settings.set(connection);
    if (m_persist_connection)
        m_persist_connection();
    update_host_controls();
    reset_monitor();
    show_status(true, std::string(printer_host_name(connection.host)) + " reachable",
                result.message);
    set_busy(false);
    if (connection.host == PrinterHostType::flashforge && !connection.serial_number.empty() &&
        !connection.api_key.empty()) {
        prepare_flashforge_upload(false);
    }
}

void DevicePanel::prepare_flashforge_upload(bool for_upload)
{
    if (m_request != Request::none)
        return;
    const PrinterConnection connection = m_settings.snapshot();
    if (connection.host != PrinterHostType::flashforge) {
        show_status(m_ready, "Flashforge preparation unavailable", "Select Flashforge as the printer host first.");
        return;
    }
    if (!m_ready) {
        show_status(false, "Test the Flashforge connection first", "Read printer materials after the connection succeeds.");
        return;
    }
    if (connection.serial_number.empty() || connection.api_key.empty()) {
        show_status(m_ready, "Flashforge local API not configured",
                    "Enter both the serial number and access code to read IFS slots. Serial uploads remain available.");
        return;
    }

    m_request = Request::flashforge_prepare;
    m_request_host = connection.host;
    set_busy(true);
    show_status(false, "Reading Flashforge materials",
                "The server is requesting the material slots and project filament data.");
    const ProfileSelection profiles = m_project_settings.snapshot();
    const std::uint64_t profile_revision = m_project_settings.revision();
    const std::vector<std::uint32_t> used_filaments = m_output.snapshot().used_filaments;
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_flashforge_job.start(
        {connection.host, connection.endpoint, connection.api_key, connection.serial_number}, profiles,
        used_filaments,
        [this, alive, session_id, updates, for_upload, profile_revision](FlashforgePrepareResult result) {
            post_to_session(session_id, alive,
                            [this, result = std::move(result), for_upload, profile_revision]() mutable {
                                finish_flashforge_preparation(std::move(result), for_upload, profile_revision);
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_request = Request::none;
        m_updates.release();
        set_busy(false);
        show_status(false, "Flashforge material request could not start", "Another printer backend request is running.");
    }
}

void DevicePanel::discover_flashforge()
{
    if (m_request != Request::none)
        return;
    if (m_settings.snapshot().host != PrinterHostType::flashforge) {
        show_status(m_ready, "FlashForge discovery unavailable", "Select FlashForge as the printer host first.");
        return;
    }

    m_request = Request::flashforge_discovery;
    m_request_host = PrinterHostType::flashforge;
    set_busy(true);
    if (m_flashforge_discovery_status)
        m_flashforge_discovery_status->setText(
            "Searching the server's local network for FlashForge printers...");
    show_status(false, "Discovering FlashForge printers",
                "The server is broadcasting a discovery request; browsers never contact the printer.");
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_flashforge_discovery_job.start(
        [this, alive, session_id, updates](FlashforgeDiscoveryResult result) {
            post_to_session(session_id, alive,
                            [this, result = std::move(result)]() mutable {
                                finish_flashforge_discovery(std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_request = Request::none;
        m_updates.release();
        set_busy(false);
        show_status(false, "FlashForge discovery could not start", "Another printer backend request is running.");
    }
}

void DevicePanel::finish_flashforge_discovery(FlashforgeDiscoveryResult result)
{
    m_request = Request::none;
    set_busy(false);
    m_flashforge_discovered = result.printers;
    if (!result.ok || m_flashforge_discovered.empty()) {
        m_flashforge_discovered.clear();
        if (m_flashforge_discovered_combo) {
            m_flashforge_discovered_combo->clear();
            m_flashforge_discovered_combo->addItem("No discovered printers");
            m_flashforge_discovered_combo->setHidden(true);
        }
        if (m_flashforge_discovery_status)
            m_flashforge_discovery_status->setText(result.message);
        show_status(m_ready, m_ready ? "FlashForge printer already connected" : "No FlashForge printers found",
                    result.message);
        return;
    }

    if (m_flashforge_discovered_combo) {
        m_flashforge_discovered_combo->clear();
        m_flashforge_discovered_combo->addItem(
            "Select discovered printer (" + std::to_string(m_flashforge_discovered.size()) + ")");
        for (const FlashforgeDiscoveredHost& printer : m_flashforge_discovered)
            m_flashforge_discovered_combo->addItem(
                printer.name + (printer.serial_number.empty() ? std::string{} : " - " + printer.serial_number) +
                " - " + printer.endpoint);
        m_flashforge_discovered_combo->setHidden(false);
        m_flashforge_discovered_combo->setCurrentIndex(m_flashforge_discovered.size() == 1 ? 1 : 0);
    }
    if (m_flashforge_discovery_status)
        m_flashforge_discovery_status->setText(result.message + " Select a printer to fill its endpoint and serial number.");
    if (m_flashforge_discovered.size() == 1)
        select_flashforge_discovery(1);
    else
        show_status(false, "FlashForge printers discovered",
                    "Select a discovered printer, then enter its local API access code and test the connection.");
}

void DevicePanel::select_flashforge_discovery(int index)
{
    if (index <= 0 || static_cast<std::size_t>(index) > m_flashforge_discovered.size())
        return;
    const FlashforgeDiscoveredHost& selected = m_flashforge_discovered[static_cast<std::size_t>(index - 1)];
    if (m_endpoint)
        m_endpoint->setText(selected.endpoint);
    if (m_serial_number)
        m_serial_number->setText(selected.serial_number);
    PrinterConnection connection = m_settings.snapshot();
    connection.host = PrinterHostType::flashforge;
    connection.endpoint = selected.endpoint;
    connection.serial_number = selected.serial_number;
    connection.ready = false;
    m_settings.set(std::move(connection));
    if (m_persist_connection)
        m_persist_connection();
    m_ready = false;
    m_flashforge_prepared = false;
    m_flashforge_filaments.clear();
    m_flashforge_slots.clear();
    m_flashforge_assignments.clear();
    if (m_flashforge_slots_host) {
        m_flashforge_slots_host->clear();
        m_flashforge_slots_host->setHidden(true);
    }
    if (m_flashforge_mapping_host) {
        m_flashforge_mapping_host->clear();
        m_flashforge_mapping_host->setHidden(true);
    }
    if (m_flashforge_ifs)
        m_flashforge_ifs->disable();
    if (m_flashforge_flow)
        m_flashforge_flow->setHidden(true);
    if (m_flashforge_status)
        m_flashforge_status->setText(
            "Test the connection, then read the printer material configuration before uploading.");
    if (m_flashforge_discovery_status)
        m_flashforge_discovery_status->setText(
            selected.name + " selected. Enter its local API access code, then test the connection.");
    show_status(false, "FlashForge printer selected",
                selected.name + " at " + selected.endpoint +
                    ". Enter the access code before testing the local API connection.");
    update_print_actions();
}

void DevicePanel::refresh_flashforge_status()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.host != PrinterHostType::flashforge || connection.endpoint.empty() ||
        connection.serial_number.empty() || connection.api_key.empty() || m_request != Request::none)
        return;

    m_request = Request::refresh_status;
    m_request_host = PrinterHostType::flashforge;
    set_busy(true);
    show_status(false, "Refreshing Flashforge status",
                "The server is reading temperature, progress and layer information from the local API.");
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_flashforge_control_job.start_status(
        {connection.host, connection.endpoint, connection.api_key, connection.serial_number},
        [this, alive, session_id, updates](FlashforgeOperationResult result) {
            post_to_session(session_id, alive,
                            [this, result = std::move(result)]() mutable {
                                finish_flashforge_operation(std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_request = Request::none;
        m_updates.release();
        set_busy(false);
        show_status(false, "Flashforge status could not start", "Another printer backend request is running.");
    }
}

void DevicePanel::start_flashforge_job_action(Request operation, const std::string& action,
                                              const char* status_title)
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.host != PrinterHostType::flashforge || connection.endpoint.empty() ||
        connection.serial_number.empty() || connection.api_key.empty() || m_request != Request::none)
        return;

    m_request = operation;
    m_request_host = PrinterHostType::flashforge;
    set_busy(true);
    show_status(true, status_title, "Sending the command through the server-side Flashforge local API client.");
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_flashforge_control_job.start_job_action(
        {connection.host, connection.endpoint, connection.api_key, connection.serial_number}, action,
        [this, alive, session_id, updates](FlashforgeOperationResult result) {
            post_to_session(session_id, alive,
                            [this, result = std::move(result)]() mutable {
                                finish_flashforge_operation(std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        m_request = Request::none;
        m_updates.release();
        set_busy(false);
        show_status(false, "Flashforge command could not start", "Another printer backend request is running.");
    }
}

void DevicePanel::finish_flashforge_operation(FlashforgeOperationResult result)
{
    const Request operation = m_request;
    m_request = Request::none;
    if (!result.ok) {
        set_busy(false);
        show_status(false, operation == Request::refresh_status ? "Flashforge status unavailable"
                                                               : "Flashforge command failed",
                    result.message);
        return;
    }

    if (operation == Request::refresh_status) {
        if (!result.status) {
            set_busy(false);
            show_status(false, "Flashforge status unavailable", result.message);
            return;
        }
        const FlashforgeStatusInfo& status = *result.status;
        m_print_state = status.state;
        if (m_nozzle_temperature)
            m_nozzle_temperature->setText(format_number(status.nozzle_temperature) + " / " +
                                          format_number(status.nozzle_target_temperature) + " C");
        if (m_bed_temperature)
            m_bed_temperature->setText(format_number(status.bed_temperature) + " / " +
                                       format_number(status.bed_target_temperature) + " C");
        if (m_fan_speed)
            m_fan_speed->setText(std::to_string(status.cooling_fan_speed) + "%");
        if (m_job_time)
            m_job_time->setText(format_duration(status.elapsed_seconds));
        if (m_job_progress)
            m_job_progress->setText(format_number(std::clamp(status.progress * 100.0, 0.0, 100.0)) + "%");
        if (m_last_updated)
            m_last_updated->setText("Last updated " + current_utc_time() + " UTC");
        std::string detail = "Printer state: " + (status.state.empty() ? std::string("unknown") : status.state);
        if (!status.filename.empty())
            detail += " File: " + status.filename;
        if (status.total_layers > 0)
            detail += " Layer: " + std::to_string(status.current_layer) + "/" +
                      std::to_string(status.total_layers);
        if (!status.error_code.empty())
            detail += " Error: " + status.error_code;
        set_busy(false);
        show_status(true, "Flashforge printer status", detail);
        return;
    }

    if (operation == Request::pause_print)
        m_print_state = "paused";
    else if (operation == Request::resume_print)
        m_print_state = "printing";
    else if (operation == Request::cancel_print)
        m_print_state = "canceling";
    set_busy(false);
    show_status(true, "Flashforge command accepted", result.message);
}

void DevicePanel::finish_flashforge_preparation(FlashforgePrepareResult result, bool for_upload,
                                                std::uint64_t profile_revision)
{
    m_request = Request::none;
    set_busy(false);
    m_flashforge_slots = result.slots;
    m_flashforge_filaments = result.filaments;
    m_flashforge_manual_filament_change = result.manual_filament_change;
    m_flashforge_flow_calibration_supported = result.flow_calibration_supported;
    m_flashforge_supports_material_station = result.supports_material_station;
    m_flashforge_profile_revision = profile_revision;
    m_flashforge_prepared = result.ok;

    if (!result.ok) {
        m_flashforge_assignments.clear();
        if (m_flashforge_ifs)
            m_flashforge_ifs->disable();
        if (m_flashforge_flow)
            m_flashforge_flow->setHidden(true);
        if (m_flashforge_status)
            m_flashforge_status->setText(result.message);
        if (m_flashforge_slots_host) {
            m_flashforge_slots_host->clear();
            m_flashforge_slots_host->setHidden(true);
        }
        if (m_flashforge_mapping_host)
            m_flashforge_mapping_host->setHidden(true);
        update_print_actions();
        show_status(false, "Flashforge materials unavailable", result.message);
        return;
    }

    const bool can_use_station = result.supports_material_station && !result.manual_filament_change;
    if (m_flashforge_ifs) {
        if (can_use_station)
            m_flashforge_ifs->enable();
        else {
            m_flashforge_ifs->setChecked(false);
            m_flashforge_ifs->disable();
        }
    }
    if (m_flashforge_flow) {
        m_flashforge_flow->setHidden(!result.flow_calibration_supported);
        if (!result.flow_calibration_supported)
            m_flashforge_flow->setChecked(false);
    }
    PrinterConnection connection = m_settings.snapshot();
    bool options_changed = false;
    if (!can_use_station && connection.flashforge_use_material_station) {
        connection.flashforge_use_material_station = false;
        options_changed = true;
    }
    if (!result.flow_calibration_supported && connection.flashforge_flow_calibration) {
        connection.flashforge_flow_calibration = false;
        options_changed = true;
    }
    if (options_changed) {
        m_settings.set(std::move(connection));
        if (m_persist_connection)
            m_persist_connection();
    }

    const bool use_station = m_flashforge_ifs && m_flashforge_ifs->isChecked() && can_use_station;
    if (use_station) {
        m_flashforge_assignments = auto_assign_flashforge_slots(result.filaments, result.slots);
        rebuild_flashforge_mappings();
        if (m_flashforge_mapping_host)
            m_flashforge_mapping_host->setHidden(false);
    } else {
        m_flashforge_assignments.assign(result.filaments.size(), 0);
        if (m_flashforge_slots_host) {
            m_flashforge_slots_host->clear();
            m_flashforge_slots_host->setHidden(true);
        }
        if (m_flashforge_mapping_host) {
            m_flashforge_mapping_host->clear();
            m_flashforge_mapping_host->setHidden(true);
        }
    }
    rebuild_flashforge_loaded_slots();
    update_print_actions();
    if (m_flashforge_status)
        m_flashforge_status->setText(result.message);
    show_status(true, "Flashforge materials ready",
                for_upload ? "Review the material mapping and click Upload and start again." : result.message);
}

void DevicePanel::rebuild_flashforge_loaded_slots()
{
    if (!m_flashforge_slots_host)
        return;
    m_flashforge_slots_host->clear();
    if (!m_flashforge_prepared || m_flashforge_slots.empty()) {
        m_flashforge_slots_host->setHidden(true);
        return;
    }
    add_text(*m_flashforge_slots_host, "Loaded printer filaments (IFS)", "override-label");
    std::vector<FlashforgeSlotInfo> ordered = m_flashforge_slots;
    std::sort(ordered.begin(), ordered.end(),
              [](const FlashforgeSlotInfo& left, const FlashforgeSlotInfo& right) {
                  return left.slot_id < right.slot_id;
              });
    for (const FlashforgeSlotInfo& slot : ordered) {
        auto* row = add_container(*m_flashforge_slots_host, "device-flashforge-slot-row");
        std::string color = slot.material_color;
        if (!color.empty() && color.front() != '#')
            color.insert(color.begin(), '#');
        const bool valid_color = color.size() == 7 && color.front() == '#' &&
                                 std::all_of(color.begin() + 1, color.end(),
                                             [](unsigned char c) { return std::isxdigit(c) != 0; });
        auto* swatch = add_container(*row, "filament-color-swatch");
        swatch->setAttributeValue("style", "background-color:" +
                                               (slot.has_filament && valid_color ? color : std::string("#D1D5DB")) +
                                               ";");
        std::string label = "Slot " + std::to_string(slot.slot_id) + ": ";
        if (!slot.has_filament) {
            label += "Empty";
        } else {
            label += slot.material_name.empty() ? "Unknown" : slot.material_name;
            if (valid_color)
                label += " (" + color + ")";
        }
        add_text(*row, label, "device-flashforge-slot-label");
    }
    m_flashforge_slots_host->setHidden(false);
}

void DevicePanel::sync_flashforge_filaments_to_project()
{
    if (!m_flashforge_prepared || m_flashforge_slots.empty()) {
        show_status(m_ready, "No Flashforge IFS slots loaded",
                    "Read printer materials before syncing filaments to Prepare.");
        return;
    }
    std::vector<FlashforgeSlotInfo> loaded;
    for (const FlashforgeSlotInfo& slot : m_flashforge_slots) {
        if (slot.has_filament)
            loaded.push_back(slot);
    }
    if (loaded.empty()) {
        show_status(m_ready, "No loaded IFS filaments", "Load at least one filament in the printer IFS to sync.");
        return;
    }
    std::sort(loaded.begin(), loaded.end(),
              [](const FlashforgeSlotInfo& left, const FlashforgeSlotInfo& right) {
                  return left.slot_id < right.slot_id;
              });
    if (loaded.size() > max_filament_slots)
        loaded.resize(max_filament_slots);

    auto upper_copy = [](std::string text) {
        for (char& ch : text)
            ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        return text;
    };

    ProfileSelection selection = m_project_settings.snapshot();
    if (selection.vendor != "Flashforge") {
        const ProfileCatalog& ff_catalog = load_profile_catalog("Flashforge");
        if (ff_catalog.available()) {
            selection = default_profile_selection(ff_catalog);
            std::string discovered_name;
            if (m_flashforge_discovered_combo) {
                const int idx = m_flashforge_discovered_combo->currentIndex();
                if (idx > 0 && static_cast<std::size_t>(idx) <= m_flashforge_discovered.size())
                    discovered_name = upper_copy(m_flashforge_discovered[static_cast<std::size_t>(idx - 1)].name);
            }
            const PrinterProfiles* matched_printer = nullptr;
            if (!discovered_name.empty()) {
                for (const PrinterProfiles& candidate : ff_catalog.printers) {
                    const std::string model_up = upper_copy(candidate.model);
                    const std::string name_up = upper_copy(candidate.name);
                    if ((!model_up.empty() && discovered_name.find(model_up) != std::string::npos) ||
                        name_up.find(discovered_name) != std::string::npos) {
                        matched_printer = &candidate;
                        if (candidate.name.find("0.4 nozzle") != std::string::npos)
                            break;
                    }
                }
            }
            if (matched_printer) {
                selection.printer = matched_printer->name;
                if (!matched_printer->processes.empty()) {
                    selection.process = matched_printer->processes.front().name;
                    for (const ProcessProfiles& proc : matched_printer->processes) {
                        if (proc.name.find("0.20mm Standard") != std::string::npos) {
                            selection.process = proc.name;
                            break;
                        }
                    }
                }
            }
        }
    }

    const ProfileCatalog& catalog = load_profile_catalog(selection.vendor);
    if (!catalog.available()) {
        show_status(m_ready, "Profile catalog unavailable", "Cannot sync filaments without the profile catalog.");
        return;
    }
    const auto printer_it = std::find_if(catalog.printers.begin(), catalog.printers.end(),
                                         [&](const PrinterProfiles& p) { return p.name == selection.printer; });
    const PrinterProfiles& printer =
        printer_it == catalog.printers.end() ? catalog.printers.front() : *printer_it;
    selection.printer = printer.name;
    if (printer.processes.empty()) {
        show_status(m_ready, "No compatible processes", "The selected printer has no compatible processes.");
        return;
    }
    const auto process_it = std::find_if(printer.processes.begin(), printer.processes.end(),
                                         [&](const ProcessProfiles& p) { return p.name == selection.process; });
    const ProcessProfiles& process =
        process_it == printer.processes.end() ? printer.processes.front() : *process_it;
    selection.process = process.name;
    if (process.filaments.empty()) {
        show_status(m_ready, "No compatible filaments", "The selected printer/process has no compatible filaments.");
        return;
    }

    auto match_filament_profile = [&](const std::string& material) -> std::string {
        const std::string mat = upper_copy(material);
        if (!mat.empty()) {
            const std::string generic_pref = "GENERIC " + mat + " @";
            for (const std::string& name : process.filaments) {
                const std::string up = upper_copy(name);
                if (up.rfind(generic_pref, 0) == 0)
                    return name;
            }
            for (const std::string& name : process.filaments) {
                const std::string up = upper_copy(name);
                if (up.find("GENERIC " + mat) != std::string::npos)
                    return name;
            }
            for (const std::string& name : process.filaments) {
                const std::string up = upper_copy(name);
                if (up.find(mat) != std::string::npos)
                    return name;
            }
        }
        return process.filaments.front();
    };

    const std::uint32_t extruder_count = std::max<std::uint32_t>(printer.extruder_count, 1);
    selection.additional_filaments.clear();
    selection.filament_map.clear();
    selection.filament_overrides.clear();
    selection.filament_overrides.resize(loaded.size());

    for (std::size_t index = 0; index < loaded.size(); ++index) {
        const std::string matched = match_filament_profile(loaded[index].material_name);
        if (index == 0)
            selection.filament = matched;
        else
            selection.additional_filaments.push_back(matched);
        const std::uint32_t extruder =
            std::min<std::uint32_t>(static_cast<std::uint32_t>(index + 1), extruder_count);
        selection.filament_map.push_back(extruder);

        std::string color = loaded[index].material_color;
        if (!color.empty() && color.front() != '#')
            color.insert(color.begin(), '#');
        const bool valid_color = color.size() == 7 && color.front() == '#' &&
                                 std::all_of(color.begin() + 1, color.end(),
                                             [](unsigned char c) { return std::isxdigit(c) != 0; });
        if (valid_color)
            selection.filament_overrides[index]["filament_colour"] = upper_copy(color);
    }
    const bool any_override = std::any_of(selection.filament_overrides.begin(), selection.filament_overrides.end(),
                                          [](const PrintOverrides& map) { return !map.empty(); });
    if (!any_override)
        selection.filament_overrides.clear();

    m_project_settings.commit(selection);
    if (m_persist_profile)
        m_persist_profile(selection);
    rebuild_flashforge_mappings();
    show_status(true, "Synced filaments to Prepare",
                "Loaded " + std::to_string(loaded.size()) + " filament" + (loaded.size() == 1 ? "" : "s") +
                    " from the Flashforge IFS into " + selection.printer + ".");
}

void DevicePanel::rebuild_flashforge_mappings()
{
    m_flashforge_mapping_combos.clear();
    m_flashforge_combo_slots.clear();
    if (!m_flashforge_mapping_host)
        return;
    m_flashforge_mapping_host->clear();
    if (!m_flashforge_prepared || !m_flashforge_supports_material_station ||
        !m_flashforge_ifs || !m_flashforge_ifs->isChecked()) {
        m_flashforge_mapping_host->setHidden(true);
        return;
    }
    if (m_flashforge_filaments.empty()) {
        add_text(*m_flashforge_mapping_host,
                 "No project filament profiles are selected. Complete printer setup before printing with IFS.",
                 "muted-copy");
        return;
    }
    if (m_flashforge_assignments.size() != m_flashforge_filaments.size())
        m_flashforge_assignments = auto_assign_flashforge_slots(m_flashforge_filaments, m_flashforge_slots);

    for (std::size_t index = 0; index < m_flashforge_filaments.size(); ++index) {
        const FlashforgeFilamentInfo& filament = m_flashforge_filaments[index];
        auto* row = add_container(*m_flashforge_mapping_host, "device-flashforge-mapping-row");
        const std::string label = "Filament " + std::to_string(filament.tool_id + 1) + ": " + filament.type +
                                  (filament.label.empty() ? std::string{} : " / " + filament.label);
        add_text(*row, label, "override-label");
        auto* combo = row->addNew<Wt::WComboBox>();
        combo->addStyleClass("profile-combo device-flashforge-slot-combo");
        combo->addItem("Not assigned");
        std::vector<int> slot_ids{0};
        int selected = 0;
        for (const FlashforgeSlotInfo& slot : m_flashforge_slots) {
            if (!slot.has_filament || !flashforge_slot_matches_filament(slot, filament))
                continue;
            const std::string color = slot.material_color.empty() ? std::string{} : " / " + slot.material_color;
            combo->addItem("IFS slot " + std::to_string(slot.slot_id) + ": " + slot.material_name + color);
            slot_ids.push_back(slot.slot_id);
            if (index < m_flashforge_assignments.size() && m_flashforge_assignments[index] == slot.slot_id)
                selected = static_cast<int>(slot_ids.size()) - 1;
        }
        combo->setCurrentIndex(selected);
        const std::size_t row_index = m_flashforge_mapping_combos.size();
        m_flashforge_mapping_combos.push_back(combo);
        m_flashforge_combo_slots.push_back(std::move(slot_ids));
        combo->changed().connect([this, combo, row_index]() {
            if (row_index >= m_flashforge_combo_slots.size() ||
                row_index >= m_flashforge_assignments.size())
                return;
            const int selected_index = combo->currentIndex();
            const auto& ids = m_flashforge_combo_slots[row_index];
            if (selected_index >= 0 && static_cast<std::size_t>(selected_index) < ids.size())
                m_flashforge_assignments[row_index] = ids[static_cast<std::size_t>(selected_index)];
            else
                m_flashforge_assignments[row_index] = 0;
        });
    }
    m_flashforge_mapping_host->setHidden(false);
}

FlashforgeUploadOptions DevicePanel::flashforge_upload_options() const
{
    FlashforgeUploadOptions options;
    options.leveling_before_print = m_flashforge_leveling && m_flashforge_leveling->isChecked();
    options.time_lapse_video = m_flashforge_timelapse && m_flashforge_timelapse->isChecked();
    options.use_material_station = m_flashforge_prepared && m_flashforge_ifs && m_flashforge_ifs->isChecked() &&
                                   m_flashforge_supports_material_station && !m_flashforge_manual_filament_change;
    options.flow_calibration = m_flashforge_prepared && m_flashforge_flow_calibration_supported &&
                               m_flashforge_flow && m_flashforge_flow->isChecked();
    options.slot_mapping = options.use_material_station ? m_flashforge_assignments
        : std::vector<int>(m_flashforge_filaments.size(), 0);
    return options;
}

void DevicePanel::refresh_status()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (connection.endpoint.empty())
        return;
    if (connection.host == PrinterHostType::flashforge) {
        refresh_flashforge_status();
        return;
    }
    if (!printer_host_has_status_monitoring(connection)) {
        show_status(m_ready, "Live monitoring unavailable",
                    std::string(printer_host_name(connection.host)) +
                        " connection tests and uploads use OrcaSlicer's upstream print host client; live status is not yet available in the web panel.");
        return;
    }
    if (connection.host == PrinterHostType::octoprint)
        request("/api/printer", connection, Request::refresh_status);
    else
        request("/printer/objects/query?print_stats&virtual_sdcard&extruder&heater_bed&fan", connection,
                Request::refresh_status);
}

void DevicePanel::use_uploaded_gcode()
{
    if (!m_gcode_file)
        return;
    const std::string filename = gcode_filename(m_gcode_file->clientFileName().toUTF8());
    const std::filesystem::path spool = m_gcode_file->spoolFileName();
    std::error_code error;
    const auto spool_size = std::filesystem::file_size(spool, error);
    if (error || spool_size == 0 || spool_size > 64ULL * 1024ULL * 1024ULL) {
        show_status(false, "G-code file cannot be used", "Choose a non-empty file no larger than 64 MiB.");
        return;
    }
    error.clear();
    std::filesystem::create_directories(m_store.root(), error);
    if (error) {
        show_status(false, "G-code could not be stored", "The session storage directory is unavailable.");
        return;
    }
    const auto stored = m_store.root() / ("printer-" + std::to_string(m_upload_sequence++) + ".gcode");
    std::filesystem::copy_file(spool, stored, std::filesystem::copy_options::overwrite_existing, error);
    if (error) {
        show_status(false, "G-code could not be stored", "The uploaded file could not be copied into this session.");
        return;
    }
    std::error_code size_error;
    const auto size = std::filesystem::file_size(stored, size_error);
    if (size_error || size == 0) {
        show_status(false, "G-code file is invalid", "The selected file is empty or unreadable.");
        return;
    }
    m_output.set({stored, filename, size});
    m_output_label->setText(filename + " / " + format_file_size(size));
    show_status(m_ready, "G-code selected", filename + " is ready to send.");
    update_print_actions();
}

void DevicePanel::upload_gcode()
{
    if (!m_ready || m_request != Request::none)
        return;
    const PrintableOutput output = m_output.snapshot();
    if (!output.valid()) {
        show_status(m_ready, "No G-code selected", "Complete a slice or choose a G-code file first.");
        return;
    }
    constexpr std::uint64_t max_upload = 64ULL * 1024ULL * 1024ULL;
    if (output.bytes > max_upload) {
        show_status(m_ready, "G-code is too large for browser upload", "The current limit is 64 MiB.");
        return;
    }
    const PrinterConnection connection = m_settings.snapshot();
    const bool flashforge_local = connection.host == PrinterHostType::flashforge &&
                                  !connection.serial_number.empty() && !connection.api_key.empty();
    FlashforgeUploadOptions flashforge_options;
    FlashforgePrepareResult flashforge_prepared;
    if (flashforge_local) {
        if (!m_flashforge_prepared || m_flashforge_profile_revision != m_project_settings.revision()) {
            prepare_flashforge_upload(true);
            return;
        }
        flashforge_prepared.ok = true;
        flashforge_prepared.supports_material_station = m_flashforge_supports_material_station;
        flashforge_prepared.flow_calibration_supported = m_flashforge_flow_calibration_supported;
        flashforge_prepared.manual_filament_change = m_flashforge_manual_filament_change;
        flashforge_prepared.slots = m_flashforge_slots;
        flashforge_prepared.filaments = m_flashforge_filaments;
        flashforge_options = flashforge_upload_options();
        if (const auto validation_error = validate_flashforge_upload(flashforge_options, flashforge_prepared)) {
            show_status(false, "Flashforge material mapping required", *validation_error);
            return;
        }
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(output.path, error) || error) {
        show_status(m_ready, "G-code could not be read", "Open the file again or create a new slice.");
        return;
    }
    std::filesystem::create_directories(m_store.root(), error);
    if (error) {
        show_status(false, "G-code could not be staged", "The session storage directory is unavailable.");
        return;
    }
    const auto staged = m_store.root() / ("print-upload-" + std::to_string(m_upload_sequence++) + ".gcode");
    std::filesystem::copy_file(output.path, staged, std::filesystem::copy_options::overwrite_existing, error);
    if (error) {
        show_status(false, "G-code could not be staged", "The selected G-code could not be copied for upload.");
        return;
    }

    m_request = Request::upload_gcode;
    m_request_host = connection.host;
    set_busy(true);
    const std::string host_name = printer_host_name(connection.host);
    show_status(m_ready, "Uploading G-code", output.filename + " is being sent through OrcaSlicer's " +
                                             host_name + " print host client.");
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    auto last_bucket = std::make_shared<std::atomic<int>>(-1);
    m_updates.acquire();
    PrinterHostRequest host_request{connection.host, connection.endpoint, connection.api_key,
                                    connection.serial_number};
    if (flashforge_local)
        host_request.extended_info = make_flashforge_extended_info(flashforge_options, flashforge_prepared);
    const bool started = m_printer_job.start_upload(
        host_request, staged, output.filename,
        [this, alive, session_id, last_bucket, host_name](
            std::size_t sent, std::size_t total) {
            if (total == 0 || total == static_cast<std::size_t>(-1))
                return;
            const int percent = static_cast<int>(std::clamp<std::size_t>(sent * 100 / total, 0, 99));
            const int bucket = percent / 10;
            int previous = last_bucket->load(std::memory_order_relaxed);
            while (bucket > previous) {
                if (last_bucket->compare_exchange_weak(previous, bucket, std::memory_order_acq_rel))
                    break;
            }
            if (bucket <= previous)
                return;
            post_to_session(session_id, alive, [this, percent, host_name]() {
                if (m_request == Request::upload_gcode) {
                    show_status(m_ready, "Uploading G-code",
                                std::to_string(percent) + "% sent to " + host_name + " through OrcaSlicer.");
                }
            });
        },
        [this, alive, session_id, updates, staged](PrinterHostResult result) {
            post_to_session(session_id, alive,
                            [this, result = std::move(result), staged]() mutable {
                                std::error_code cleanup_error;
                                std::filesystem::remove(staged, cleanup_error);
                                finish_upload_gcode(std::move(result));
                            },
                            [updates]() { updates->release(); });
        });
    if (!started) {
        std::filesystem::remove(staged, error);
        m_request = Request::none;
        set_busy(false);
        m_updates.release();
        show_status(false, "Printer backend unavailable",
                    "The native print host client is unavailable in this web build.");
    }
}

void DevicePanel::finish_upload_gcode(PrinterHostResult result)
{
    m_request = Request::none;
    if (result.ok) {
        const bool starts_print = printer_host_starts_print(m_settings.snapshot().host);
        m_print_state = starts_print ? "printing" : std::string{};
        show_status(true, starts_print ? "Print started" : "G-code uploaded", result.message);
    } else {
        show_status(false, "G-code upload failed", result.message);
    }
    set_busy(false);
}

void DevicePanel::pause_print()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none ||
        !printer_host_has_direct_job_control(connection))
        return;
    if (connection.host == PrinterHostType::flashforge) {
        start_flashforge_job_action(Request::pause_print, "pause", "Pausing Flashforge print");
        return;
    }
    Wt::Http::Message request;
    if (!connection.api_key.empty())
        request.setHeader("X-Api-Key", connection.api_key);
    request.setHeader("Content-Type", "application/json");
    request.addBodyText(connection.host == PrinterHostType::octoprint
                            ? "{\"command\":\"pause\",\"action\":\"pause\"}"
                            : "{}");
    m_request = Request::pause_print;
    m_request_host = connection.host;
    set_busy(true);
    show_status(true, "Pausing print", connection.host == PrinterHostType::octoprint ? "Waiting for OctoPrint."
                                                                                      : "Waiting for Moonraker.");
    m_updates.acquire();
    if (!m_client.post(connection.endpoint + (connection.host == PrinterHostType::octoprint
                                                  ? "/api/job"
                                                  : "/printer/print/pause"),
                       request)) {
        m_request = Request::none;
        set_busy(false);
        m_updates.release();
        show_status(false, "Pause could not start", "Check the printer connection.");
    }
}

void DevicePanel::cancel_print()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none ||
        !printer_host_has_direct_job_control(connection))
        return;
    if (connection.host == PrinterHostType::flashforge) {
        start_flashforge_job_action(Request::cancel_print, "cancel", "Canceling Flashforge print");
        return;
    }
    Wt::Http::Message request;
    if (!connection.api_key.empty())
        request.setHeader("X-Api-Key", connection.api_key);
    request.setHeader("Content-Type", "application/json");
    request.addBodyText(connection.host == PrinterHostType::octoprint
                            ? "{\"command\":\"cancel\"}"
                            : "{}");
    m_request = Request::cancel_print;
    m_request_host = connection.host;
    set_busy(true);
    show_status(true, "Canceling print", connection.host == PrinterHostType::octoprint
                                             ? "Waiting for OctoPrint."
                                             : "Waiting for Moonraker.");
    m_updates.acquire();
    if (!m_client.post(connection.endpoint + (connection.host == PrinterHostType::octoprint
                                                  ? "/api/job"
                                                  : "/printer/print/cancel"),
                       request)) {
        m_request = Request::none;
        set_busy(false);
        m_updates.release();
        show_status(false, "Cancel could not start", "Check the printer connection.");
    }
}

void DevicePanel::resume_print()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none ||
        !printer_host_has_direct_job_control(connection))
        return;
    if (connection.host == PrinterHostType::flashforge) {
        start_flashforge_job_action(Request::resume_print, "resume", "Resuming Flashforge print");
        return;
    }
    Wt::Http::Message request;
    if (!connection.api_key.empty())
        request.setHeader("X-Api-Key", connection.api_key);
    request.setHeader("Content-Type", "application/json");
    request.addBodyText(connection.host == PrinterHostType::octoprint
                            ? "{\"command\":\"pause\",\"action\":\"resume\"}"
                            : "{}");
    m_request = Request::resume_print;
    m_request_host = connection.host;
    set_busy(true);
    show_status(true, "Resuming print", connection.host == PrinterHostType::octoprint ? "Waiting for OctoPrint."
                                                                                       : "Waiting for Moonraker.");
    m_updates.acquire();
    if (!m_client.post(connection.endpoint + (connection.host == PrinterHostType::octoprint
                                                  ? "/api/job"
                                                  : "/printer/print/resume"),
                       request)) {
        m_request = Request::none;
        set_busy(false);
        m_updates.release();
        show_status(false, "Resume could not start", "Check the printer connection.");
    }
}

void DevicePanel::set_temperatures()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    int nozzle = 0;
    int bed = 0;
    if (!parse_whole_number(m_nozzle_target->text().toUTF8(), 0, 500, nozzle) ||
        !parse_whole_number(m_bed_target->text().toUTF8(), 0, 200, bed)) {
        show_status(m_ready, "Temperature target is invalid",
                    "Use whole-number nozzle and bed temperatures within the supported range.");
        return;
    }
    if (connection.host == PrinterHostType::flashforge) {
        m_request = Request::set_temperatures;
        m_request_host = PrinterHostType::flashforge;
        set_busy(true);
        show_status(true, "Setting Flashforge temperatures",
                    "Sending target temperatures through the server-side local API client.");
        const std::string session_id = Wt::WApplication::instance()->sessionId();
        const auto alive = m_alive;
        auto* updates = &m_updates;
        m_updates.acquire();
        const bool started = m_flashforge_control_job.start_temperatures(
            {connection.host, connection.endpoint, connection.api_key, connection.serial_number},
            nozzle, bed,
            [this, alive, session_id, updates](FlashforgeOperationResult result) {
                post_to_session(session_id, alive,
                                [this, result = std::move(result)]() mutable {
                                    finish_flashforge_operation(std::move(result));
                                },
                                [updates]() { updates->release(); });
            });
        if (!started) {
            m_request = Request::none;
            m_updates.release();
            set_busy(false);
            show_status(false, "Temperature request could not start", "Another printer backend request is running.");
        }
        return;
    }
    const std::string script = "M104 S" + std::to_string(nozzle) + "\\nM140 S" + std::to_string(bed);
    send_gcode_script(script, Request::set_temperatures, "Setting temperatures");
}

void DevicePanel::set_fan()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    int percentage = 0;
    if (!parse_whole_number(m_fan_target->text().toUTF8(), 0, 100, percentage)) {
        show_status(m_ready, "Fan target is invalid", "Use a whole-number fan speed from 0 to 100%.");
        return;
    }
    if (connection.host == PrinterHostType::flashforge) {
        m_request = Request::set_fan;
        m_request_host = PrinterHostType::flashforge;
        set_busy(true);
        show_status(true, "Setting Flashforge fan speed",
                    "Sending the part-cooling fan target through the server-side local API client.");
        const std::string session_id = Wt::WApplication::instance()->sessionId();
        const auto alive = m_alive;
        auto* updates = &m_updates;
        m_updates.acquire();
        const bool started = m_flashforge_control_job.start_fan(
            {connection.host, connection.endpoint, connection.api_key, connection.serial_number},
            percentage,
            [this, alive, session_id, updates](FlashforgeOperationResult result) {
                post_to_session(session_id, alive,
                                [this, result = std::move(result)]() mutable {
                                    finish_flashforge_operation(std::move(result));
                                },
                                [updates]() { updates->release(); });
            });
        if (!started) {
            m_request = Request::none;
            m_updates.release();
            set_busy(false);
            show_status(false, "Fan request could not start", "Another printer backend request is running.");
        }
        return;
    }
    const int pwm = (percentage * 255 + 50) / 100;
    const std::string script = percentage == 0 ? "M107" : "M106 S" + std::to_string(pwm);
    send_gcode_script(script, Request::set_fan, "Setting part fan");
}

void DevicePanel::send_gcode_script(const std::string& script, Request operation, const char* status_title)
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    Wt::Json::Object payload;
    payload["script"] = Wt::Json::Value(Wt::WString(script));
    Wt::Http::Message request;
    if (!connection.api_key.empty())
        request.setHeader("X-Api-Key", connection.api_key);
    request.setHeader("Content-Type", "application/json");
    request.addBodyText(Wt::Json::serialize(payload, 0));
    m_request = operation;
    m_request_host = connection.host;
    set_busy(true);
    show_status(true, status_title, "Waiting for Moonraker.");
    m_updates.acquire();
    if (!m_client.post(connection.endpoint + "/printer/gcode/script", request)) {
        m_request = Request::none;
        set_busy(false);
        m_updates.release();
        show_status(false, "G-code command could not start", "Check the printer connection.");
    }
}

void DevicePanel::run_console_command()
{
    const std::string command = m_console_command->text().toUTF8();
    if (command.empty() || command.size() > 1024 || command.find('\n') != std::string::npos ||
        command.find('\r') != std::string::npos) {
        show_status(m_ready, "Console command is invalid",
                    "Enter a non-empty single-line command no longer than 1024 characters.");
        return;
    }
    m_pending_console_command = command;
    m_console_status->setText("Sending " + command);
    send_gcode_script(command, Request::run_gcode, "Running console command");
    if (m_request != Request::run_gcode) {
        m_pending_console_command.clear();
        m_console_status->setText("The console command was not sent.");
    }
}

void DevicePanel::confirm_emergency_stop()
{
    if (!m_ready || m_request != Request::none)
        return;
    auto message = addChild(std::make_unique<Wt::WMessageBox>(
        "Emergency stop", "Stop the printer immediately?", Wt::Icon::Warning,
        Wt::StandardButton::Yes | Wt::StandardButton::No));
    message->setModal(true);
    message->buttonClicked().connect([this, message]() {
        const bool confirmed = message->buttonResult() == Wt::StandardButton::Yes;
        message->accept();
        removeChild(message);
        if (confirmed)
            emergency_stop();
    });
    message->show();
}

void DevicePanel::emergency_stop()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    Wt::Http::Message request;
    if (!connection.api_key.empty())
        request.setHeader("X-Api-Key", connection.api_key);
    request.setHeader("Content-Type", "application/json");
    request.addBodyText("{}");
    m_request = Request::emergency_stop;
    m_request_host = connection.host;
    set_busy(true);
    show_status(true, "Emergency stop requested", "Waiting for Moonraker.");
    m_updates.acquire();
    if (!m_client.post(connection.endpoint + "/printer/emergency_stop", request)) {
        m_request = Request::none;
        set_busy(false);
        m_updates.release();
        show_status(false, "Emergency stop could not start", "Check the printer connection.");
    }
}

void DevicePanel::refresh_queue()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    request("/server/job/queue", connection, Request::queue_status);
}

void DevicePanel::start_queue()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    Wt::Http::Message request;
    if (!connection.api_key.empty())
        request.setHeader("X-Api-Key", connection.api_key);
    request.setHeader("Content-Type", "application/json");
    request.addBodyText("{}");
    m_request = Request::start_queue;
    m_request_host = connection.host;
    set_busy(true);
    show_status(true, "Starting queued job", "Waiting for Moonraker.");
    m_updates.acquire();
    if (!m_client.post(connection.endpoint + "/server/job/queue/start", request)) {
        m_request = Request::none;
        set_busy(false);
        m_updates.release();
        show_status(false, "Queue start could not begin", "Check the printer connection.");
    }
}

void DevicePanel::remove_queue()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    const int index = m_queue_combo->currentIndex();
    if (index < 0 || static_cast<std::size_t>(index) >= m_queue_ids.size()) {
        show_status(m_ready, "No queued job selected", "Refresh the queue and select a job to remove.");
        return;
    }
    Wt::Http::Message request;
    if (!connection.api_key.empty())
        request.setHeader("X-Api-Key", connection.api_key);
    m_request = Request::remove_queue;
    m_request_host = connection.host;
    set_busy(true);
    show_status(true, "Removing queued job", "Waiting for Moonraker.");
    m_updates.acquire();
    if (!m_client.deleteRequest(connection.endpoint + "/server/job/queue/" + std::to_string(m_queue_ids[index]), request)) {
        m_request = Request::none;
        set_busy(false);
        m_updates.release();
        show_status(false, "Queue removal could not begin", "Check the printer connection.");
    }
}

void DevicePanel::refresh_history()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    request("/server/history/list?limit=10", connection, Request::history_status);
}

void DevicePanel::discover_webcam()
{
    const PrinterConnection connection = m_settings.snapshot();
    if (!m_ready || connection.endpoint.empty() || m_request != Request::none)
        return;
    request("/server/webcams/list", connection, Request::webcam_discovery);
}

void DevicePanel::refresh_webcam(bool manual)
{
    const PrinterConnection connection = m_settings.snapshot();
    if (connection.host != PrinterHostType::moonraker || !m_ready || connection.endpoint.empty() ||
        m_webcam_snapshot_url.empty() || m_request != Request::none) {
        if (manual)
            show_status(m_ready, "No webcam available",
                        connection.host == PrinterHostType::moonraker
                            ? "Discover a Moonraker webcam first."
                            : "Webcam discovery is currently available for Moonraker printers.");
        return;
    }
    m_request = Request::webcam_snapshot;
    m_request_host = connection.host;
    m_webcam_silent = !manual;
    if (manual) {
        set_busy(true);
        show_status(true, "Loading webcam image", "Waiting for Moonraker.");
    }
    std::vector<Wt::Http::Message::Header> headers;
    if (!connection.api_key.empty())
        headers.emplace_back("X-Api-Key", connection.api_key);
    m_updates.acquire();
    if (!m_client.get(m_webcam_snapshot_url, headers)) {
        m_request = Request::none;
        m_webcam_silent = false;
        if (manual)
            set_busy(false);
        m_updates.release();
        if (manual)
            show_status(false, "Webcam request could not start", "Check the configured snapshot URL.");
    }
}

void DevicePanel::request(const std::string& path, const PrinterConnection& connection, Request operation)
{
    if (m_request != Request::none)
        return;
    m_request = operation;
    m_request_host = connection.host;
    set_busy(true);
    show_status(false, operation == Request::test_connection ? "Testing connection" : "Refreshing status",
                std::string("Waiting for ") + printer_host_name(connection.host) + ".");

    std::vector<Wt::Http::Message::Header> headers;
    if (!connection.api_key.empty())
        headers.emplace_back("X-Api-Key", connection.api_key);
    m_updates.acquire();
    if (!m_client.get(connection.endpoint + path, headers)) {
        m_updates.release();
        m_request = Request::none;
        set_busy(false);
        show_status(false, "Connection could not start", "Check the server address and try again.");
    }
}

void DevicePanel::response(const Wt::AsioWrapper::error_code& error, const Wt::Http::Message& message)
{
    const Request operation = m_request;
    const PrinterHostType response_host = m_request_host;
    const bool octoprint = response_host == PrinterHostType::octoprint;
    m_request = Request::none;
    const auto finish = [this]() {
        Wt::WApplication::instance()->triggerUpdate();
        m_updates.release();
    };

    if (error) {
        m_ready = false;
        m_print_state.clear();
        PrinterConnection connection = m_settings.snapshot();
        connection.ready = false;
        m_settings.set(connection);
        show_status(false, "Connection failed", error.message());
        reset_monitor();
        set_busy(false);
        finish();
        return;
    }
    if (message.status() < 200 || message.status() >= 300) {
        if (octoprint && operation == Request::refresh_status && message.status() == 409) {
            m_print_state = "offline";
            reset_monitor();
            show_status(true, "Printer not operational", "OctoPrint is connected, but the printer state is unavailable.");
        } else {
            show_status(false, octoprint ? "OctoPrint rejected the request" : "Moonraker rejected the request",
                        "HTTP status " + std::to_string(message.status()) + ".");
        }
        set_busy(false);
        finish();
        return;
    }

    if (operation == Request::webcam_snapshot) {
        const bool silent = m_webcam_silent;
        m_webcam_silent = false;
        const auto body = message.body();
        std::vector<unsigned char> bytes(body.begin(), body.end());
        const std::string* content_type = message.getHeader("Content-Type");
        m_webcam_resource = std::make_shared<Wt::WMemoryResource>(
            content_type && !content_type->empty() ? *content_type : "image/jpeg", bytes);
        m_webcam_host->clear();
        auto* image = m_webcam_host->addNew<Wt::WImage>(Wt::WLink(m_webcam_resource), "Printer webcam snapshot");
        image->addStyleClass("webcam-image");
        if (!silent) {
            show_status(true, "Webcam updated", "Snapshot loaded through the authenticated connection.");
            set_busy(false);
        }
        finish();
        return;
    }

    if (octoprint && (operation == Request::pause_print || operation == Request::resume_print ||
                      operation == Request::cancel_print)) {
        const std::string title = operation == Request::pause_print ? "Pause requested"
                                  : operation == Request::resume_print ? "Resume requested"
                                                                       : "Cancel requested";
        if (operation == Request::pause_print)
            m_print_state = "paused";
        else if (operation == Request::resume_print)
            m_print_state = "printing";
        else
            m_print_state = "operational";
        show_status(true, title, "OctoPrint accepted the command.");
        set_busy(false);
        finish();
        return;
    }

    try {
        Wt::Json::Object root;
        Wt::Json::parse(message.body(), root);
        if (octoprint && operation == Request::upload_gcode) {
            const bool started = root.contains("done") && static_cast<bool>(root.get("done"));
            m_print_state = started ? "printing" : "operational";
            show_status(true, started ? "Print started" : "G-code uploaded",
                        started ? "OctoPrint accepted and started the G-code."
                                : "The file is ready on the OctoPrint server.");
            set_busy(false);
            finish();
            return;
        }
        if (octoprint && operation == Request::test_connection) {
            std::string server;
            if (root.contains("server") && !root.get("server").isNull())
                server = root.get("server").toString().orIfNull("");
            if (server.empty() && root.contains("text") && !root.get("text").isNull())
                server = root.get("text").toString().orIfNull("");
            m_ready = true;
            m_print_state.clear();
            PrinterConnection connection = m_settings.snapshot();
            connection.ready = true;
            m_settings.set(connection);
            show_status(true, "Printer ready", server.empty() ? "Connected to OctoPrint."
                                                               : "Connected to " + server + ".");
            reset_monitor();
            set_busy(false);
            finish();
            return;
        }
        if (octoprint && operation == Request::refresh_status) {
            const auto number = [](const Wt::Json::Object& object, const char* key) {
                return object.contains(key) && !object.get(key).isNull() ? static_cast<double>(object.get(key)) : 0.0;
            };
            std::string state_text = "Unknown";
            if (root.contains("state")) {
                const Wt::Json::Object& state = root.get("state");
                if (state.contains("text") && !state.get("text").isNull())
                    state_text = state.get("text").toString().orIfNull("Unknown");
            }
            if (root.contains("temperature")) {
                const Wt::Json::Object& temperature = root.get("temperature");
                if (temperature.contains("tool0")) {
                    const Wt::Json::Object& tool = temperature.get("tool0");
                    m_nozzle_temperature->setText(format_number(number(tool, "actual")) + " / " +
                                                  format_number(number(tool, "target")) + " C");
                }
                if (temperature.contains("bed")) {
                    const Wt::Json::Object& bed = temperature.get("bed");
                    m_bed_temperature->setText(format_number(number(bed, "actual")) + " / " +
                                               format_number(number(bed, "target")) + " C");
                }
            }
            m_fan_speed->setText("--");
            m_job_time->setText("--");
            m_job_progress->setText("--");
            const std::string lower = [&]() {
                std::string value = state_text;
                std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
                    return static_cast<char>(std::tolower(c));
                });
                return value;
            }();
            if (lower == "printing" || lower == "pausing" || lower == "resuming" || lower == "cancelling")
                m_print_state = "printing";
            else if (lower == "paused")
                m_print_state = "paused";
            else
                m_print_state = "operational";
            m_last_updated->setText("Last updated " + current_utc_time() + " UTC");
            show_status(true, "Printer status", "OctoPrint state: " + state_text + ".");
            set_busy(false);
            finish();
            return;
        }
        if (operation == Request::upload_gcode) {
            const bool started = root.contains("print_started") && static_cast<bool>(root.get("print_started"));
            const bool queued = root.contains("print_queued") && static_cast<bool>(root.get("print_queued"));
            std::string path;
            if (root.contains("item")) {
                const Wt::Json::Object& item = root.get("item");
                if (item.contains("path") && !item.get("path").isNull())
                    path = item.get("path").toString().orIfNull("");
            }
            if (started) {
                m_print_state = "printing";
                show_status(true, "Print started", path.empty() ? "Moonraker accepted the G-code." : path);
            } else if (queued)
                show_status(true, "Print queued", path.empty() ? "Moonraker queued the G-code." : path);
            else
                show_status(true, "G-code uploaded", path.empty() ? "The file is ready on the printer." : path);
            set_busy(false);
            finish();
            return;
        }
        if (operation == Request::pause_print || operation == Request::resume_print ||
            operation == Request::cancel_print || operation == Request::set_temperatures ||
            operation == Request::set_fan || operation == Request::home_axes ||
            operation == Request::disable_motors || operation == Request::run_gcode ||
            operation == Request::emergency_stop ||
            operation == Request::start_queue || operation == Request::remove_queue) {
            const std::string title = operation == Request::pause_print ? "Pause requested"
                                      : operation == Request::resume_print ? "Resume requested"
                                      : operation == Request::cancel_print ? "Cancel requested"
                                      : operation == Request::set_temperatures ? "Temperature target sent"
                                      : operation == Request::set_fan ? "Fan target sent"
                                      : operation == Request::home_axes ? "Homing command sent"
                                      : operation == Request::disable_motors ? "Motors disabled"
                                      : operation == Request::run_gcode ? "G-code command sent"
                                      : operation == Request::emergency_stop ? "Emergency stop requested"
                                      : operation == Request::start_queue ? "Queue start requested"
                                                                          : "Queued job removed";
            if (operation == Request::pause_print)
                m_print_state = "paused";
            else if (operation == Request::resume_print)
                m_print_state = "printing";
            else if (operation == Request::cancel_print)
                m_print_state = "complete";
            else if (operation == Request::start_queue)
                m_print_state.clear();
            std::string detail = "Moonraker accepted the command.";
            if (operation == Request::run_gcode)
                detail = "Accepted: " + m_pending_console_command;
            show_status(true, title, detail);
            if (operation == Request::run_gcode) {
                m_console_status->setText(detail);
                m_pending_console_command.clear();
                m_console_command->setText("");
            }
            set_busy(false);
            finish();
            return;
        }

        const Wt::Json::Object& result = root.get("result");
        if (operation == Request::webcam_discovery) {
            const Wt::Json::Array& webcams = result.get("webcams");
            m_webcam_options.clear();
            m_webcam_combo->clear();
            for (const Wt::Json::Value& value : webcams) {
                const Wt::Json::Object& webcam = value;
                const std::string name = webcam.get("name").toString().orIfNull("Printer webcam");
                const std::string snapshot = webcam.get("snapshot_url").toString().orIfNull("");
                if (snapshot.empty())
                    continue;
                m_webcam_options.emplace_back(name,
                    resolve_endpoint_url(m_settings.snapshot().endpoint, snapshot));
            }
            if (m_webcam_options.empty()) {
                m_webcam_snapshot_url.clear();
                m_webcam_combo->addItem("No webcam discovered");
                m_webcam_host->clear();
                add_text(*m_webcam_host, "No webcam configured in Moonraker", "muted-copy");
                show_status(m_ready, "No webcam configured", "Add a webcam to Moonraker, then discover it again.");
            } else {
                for (const auto& [name, url] : m_webcam_options)
                    m_webcam_combo->addItem(name);
                m_webcam_combo->setCurrentIndex(0);
                m_webcam_snapshot_url = m_webcam_options.front().second;
                m_webcam_host->clear();
                add_text(*m_webcam_host, m_webcam_options.front().first +
                                              " is selected. Refresh the image to load a snapshot.",
                         "muted-copy");
                show_status(m_ready, m_webcam_options.size() == 1 ? "Webcam found" : "Webcams found",
                            m_webcam_options.size() == 1 ? "1 camera available."
                                                         : std::to_string(m_webcam_options.size()) + " cameras available.");
            }
            set_busy(false);
            finish();
            return;
        }
        if (operation == Request::history_status) {
            const Wt::Json::Array& jobs = result.get("jobs");
            m_history_list->clear();
            if (jobs.empty()) {
                add_text(*m_history_list, "No completed jobs", "empty-state-title");
            } else {
                for (const Wt::Json::Value& value : jobs) {
                    const Wt::Json::Object& job = value;
                    auto* row = add_container(*m_history_list, "history-row");
                    add_text(*row, job.get("filename").toString().orIfNull("unknown file"), "model-name");
                    add_text(*row, job.get("status").toString().orIfNull("unknown"), "history-state");
                }
            }
            set_busy(false);
            finish();
            return;
        }
        if (operation == Request::queue_status) {
            const Wt::Json::Array& jobs = result.get("queued_jobs");
            m_queue_ids.clear();
            m_queue_combo->clear();
            for (const Wt::Json::Value& value : jobs) {
                const Wt::Json::Object& job = value;
                const int id = job.get("job_id");
                const std::string filename = job.get("filename").toString().orIfNull("queued-job");
                const std::string state = job.get("status").toString().orIfNull("waiting");
                m_queue_ids.push_back(id);
                m_queue_combo->addItem(filename + " (#" + std::to_string(id) + ") / " + state);
            }
            if (jobs.empty()) {
                m_queue_combo->addItem("No queued jobs");
                m_queue_label->setText("The printer queue is empty.");
            } else {
                m_queue_combo->setCurrentIndex(0);
                m_queue_label->setText(jobs.size() == 1 ? "1 queued job."
                                                         : std::to_string(jobs.size()) + " queued jobs.");
            }
            set_busy(false);
            finish();
            return;
        }
        if (operation == Request::test_connection) {
            const bool klippy_connected = result.get("klippy_connected");
            const std::string state = result.get("klippy_state").toString().orIfNull("unknown");
            m_ready = klippy_connected && state == "ready";
            m_print_state.clear();
            PrinterConnection connection = m_settings.snapshot();
            connection.ready = m_ready;
            m_settings.set(connection);
            if (klippy_connected && state == "ready") {
                show_status(true, "Printer ready", "Moonraker connected and Klipper is ready.");
            } else {
                show_status(false, "Moonraker connected", "Klipper state: " + state + ".");
            }
            reset_monitor();
            set_busy(false);
            finish();
            return;
        }

        const Wt::Json::Object& status = result.get("status");
        const Wt::Json::Object& print_stats = status.get("print_stats");
        const std::string state = print_stats.get("state").toString().orIfNull("unknown");
        m_print_state = state;
        const Wt::Json::Value& filename = print_stats.get("filename");
        std::string detail = "Printer state: " + state + ".";
        const auto number = [](const Wt::Json::Object& object, const char* key, double fallback = 0.0) {
            if (!object.contains(key) || object.get(key).isNull())
                return fallback;
            return static_cast<double>(object.get(key));
        };
        if (status.contains("extruder")) {
            const Wt::Json::Object& extruder = status.get("extruder");
            m_nozzle_temperature->setText(format_number(number(extruder, "temperature")) + " / " +
                                          format_number(number(extruder, "target")) + " C");
        }
        if (status.contains("heater_bed")) {
            const Wt::Json::Object& heater_bed = status.get("heater_bed");
            m_bed_temperature->setText(format_number(number(heater_bed, "temperature")) + " / " +
                                       format_number(number(heater_bed, "target")) + " C");
        }
        if (status.contains("fan")) {
            const Wt::Json::Object& fan = status.get("fan");
            m_fan_speed->setText(format_number(number(fan, "speed") * 100.0) + "%");
        }
        m_job_time->setText(format_duration(number(print_stats, "print_duration")));
        if (status.contains("virtual_sdcard")) {
            const Wt::Json::Object& virtual_sdcard = status.get("virtual_sdcard");
            const double progress = std::clamp(number(virtual_sdcard, "progress") * 100.0, 0.0, 100.0);
            m_job_progress->setText(format_number(progress) + "%");
        }
        m_last_updated->setText("Last updated " + current_utc_time() + " UTC");
        if (!filename.isNull())
            detail += " File: " + static_cast<std::string>(filename);
        show_status(true, "Printer status", detail);
    } catch (const std::exception& exception) {
        show_status(false, octoprint ? "Unexpected OctoPrint response" : "Unexpected Moonraker response",
                    exception.what());
    }
    set_busy(false);
    finish();
}

void DevicePanel::reset_monitor()
{
    if (m_nozzle_temperature)
        m_nozzle_temperature->setText("--");
    if (m_bed_temperature)
        m_bed_temperature->setText("--");
    if (m_fan_speed)
        m_fan_speed->setText("--");
    if (m_job_time)
        m_job_time->setText("--");
    if (m_job_progress)
        m_job_progress->setText("--");
    if (m_last_updated)
        m_last_updated->setText("No status update received.");
}

void DevicePanel::show_status(bool connected, const std::string& title, const std::string& detail)
{
    m_status_dot->removeStyleClass("status-online");
    m_status_dot->removeStyleClass("status-offline");
    m_status_dot->addStyleClass(connected ? "status-online" : "status-offline");
    m_status_dot->setToolTip(connected ? "Online" : "Offline");
    m_status_title->setText(title);
    m_status_detail->setText(detail);
}

void DevicePanel::set_busy(bool busy)
{
    if (busy) {
        if (m_host_combo)
            m_host_combo->disable();
        for (Wt::WPushButton* button : {m_test_button, m_refresh_button, m_use_gcode_button,
                                       m_upload_print_button, m_pause_button, m_resume_button,
                                       m_cancel_button,
                                       m_refresh_queue_button, m_start_queue_button, m_remove_queue_button,
                                       m_refresh_history_button, m_discover_webcam_button, m_refresh_webcam_button,
                                       m_flashforge_refresh_button, m_flashforge_sync_button,
                                       m_flashforge_discover_button}) {
            if (button)
                button->disable();
        }
        for (Wt::WPushButton* button : m_monitor_command_buttons)
            button->disable();
        return;
    }
    update_print_actions();
}

void DevicePanel::update_print_actions()
{
    if (!m_test_button)
        return;
    if (m_host_combo)
        m_host_combo->enable();
    const PrinterConnection connection = m_settings.snapshot();
    const PrinterHostType host_type = connection.host;
    const bool moonraker = host_type == PrinterHostType::moonraker;
    const bool has_status = printer_host_has_status_monitoring(connection);
    const bool has_job_control = printer_host_has_direct_job_control(connection);
    m_test_button->enable();
    m_use_gcode_button->enable();
    if (m_ready && has_status)
        m_refresh_button->enable();
    else
        m_refresh_button->disable();
    if (m_flashforge_discover_button) {
        if (host_type == PrinterHostType::flashforge && m_request == Request::none &&
            !m_flashforge_discovery_job.running())
            m_flashforge_discover_button->enable();
        else
            m_flashforge_discover_button->disable();
    }
    if (m_flashforge_refresh_button) {
        if (m_ready && host_type == PrinterHostType::flashforge &&
            !connection.serial_number.empty() && !connection.api_key.empty())
            m_flashforge_refresh_button->enable();
        else
            m_flashforge_refresh_button->disable();
    }
    if (m_flashforge_sync_button) {
        const bool has_loaded_slot = std::any_of(
            m_flashforge_slots.begin(), m_flashforge_slots.end(),
            [](const FlashforgeSlotInfo& slot) { return slot.has_filament; });
        if (m_ready && host_type == PrinterHostType::flashforge && m_flashforge_prepared && has_loaded_slot)
            m_flashforge_sync_button->enable();
        else
            m_flashforge_sync_button->disable();
    }

    if (m_ready && moonraker)
        m_refresh_queue_button->enable();
    else
        m_refresh_queue_button->disable();
    if (m_ready && moonraker)
        m_refresh_history_button->enable();
    else
        m_refresh_history_button->disable();
    if (m_ready && moonraker)
        m_discover_webcam_button->enable();
    else
        m_discover_webcam_button->disable();
    if (m_ready && moonraker && !m_webcam_snapshot_url.empty())
        m_refresh_webcam_button->enable();
    else
        m_refresh_webcam_button->disable();
    const bool flashforge_local = host_type == PrinterHostType::flashforge &&
                                  !connection.serial_number.empty() && !connection.api_key.empty();
    const bool monitor_actions = m_ready && (moonraker || flashforge_local);
    if (m_set_temperatures_button)
        m_set_temperatures_button->setEnabled(monitor_actions);
    if (m_set_fan_button)
        m_set_fan_button->setEnabled(monitor_actions);
    const bool has_queue = m_ready && moonraker && !m_queue_ids.empty();
    if (has_queue) {
        m_start_queue_button->enable();
        m_remove_queue_button->enable();
    } else {
        m_start_queue_button->disable();
        m_remove_queue_button->disable();
    }

    if (m_ready && m_output.snapshot().valid())
        m_upload_print_button->enable();
    else
        m_upload_print_button->disable();
    const bool printing = m_ready && m_print_state == "printing";
    const bool paused = m_ready && m_print_state == "paused";
    if (printing && has_job_control)
        m_pause_button->enable();
    else
        m_pause_button->disable();
    if (paused && has_job_control)
        m_resume_button->enable();
    else
        m_resume_button->disable();
    if ((printing || paused) && has_job_control)
        m_cancel_button->enable();
    else
        m_cancel_button->disable();
    if (monitor_actions) {
        m_nozzle_target->enable();
        m_bed_target->enable();
        m_fan_target->enable();
    } else {
        m_nozzle_target->disable();
        m_bed_target->disable();
        m_fan_target->disable();
    }
    if (m_ready && moonraker)
        m_console_command->enable();
    else
        m_console_command->disable();
    for (Wt::WPushButton* button : m_monitor_command_buttons) {
        if (button == m_set_temperatures_button || button == m_set_fan_button)
            continue;
        if (m_ready && moonraker)
            button->enable();
        else
            button->disable();
    }
}

PreferencesPanel::PreferencesPanel(PrinterConnectionSettings& settings, WebPreferenceSettings& preferences,
                                   NoticeCallback notify,
                                   std::function<void(const PrinterConnection&, const WebPreferencesState&)> persist,
                                   std::function<void()> show_shortcuts,
                                   std::function<void()> show_wizard)
    : m_settings(settings), m_preferences(preferences), m_notify(std::move(notify)), m_persist(std::move(persist)),
      m_show_shortcuts(std::move(show_shortcuts)), m_show_wizard(std::move(show_wizard))
{
    addStyleClass("workspace workspace-preferences");
    auto* heading = add_container(*this, "workspace-heading");
    add_text(*heading, "Preferences", "workspace-title");
    add_text(*heading, "Configure appearance, viewport behavior, and device monitoring.", "workspace-subtitle");

    auto* card = add_container(*this, "panel-card preferences-card");
    const WebPreferencesState current_preferences = m_preferences.snapshot();
    add_text(*card, "Appearance", "card-title");
    add_text(*card, "Choose the color theme used by the web interface.", "muted-copy");
    add_text(*card, "Color theme", "override-label");
    m_color_theme = card->addNew<Wt::WComboBox>();
    m_color_theme->addStyleClass("profile-combo");
    m_color_theme->addItem("Follow system");
    m_color_theme->addItem("Dark");
    m_color_theme->addItem("Light");
    m_color_theme->setCurrentIndex(static_cast<int>(current_preferences.color_theme));
    add_text(*card, "Language", "override-label");
    m_language = card->addNew<Wt::WComboBox>();
    m_language->addStyleClass("profile-combo preferences-language");
    const std::vector<UiLanguage> languages = available_ui_languages();
    int selected_language = 0;
    for (std::size_t index = 0; index < languages.size(); ++index) {
        m_language->addItem(languages[index].label);
        if (languages[index].code == normalize_ui_language(current_preferences.language))
            selected_language = static_cast<int>(index);
    }
    m_language->setCurrentIndex(selected_language);
    add_text(*card, "Language changes reload the interface after saving.", "muted-copy");
    m_reduce_motion = card->addNew<Wt::WCheckBox>("Reduce interface motion");
    m_reduce_motion->addStyleClass("travel-toggle preferences-toggle");
    m_reduce_motion->setChecked(current_preferences.reduce_motion);
    m_show_viewport_help = card->addNew<Wt::WCheckBox>("Show 3D viewport controls help");
    m_show_viewport_help->addStyleClass("travel-toggle preferences-toggle");
    m_show_viewport_help->setChecked(current_preferences.show_viewport_help);

    add_text(*card, "Device monitoring", "override-section-label");
    add_text(*card, "These settings are stored as browser cookies and apply to this web interface.", "muted-copy");
    const PrinterConnection current = m_settings.snapshot();

    m_status_auto_refresh = card->addNew<Wt::WCheckBox>("Automatically refresh printer status");
    m_status_auto_refresh->addStyleClass("travel-toggle preferences-toggle");
    m_status_auto_refresh->setChecked(current.status_auto_refresh);
    add_text(*card, "Status refresh interval (seconds)", "override-label");
    m_status_interval = card->addNew<Wt::WLineEdit>(std::to_string(current.status_refresh_seconds));
    m_status_interval->addStyleClass("override-input preferences-input");

    m_webcam_auto_refresh = card->addNew<Wt::WCheckBox>("Automatically refresh the selected webcam");
    m_webcam_auto_refresh->addStyleClass("travel-toggle preferences-toggle");
    m_webcam_auto_refresh->setChecked(current.webcam_auto_refresh);
    add_text(*card, "Webcam refresh interval (seconds)", "override-label");
    m_webcam_interval = card->addNew<Wt::WLineEdit>(std::to_string(current.webcam_refresh_seconds));
    m_webcam_interval->addStyleClass("override-input preferences-input");

    add_text(*card, "Keyboard shortcuts", "override-section-label");
    add_text(*card, "Review the native global and model commands supported by the web interface.", "muted-copy");
    auto* shortcuts = card->addNew<Wt::WPushButton>("Show keyboard shortcuts");
    shortcuts->addStyleClass("button button-secondary preferences-shortcuts");
    shortcuts->clicked().connect([this]() {
        if (m_show_shortcuts)
            m_show_shortcuts();
    });

    add_text(*card, "Profile setup", "override-section-label");
    add_text(*card, "Reopen the first-run wizard to choose a printer, process and compatible filament profiles.",
             "muted-copy");
    auto* setup = card->addNew<Wt::WPushButton>("Open setup wizard");
    setup->addStyleClass("button button-secondary preferences-shortcuts");
    setup->clicked().connect([this]() {
        if (m_show_wizard)
            m_show_wizard();
    });

    auto* preference_actions = add_container(*card, "device-actions preferences-actions");
    auto* save = preference_actions->addNew<Wt::WPushButton>("Save preferences");
    save->addStyleClass("button button-primary preferences-save");
    auto* reset = preference_actions->addNew<Wt::WPushButton>("Reset to defaults");
    reset->addStyleClass("button button-secondary preferences-reset");
    m_save_status = add_text(*card, "Changes apply after saving.", "muted-copy preferences-status");
    save->clicked().connect([this, languages]() {
        int status_seconds = 0;
        int webcam_seconds = 0;
        if (!parse_whole_number(m_status_interval->text().toUTF8(), 1, 60, status_seconds) ||
            !parse_whole_number(m_webcam_interval->text().toUTF8(), 1, 60, webcam_seconds)) {
            m_save_status->setText("Refresh intervals must be whole numbers from 1 to 60 seconds.");
            m_notify(m_save_status->text().toUTF8().c_str(), NoticeKind::error);
            return;
        }
        PrinterConnection updated = m_settings.snapshot();
        updated.status_auto_refresh = m_status_auto_refresh->isChecked();
        updated.status_refresh_seconds = status_seconds;
        updated.webcam_auto_refresh = m_webcam_auto_refresh->isChecked();
        updated.webcam_refresh_seconds = webcam_seconds;
        m_settings.set(updated);
        WebPreferencesState preferences = m_preferences.snapshot();
        preferences.color_theme = static_cast<ColorTheme>(std::min(m_color_theme->currentIndex(), 2));
        if (m_language && m_language->currentIndex() >= 0 &&
            static_cast<std::size_t>(m_language->currentIndex()) < languages.size())
            preferences.language = languages[static_cast<std::size_t>(m_language->currentIndex())].code;
        preferences.reduce_motion = m_reduce_motion->isChecked();
        preferences.show_viewport_help = m_show_viewport_help->isChecked();
        m_preferences.set(preferences);
        if (m_persist)
            m_persist(updated, preferences);
        m_save_status->setText("Preferences saved for this browser.");
        m_notify("Web preferences saved.", NoticeKind::success);
    });
    reset->clicked().connect([this]() {
        PrinterConnection updated = m_settings.snapshot();
        updated.status_auto_refresh = true;
        updated.status_refresh_seconds = 3;
        updated.webcam_auto_refresh = false;
        updated.webcam_refresh_seconds = 3;
        m_settings.set(updated);
        const WebPreferencesState preferences;
        m_preferences.set(preferences);

        m_color_theme->setCurrentIndex(0);
        if (m_language)
            m_language->setCurrentIndex(0);
        m_reduce_motion->setChecked(false);
        m_show_viewport_help->setChecked(true);
        m_status_auto_refresh->setChecked(true);
        m_status_interval->setText("3");
        m_webcam_auto_refresh->setChecked(false);
        m_webcam_interval->setText("3");

        if (m_persist)
            m_persist(updated, preferences);
        m_save_status->setText("Preferences reset for this browser.");
        m_notify("Web preferences reset to defaults.", NoticeKind::success);
    });
}

ProjectPanel::ProjectPanel(SessionStore& store, ProjectSettings& settings,
                           const ProjectFileViewState& save_state, ModelExportJob& export_job,
                           SessionUpdates& session_updates, std::function<bool()> start_save,
                           NoticeCallback notify,
                           std::function<void()> clear_project)
    : m_store(store),
      m_settings(settings),
      m_export_job(export_job),
      m_updates(session_updates),
      m_start_save(std::move(start_save)),
      m_alive(std::make_shared<std::atomic_bool>(true)),
      m_notify(std::move(notify)),
      m_clear_project(std::move(clear_project))
{
    addStyleClass("workspace workspace-project");
    auto* heading = add_container(*this, "workspace-heading project-heading");
    auto* heading_text = add_container(*heading, "heading-copy");
    add_text(*heading_text, "Project", "workspace-title");
    add_text(*heading_text, "Review, download and export the model files attached to this browser session.",
             "workspace-subtitle");

    auto* actions = add_container(*heading, "project-actions");
    auto* clear_button = actions->addNew<Wt::WPushButton>("New project");
    clear_button->addStyleClass("button button-secondary");
    clear_button->clicked().connect([this]() {
        const auto plates = m_store.plates();
        const bool default_plate = plates.size() == 1 && plates.front().name == "Plate 1";
        if (m_store.models().empty() && default_plate) {
            m_notify("This project has no content to remove.", NoticeKind::information);
            return;
        }
        m_clear_project();
    });

    if (ProjectFileJob::projects_available()) {
        m_save_button = actions->addNew<Wt::WPushButton>("Save project");
        m_save_button->addStyleClass("button button-primary");
        if (m_store.models().empty())
            m_save_button->disable();
        m_save_button->clicked().connect([this]() {
            if (!m_start_save || !m_start_save())
                return;
            m_save_button->disable();
            m_save_status->setText("Packaging project geometry and settings.");
            if (m_download_area)
                m_download_area->clear();
            m_download.reset();
        });
    }

    m_save_status = add_text(*this, ProjectFileJob::projects_available()
                                         ? "Save a portable 3MF containing the models and selected profiles."
                                         : "This web build cannot write portable projects.",
                             "project-save-status");

    auto* table = add_container(*this, "panel-card project-models");
    auto* table_heading = add_container(*table, "card-heading");
    add_text(*table_heading, "Model files", "card-title");

    const auto models = m_store.models();
    if (models.empty()) {
        add_text(*table, "This project is empty", "empty-state-title");
        add_text(*table, "Models added in Prepare are listed here.", "muted-copy");
        show_project_save_state(save_state);
        return;
    }

    const std::vector<ModelPlate> plates = m_store.plates();
    for (const auto& model : models) {
        auto* row = add_container(*table, "project-model-row");
        auto* identity = add_container(*row, "project-model-identity");
        add_text(*identity, model.client_name, "model-name");
        std::string metadata = format_file_size(model.size_bytes);
        const auto plate = std::find_if(plates.begin(), plates.end(), [&](const ModelPlate& candidate) {
            return candidate.id == model.plate_id;
        });
        if (plate != plates.end())
            metadata += " · " + plate->name;
        add_text(*identity, metadata, "model-meta");

        auto* model_actions = add_container(*row, "project-model-actions");
        const std::string media_type = model.media_type.empty() ? "application/octet-stream" : model.media_type;
        auto original_resource = std::make_shared<Wt::WFileResource>(media_type, model.stored_path.string());
        original_resource->suggestFileName(model.client_name);
        m_original_downloads.push_back(original_resource);
        auto* original = model_actions->addNew<Wt::WAnchor>(Wt::WLink(original_resource), "Download original");
        original->addStyleClass("button button-quiet project-model-action");
        original->setToolTip("Download the uploaded file without transformation");

        if (ModelExportJob::available()) {
            auto* export_button = model_actions->addNew<Wt::WPushButton>("Export STL");
            export_button->addStyleClass("button button-secondary project-model-action");
            m_export_buttons.push_back(export_button);
            auto* export_output = add_container(*model_actions, "project-export-output");
            export_button->clicked().connect([this, id = model.id, export_output]() {
                export_stl_model(id, export_output);
            });
        }
    }
    add_text(*table, model_count(models.size()), "model-total");
    show_project_save_state(save_state);
}

ProjectPanel::~ProjectPanel()
{
    m_alive->store(false, std::memory_order_release);
    m_export_job.cancel_and_wait();
}

void ProjectPanel::export_stl_model(std::uint64_t id, Wt::WContainerWidget* output_host)
{
    if (m_export_job.running())
        return;
    const auto models = m_store.models();
    const auto model = std::find_if(models.begin(), models.end(), [id](const ModelFile& candidate) {
        return candidate.id == id;
    });
    if (model == models.end()) {
        m_notify("The model is no longer available for export.", NoticeKind::error);
        return;
    }

    for (Wt::WPushButton* button : m_export_buttons)
        button->disable();
    output_host->clear();
    add_text(*output_host, "Preparing STL export.", "model-meta");

    const auto output = m_store.root() / ("model-export-" + std::to_string(m_export_sequence++) + ".stl");
    const std::string download_name = stl_filename(model->client_name);
    const std::string session_id = Wt::WApplication::instance()->sessionId();
    const auto alive = m_alive;
    auto* updates = &m_updates;
    m_updates.acquire();
    const bool started = m_export_job.start(
        *model, output,
        [this, alive, session_id, download_name, output_host, updates](ModelExportResult result) {
            post_to_session(session_id, alive,
                            [this, result = std::move(result), download_name, output_host]() mutable {
                finish_stl_export(std::move(result), download_name, output_host);
            }, [updates]() { updates->release(); });
        });
    if (!started) {
        m_updates.release();
        for (Wt::WPushButton* button : m_export_buttons)
            button->enable();
        output_host->clear();
        add_text(*output_host, "Another model export is already running.", "model-meta");
    }
}

void ProjectPanel::finish_stl_export(ModelExportResult result, std::string download_name,
                                     Wt::WContainerWidget* output_host)
{
    for (Wt::WPushButton* button : m_export_buttons)
        button->enable();
    output_host->clear();
    if (!result.success) {
        const std::string message = result.error.empty() ? "The model could not be exported." : result.error;
        add_text(*output_host, message, "model-meta");
        m_notify(message.c_str(), NoticeKind::error);
        return;
    }

    auto download = std::make_shared<Wt::WFileResource>("model/stl", result.path.string());
    download->suggestFileName(std::move(download_name));
    m_export_downloads.push_back(download);
    auto* link = output_host->addNew<Wt::WAnchor>(Wt::WLink(download), "Download STL");
    link->addStyleClass("button button-primary download-button project-model-action");
    m_notify("The transformed STL model is ready to download.", NoticeKind::success);
}

void ProjectPanel::show_project_save_state(const ProjectFileViewState& save_state)
{
    if (!m_save_status)
        return;
    if (save_state.running) {
        if (m_save_button)
            m_save_button->disable();
        m_save_status->setText("Packaging project geometry and settings.");
        return;
    }
    if (m_save_button && !m_store.models().empty())
        m_save_button->enable();
    if (!save_state.result)
        return;
    const ProjectFileResult& result = *save_state.result;
    if (!result.success) {
        m_save_status->setText(result.error.empty() ? "The project could not be saved." : result.error);
        return;
    }
    m_save_status->setText("Project saved: " + format_file_size(result.bytes) + " 3MF");
    if (!m_download_area)
        m_download_area = add_container(*this, "project-download");
    m_download_area->clear();
    m_download = std::make_shared<Wt::WFileResource>("application/vnd.ms-3mfdocument", result.project_path.string());
    auto* download = m_download_area->addNew<Wt::WAnchor>(Wt::WLink(m_download), "Download project");
    download->addStyleClass("button button-primary download-button");
}

} // namespace orca::web
