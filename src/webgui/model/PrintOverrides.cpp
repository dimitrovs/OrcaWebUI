#include "PrintOverrides.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <string_view>
#include <utility>

namespace orca::web {
namespace {

bool parse_number(const std::string& text, double& value)
{
    if (text.empty())
        return false;
    char*       end = nullptr;
    errno           = 0;
    value           = std::strtod(text.c_str(), &end);
    return errno == 0 && end != text.c_str() && *end == '\0' && std::isfinite(value);
}

bool parse_height(const std::string& text, const char* key, PrintOverrides& values, std::string& error)
{
    if (text.empty())
        return true;
    double value = 0.0;
    if (!parse_number(text, value) || value <= 0.0 || value > 10.0) {
        error = std::string(key) + " must be a number greater than 0 and no more than 10 mm.";
        return false;
    }
    values[key] = text;
    return true;
}

bool parse_integer_range(const std::string& text, const char* key, long minimum, long maximum,
                         PrintOverrides& values, std::string& error, const char* label)
{
    if (text.empty())
        return true;
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0' || value < minimum || value > maximum) {
        error = std::string(label) + " must be a whole number from " + std::to_string(minimum) + " to " +
                std::to_string(maximum) + ".";
        return false;
    }
    values[key] = std::to_string(value);
    return true;
}

bool parse_speed(const std::string& text, const char* key, PrintOverrides& values, std::string& error)
{
    if (text.empty())
        return true;
    double value = 0.0;
    if (!parse_number(text, value) || value <= 0.0 || value > 2000.0) {
        error = std::string(key) + " must be a speed greater than 0 and no more than 2000 mm/s.";
        return false;
    }
    values[key] = text;
    return true;
}

bool parse_speed_or_percent(const std::string& text, const char* key, bool allow_zero, PrintOverrides& values,
                            std::string& error)
{
    if (text.empty())
        return true;
    std::string number = text;
    if (number.back() == '%')
        number.pop_back();
    double value = 0.0;
    if (!parse_number(number, value) || value < 0.0 || (!allow_zero && value == 0.0) || value > 2000.0) {
        error = std::string(key) + " must be a speed or percentage ";
        error += allow_zero ? "from 0 to 2000." : "greater than 0 and no more than 2000.";
        return false;
    }
    values[key] = text;
    return true;
}

bool parse_boolean(const std::string& text, const char* key, PrintOverrides& values, std::string& error,
                   const char* label)
{
    if (text.empty())
        return true;
    if (text != "true" && text != "false" && text != "1" && text != "0") {
        error = std::string(label) + " must follow the profile, be enabled, or be disabled.";
        return false;
    }
    values[key] = text == "true" || text == "1" ? "1" : "0";
    return true;
}

bool parse_bounded(const std::string& text, const char* key, double minimum, double maximum,
                   PrintOverrides& values, std::string& error, const char* label)
{
    if (text.empty())
        return true;
    double value = 0.0;
    if (!parse_number(text, value) || value < minimum || value > maximum) {
        error = std::string(label) + " must be between " + std::to_string(minimum) + " and " +
                std::to_string(maximum) + ".";
        return false;
    }
    values[key] = text;
    return true;
}

bool parse_nonnegative(const std::string& text, const char* key, double maximum, const char* unit,
                       PrintOverrides& values, std::string& error, const char* label)
{
    if (text.empty())
        return true;
    double value = 0.0;
    if (!parse_number(text, value) || value < 0.0 || value > maximum) {
        error = std::string(label) + " must be from 0 to " + std::to_string(maximum) + " " + unit + ".";
        return false;
    }
    values[key] = text;
    return true;
}

bool parse_nonnegative_or_percent(const std::string& text, const char* key, double maximum, const char* unit,
                                  PrintOverrides& values, std::string& error, const char* label)
{
    if (text.empty())
        return true;
    std::string number = text;
    if (number.back() == '%')
        number.pop_back();
    double value = 0.0;
    if (!parse_number(number, value) || value < 0.0 || value > maximum) {
        error = std::string(label) + " must be from 0 to " + std::to_string(maximum) + " " + unit +
                ", optionally followed by %.";
        return false;
    }
    values[key] = text;
    return true;
}

bool parse_percentage(const std::string& text, const char* key, double minimum, double maximum,
                      PrintOverrides& values, std::string& error, const char* label)
{
    if (text.empty())
        return true;
    std::string number = text;
    if (number.back() == '%')
        number.pop_back();
    double value = 0.0;
    if (!parse_number(number, value) || value < minimum || value > maximum) {
        error = std::string(label) + " must be from " + std::to_string(minimum) + " to " +
                std::to_string(maximum) + "%.";
        return false;
    }
    values[key] = number;
    return true;
}

template<std::size_t Size>
bool parse_choice(const std::string& text, const char* key, const std::array<const char*, Size>& choices,
                  PrintOverrides& values, std::string& error, const char* label)
{
    if (text.empty())
        return true;
    if (std::find(choices.begin(), choices.end(), text) == choices.end()) {
        error = std::string(label) + " does not match a supported option.";
        return false;
    }
    values[key] = text;
    return true;
}

bool parse_text(const std::string& text, const char* key, PrintOverrides& values, std::string& error,
                const char* label)
{
    if (text.empty())
        return true;
    if (text.size() > 16 * 1024) {
        error = std::string(label) + " must not exceed 16 KiB.";
        return false;
    }
    values[key] = text;
    return true;
}

bool parse_numeric_list(const std::string& text, const char* key, double minimum, double maximum,
                        bool allow_zero, std::size_t maximum_count, PrintOverrides& values,
                        std::string& error, const char* label)
{
    if (text.empty())
        return true;

    std::vector<std::string_view> tokens;
    std::string_view remaining{text};
    while (true) {
        const std::size_t separator = remaining.find(',');
        std::string_view token = remaining.substr(0, separator);
        const std::size_t first = token.find_first_not_of(" \t");
        const std::size_t last = token.find_last_not_of(" \t");
        if (first == std::string_view::npos || tokens.size() == maximum_count) {
            error = std::string(label) + " must contain one to " + std::to_string(maximum_count) +
                    " comma-separated numbers.";
            return false;
        }
        tokens.push_back(token.substr(first, last - first + 1));
        if (separator == std::string_view::npos)
            break;
        remaining.remove_prefix(separator + 1);
    }

    std::string normalized;
    for (std::size_t index = 0; index < tokens.size(); ++index) {
        double value = 0.0;
        if (!parse_number(std::string(tokens[index]), value) || value < minimum || value > maximum ||
            (!allow_zero && value == 0.0)) {
            error = std::string(label) + " must contain numbers from " + std::to_string(minimum) + " to " +
                    std::to_string(maximum) + ", optionally separated by commas.";
            return false;
        }
        if (index != 0)
            normalized.push_back(',');
        normalized.append(tokens[index]);
    }
    values[key] = std::move(normalized);
    return true;
}

bool parse_positive(const std::string& text, const char* key, double maximum, const char* unit,
                    PrintOverrides& values, std::string& error, const char* label)
{
    if (text.empty())
        return true;
    double value = 0.0;
    if (!parse_number(text, value) || value <= 0.0 || value > maximum) {
        error = std::string(label) + " must be greater than 0 and no more than " + std::to_string(maximum) + " " +
                unit + ".";
        return false;
    }
    values[key] = text;
    return true;
}

} // namespace

ParsedPrintOverrides parse_print_overrides(const PrintOverrideInput& input)
{
    ParsedPrintOverrides result;
    if (!parse_height(input.layer_height, "layer_height", result.values, result.error) ||
        !parse_height(input.initial_layer_height, "initial_layer_print_height", result.values, result.error))
        return result;

    if (!input.wall_loops.empty()) {
        char* end = nullptr;
        errno     = 0;
        const long loops = std::strtol(input.wall_loops.c_str(), &end, 10);
        if (errno != 0 || end == input.wall_loops.c_str() || *end != '\0' || loops < 0 || loops > 100) {
            result.error = "Wall loops must be a whole number from 0 to 100.";
            return result;
        }
        result.values["wall_loops"] = std::to_string(loops);
    }

    if (!input.infill_density.empty()) {
        std::string number = input.infill_density;
        const bool percent = number.back() == '%';
        if (percent)
            number.pop_back();
        double density = 0.0;
        if (!parse_number(number, density) || density < 0.0 || density > (percent ? 100.0 : 1000.0)) {
            result.error = "Infill density must be a non-negative number, optionally followed by % and no more than 100%.";
            return result;
        }
        result.values["sparse_infill_density"] = input.infill_density;
    }

    if (!parse_boolean(input.support, "enable_support", result.values, result.error, "Support"))
        return result;

    static constexpr std::array<const char*, 2> print_sequences{"by layer", "by object"};
    static constexpr std::array<const char*, 4> print_orders{"default", "as_obj_list", "best_of", "snake"};
    if (!parse_choice(input.print_sequence, "print_sequence", print_sequences, result.values, result.error,
                      "Print sequence") ||
        !parse_choice(input.print_order, "print_order", print_orders, result.values, result.error,
                      "Intra-layer order"))
        return result;

    if (!parse_integer_range(input.top_shell_layers, "top_shell_layers", 0, 100, result.values, result.error,
                             "Top shell layers") ||
        !parse_integer_range(input.bottom_shell_layers, "bottom_shell_layers", 0, 100, result.values, result.error,
                             "Bottom shell layers") ||
        !parse_integer_range(input.support_threshold_angle, "support_threshold_angle", 0, 90, result.values,
                             result.error, "Support threshold angle"))
        return result;

    static constexpr std::array<const char*, 4> shell_thickness_modes{
        "none", "ensure_critical_only", "ensure_moderate", "ensure_all",
    };
    static constexpr std::array<const char*, 10> surface_patterns{
        "monotonic", "monotonicline", "rectilinear", "alignedrectilinear", "concentric", "contourconcentric",
        "spiralinset", "hilbertcurve", "archimedeanchords", "octagramspiral",
    };
    static constexpr std::array<const char*, 3> infill_strategies{"default", "crossing", "non_crossing"};
    if (!parse_bounded(input.top_shell_thickness, "top_shell_thickness", 0.0, 100.0, result.values, result.error,
                       "Top shell thickness") ||
        !parse_bounded(input.bottom_shell_thickness, "bottom_shell_thickness", 0.0, 100.0, result.values,
                       result.error, "Bottom shell thickness") ||
        !parse_choice(input.ensure_vertical_shell_thickness, "ensure_vertical_shell_thickness",
                      shell_thickness_modes, result.values, result.error, "Vertical shell thickness") ||
        !parse_choice(input.top_surface_pattern, "top_surface_pattern", surface_patterns, result.values,
                      result.error, "Top surface pattern") ||
        !parse_percentage(input.top_surface_density, "top_surface_density", 0.0, 100.0, result.values,
                          result.error, "Top surface density") ||
        !parse_choice(input.bottom_surface_pattern, "bottom_surface_pattern", surface_patterns, result.values,
                      result.error, "Bottom surface pattern") ||
        !parse_percentage(input.bottom_surface_density, "bottom_surface_density", 10.0, 100.0, result.values,
                          result.error, "Bottom surface density") ||
        !parse_choice(input.internal_solid_infill_pattern, "internal_solid_infill_pattern", surface_patterns,
                      result.values, result.error, "Internal solid infill pattern") ||
        !parse_bounded(input.bridge_angle, "bridge_angle", 0.0, 180.0, result.values, result.error,
                       "External bridge angle") ||
        !parse_bounded(input.top_layer_direction, "top_layer_direction", -1.0, 360.0, result.values, result.error,
                       "Top layer direction") ||
        !parse_bounded(input.bottom_layer_direction, "bottom_layer_direction", -1.0, 360.0, result.values,
                       result.error, "Bottom layer direction") ||
        !parse_integer_range(input.fill_multiline, "fill_multiline", 1, 10, result.values, result.error,
                             "Fill multiline") ||
        !parse_choice(input.sparse_infill_strategy, "sparse_infill_strategy", infill_strategies, result.values,
                      result.error, "Sparse infill strategy") ||
        !parse_percentage(input.sparse_infill_smooth_factor, "sparse_infill_smooth_factor", 0.0, 100.0,
                          result.values, result.error, "Sparse infill smoothing") ||
        !parse_boolean(input.infill_combination, "infill_combination", result.values, result.error,
                       "Infill combination") ||
        !parse_bounded(input.infill_shift_step, "infill_shift_step", 0.0, 10.0, result.values, result.error,
                       "Infill shift step") ||
        !parse_nonnegative_or_percent(input.infill_combination_max_layer_height,
                                      "infill_combination_max_layer_height", 1000.0, "mm", result.values,
                                      result.error, "Combined infill maximum layer height") ||
        !parse_nonnegative_or_percent(input.infill_anchor, "infill_anchor", 1000.0, "mm", result.values,
                                      result.error, "Sparse infill anchor length") ||
        !parse_nonnegative_or_percent(input.infill_anchor_max, "infill_anchor_max", 1000.0, "mm", result.values,
                                      result.error, "Maximum sparse infill anchor length") ||
        !parse_percentage(input.infill_wall_overlap, "infill_wall_overlap", 0.0, 1000.0, result.values,
                          result.error, "Infill/wall overlap") ||
        !parse_percentage(input.top_bottom_infill_wall_overlap, "top_bottom_infill_wall_overlap", 0.0, 1000.0,
                          result.values, result.error, "Top/bottom infill/wall overlap"))
        return result;

    static constexpr std::array<const char*, 4> support_types{
        "normal(auto)", "tree(auto)", "normal(manual)", "tree(manual)",
    };
    static constexpr std::array<const char*, 7> support_styles{
        "default", "grid", "snug", "organic", "tree_slim", "tree_strong", "tree_hybrid",
    };
    static constexpr std::array<const char*, 6> support_base_patterns{
        "default", "rectilinear", "rectilinear-grid", "honeycomb", "lightning", "hollow",
    };
    static constexpr std::array<const char*, 6> support_interface_patterns{
        "auto", "rectilinear", "concentric", "spiralinset", "rectilinear_interlaced", "grid",
    };
    if (!parse_choice(input.support_type, "support_type", support_types, result.values, result.error,
                      "Support type") ||
        !parse_choice(input.support_style, "support_style", support_styles, result.values, result.error,
                      "Support style") ||
        !parse_boolean(input.support_on_build_plate_only, "support_on_build_plate_only", result.values,
                       result.error, "On build plate only") ||
        !parse_boolean(input.support_critical_regions_only, "support_critical_regions_only", result.values,
                       result.error, "Support critical regions only") ||
        !parse_boolean(input.support_remove_small_overhang, "support_remove_small_overhang", result.values,
                       result.error, "Ignore small overhangs") ||
        !parse_bounded(input.support_object_xy_distance, "support_object_xy_distance", 0.0, 10.0, result.values,
                       result.error, "Support/object XY distance") ||
        !parse_bounded(input.support_top_z_distance, "support_top_z_distance", 0.0, 100.0, result.values,
                       result.error, "Support top Z distance") ||
        !parse_bounded(input.support_bottom_z_distance, "support_bottom_z_distance", 0.0, 100.0, result.values,
                       result.error, "Support bottom Z distance") ||
        !parse_boolean(input.support_interface_loop_pattern, "support_interface_loop_pattern", result.values,
                       result.error, "Loop pattern interface") ||
        !parse_integer_range(input.support_interface_top_layers, "support_interface_top_layers", 0, 100,
                             result.values, result.error, "Top interface layers") ||
        !parse_integer_range(input.support_interface_bottom_layers, "support_interface_bottom_layers", -1, 100,
                             result.values, result.error, "Bottom interface layers") ||
        !parse_bounded(input.support_interface_spacing, "support_interface_spacing", 0.0, 100.0, result.values,
                       result.error, "Top interface spacing") ||
        !parse_bounded(input.support_bottom_interface_spacing, "support_bottom_interface_spacing", 0.0, 100.0,
                       result.values, result.error, "Bottom interface spacing") ||
        !parse_choice(input.support_base_pattern, "support_base_pattern", support_base_patterns, result.values,
                      result.error, "Support base pattern") ||
        !parse_choice(input.support_interface_pattern, "support_interface_pattern", support_interface_patterns,
                      result.values, result.error, "Support interface pattern") ||
        !parse_bounded(input.support_expansion, "support_expansion", -100.0, 100.0, result.values, result.error,
                       "Normal support expansion"))
        return result;

    if (!parse_nonnegative_or_percent(input.line_width, "line_width", 1000.0, "mm", result.values,
                                      result.error, "Default line width") ||
        !parse_nonnegative_or_percent(input.initial_layer_line_width, "initial_layer_line_width", 1000.0, "mm",
                                      result.values, result.error, "First-layer line width") ||
        !parse_nonnegative_or_percent(input.outer_wall_line_width, "outer_wall_line_width", 1000.0, "mm",
                                      result.values, result.error, "Outer-wall line width") ||
        !parse_nonnegative_or_percent(input.inner_wall_line_width, "inner_wall_line_width", 1000.0, "mm",
                                      result.values, result.error, "Inner-wall line width") ||
        !parse_nonnegative_or_percent(input.sparse_infill_line_width, "sparse_infill_line_width", 1000.0, "mm",
                                      result.values, result.error, "Sparse-infill line width") ||
        !parse_nonnegative_or_percent(input.internal_solid_infill_line_width,
                                      "internal_solid_infill_line_width", 1000.0, "mm", result.values, result.error,
                                      "Internal solid-infill line width") ||
        !parse_nonnegative_or_percent(input.top_surface_line_width, "top_surface_line_width", 1000.0, "mm",
                                      result.values, result.error, "Top-surface line width") ||
        !parse_nonnegative_or_percent(input.support_line_width, "support_line_width", 1000.0, "mm", result.values,
                                      result.error, "Support line width"))
        return result;

    static constexpr std::array<const char*, 2> wall_generators{"classic", "arachne"};
    static constexpr std::array<const char*, 3> wall_sequences{
        "inner wall/outer wall", "outer wall/inner wall", "inner-outer-inner wall",
    };
    static constexpr std::array<const char*, 2> wall_directions{"ccw", "cw"};
    static constexpr std::array<const char*, 3> arc_fitting_modes{"disabled", "enabled", "sparse_infill"};
    static constexpr std::array<const char*, 4> ironing_types{"no ironing", "top", "topmost", "solid"};
    static constexpr std::array<const char*, 2> ironing_patterns{"rectilinear", "concentric"};
    static constexpr std::array<const char*, 26> sparse_patterns{
        "rectilinear", "alignedrectilinear", "zigzag", "crosszag", "lockedzag", "line", "grid",
        "triangles", "tri-hexagon", "cubic", "adaptivecubic", "quartercubic", "supportcubic", "lightning",
        "honeycomb", "3dhoneycomb", "lateral-honeycomb", "lateral-lattice", "crosshatch", "gyroid", "tpmsd",
        "tpmsfk", "concentric", "hilbertcurve", "archimedeanchords", "octagramspiral",
    };
    if (!parse_choice(input.wall_generator, "wall_generator", wall_generators, result.values, result.error,
                      "Wall generator") ||
        !parse_integer_range(input.wall_distribution_count, "wall_distribution_count", 1, 1000, result.values,
                             result.error, "Wall distribution count") ||
        !parse_bounded(input.resolution, "resolution", 0.0, 10.0, result.values, result.error,
                       "Slice resolution") ||
        !parse_bounded(input.slice_closing_radius, "slice_closing_radius", 0.0, 10.0, result.values, result.error,
                       "Slice gap closing radius") ||
        !parse_bounded(input.xy_contour_compensation, "xy_contour_compensation", -100.0, 100.0, result.values,
                       result.error, "XY contour compensation") ||
        !parse_bounded(input.xy_hole_compensation, "xy_hole_compensation", -100.0, 100.0, result.values,
                       result.error, "XY hole compensation") ||
        !parse_boolean(input.hole_to_polyhole, "hole_to_polyhole", result.values, result.error,
                       "Convert holes to polyholes") ||
        !parse_percentage(input.wall_transition_length, "wall_transition_length", 0.0, 1000.0, result.values,
                          result.error, "Wall transition length") ||
        !parse_percentage(input.wall_transition_filter_deviation, "wall_transition_filter_deviation", 0.0, 1000.0,
                          result.values, result.error, "Wall transition filter margin") ||
        !parse_bounded(input.wall_transition_angle, "wall_transition_angle", 0.0, 180.0, result.values,
                       result.error, "Wall transition angle") ||
        !parse_choice(input.enable_arc_fitting, "enable_arc_fitting", arc_fitting_modes, result.values,
                      result.error, "Arc fitting") ||
        !parse_choice(input.wall_sequence, "wall_sequence", wall_sequences, result.values, result.error,
                      "Wall sequence") ||
        !parse_choice(input.wall_direction, "wall_direction", wall_directions, result.values, result.error,
                      "Wall loop direction") ||
        !parse_boolean(input.precise_outer_wall, "precise_outer_wall", result.values, result.error, "Precise wall") ||
        !parse_boolean(input.is_infill_first, "is_infill_first", result.values, result.error,
                       "Print infill before walls") ||
        !parse_boolean(input.first_layer_infill_first, "first_layer_infill_first", result.values, result.error,
                       "Print infill before walls on first layer") ||
        !parse_boolean(input.detect_overhang_wall, "detect_overhang_wall", result.values, result.error,
                       "Detect overhang walls") ||
        !parse_boolean(input.spiral_mode, "spiral_mode", result.values, result.error, "Spiral vase") ||
        !parse_boolean(input.spiral_mode_smooth, "spiral_mode_smooth", result.values, result.error, "Smooth spiral") ||
        !parse_bounded(input.infill_direction, "infill_direction", 0.0, 360.0, result.values, result.error,
                       "Sparse infill direction") ||
        !parse_bounded(input.solid_infill_direction, "solid_infill_direction", 0.0, 360.0, result.values,
                       result.error, "Solid infill direction") ||
        !parse_choice(input.sparse_infill_pattern, "sparse_infill_pattern", sparse_patterns, result.values,
                      result.error, "Sparse infill pattern") ||
        !parse_choice(input.ironing_type, "ironing_type", ironing_types, result.values, result.error,
                      "Ironing type") ||
        !parse_choice(input.ironing_pattern, "ironing_pattern", ironing_patterns, result.values, result.error,
                      "Ironing pattern") ||
        !parse_percentage(input.ironing_flow, "ironing_flow", 0.0, 100.0, result.values, result.error,
                          "Ironing flow") ||
        !parse_bounded(input.ironing_spacing, "ironing_spacing", 0.0, 1.0, result.values, result.error,
                       "Ironing line spacing") ||
        !parse_bounded(input.ironing_inset, "ironing_inset", 0.0, 100.0, result.values, result.error,
                       "Ironing inset") ||
        !parse_speed(input.ironing_speed, "ironing_speed", result.values, result.error) ||
        !parse_bounded(input.ironing_angle, "ironing_angle", 0.0, 359.0, result.values, result.error,
                       "Ironing angle") ||
        !parse_boolean(input.ironing_angle_fixed, "ironing_angle_fixed", result.values, result.error,
                       "Fixed ironing angle") ||
        !parse_bounded(input.ironing_expansion, "ironing_expansion", -100.0, 100.0, result.values, result.error,
                       "Ironing expansion"))
        return result;

    if (!parse_bounded(input.elefant_foot_compensation, "elefant_foot_compensation", 0.0, 100.0, result.values,
                       result.error, "Elephant foot compensation") ||
        !parse_integer_range(input.elefant_foot_compensation_layers, "elefant_foot_compensation_layers", 1, 100,
                             result.values, result.error, "Elephant foot compensation layers") ||
        !parse_boolean(input.detect_thin_wall, "detect_thin_wall", result.values, result.error,
                       "Detect thin walls") ||
        !parse_boolean(input.only_one_wall_first_layer, "only_one_wall_first_layer", result.values, result.error,
                       "Only one wall on first layer") ||
        !parse_boolean(input.only_one_wall_top, "only_one_wall_top", result.values, result.error,
                       "Only one wall on top surfaces") ||
        !parse_boolean(input.only_one_wall_bottom, "only_one_wall_bottom", result.values, result.error,
                       "Only one wall on bottom surfaces") ||
        !parse_boolean(input.reduce_crossing_wall, "reduce_crossing_wall", result.values, result.error,
                       "Avoid crossing walls") ||
        !parse_nonnegative_or_percent(input.max_travel_detour_distance, "max_travel_detour_distance", 1000.0, "mm",
                                      result.values, result.error, "Maximum wall-crossing detour"))
        return result;

    static constexpr std::array<const char*, 5> seam_positions{
        "nearest", "aligned", "aligned_back", "back", "random",
    };
    static constexpr std::array<const char*, 3> scarf_types{"none", "external", "all"};
    if (!parse_choice(input.seam_position, "seam_position", seam_positions, result.values, result.error,
                      "Seam position") ||
        !parse_boolean(input.staggered_inner_seams, "staggered_inner_seams", result.values, result.error,
                       "Staggered inner seams") ||
        !parse_nonnegative_or_percent(input.seam_gap, "seam_gap", 1000.0, "mm", result.values, result.error,
                                      "Seam gap") ||
        !parse_choice(input.seam_slope_type, "seam_slope_type", scarf_types, result.values, result.error,
                      "Scarf joint type") ||
        !parse_boolean(input.seam_slope_conditional, "seam_slope_conditional", result.values, result.error,
                       "Conditional scarf joint") ||
        !parse_integer_range(input.scarf_angle_threshold, "scarf_angle_threshold", 0, 180, result.values,
                             result.error, "Scarf angle threshold") ||
        !parse_percentage(input.scarf_overhang_threshold, "scarf_overhang_threshold", 0.0, 100.0, result.values,
                          result.error, "Scarf overhang threshold") ||
        !parse_speed_or_percent(input.scarf_joint_speed, "scarf_joint_speed", false, result.values, result.error) ||
        !parse_bounded(input.scarf_joint_flow_ratio, "scarf_joint_flow_ratio", 0.0, 2.0, result.values, result.error,
                       "Scarf joint flow ratio") ||
        !parse_nonnegative_or_percent(input.seam_slope_start_height, "seam_slope_start_height", 1000.0, "mm",
                                      result.values, result.error, "Scarf start height") ||
        !parse_boolean(input.role_based_wipe_speed, "role_based_wipe_speed", result.values, result.error,
                       "Role-based wipe speed") ||
        !parse_boolean(input.wipe_on_loops, "wipe_on_loops", result.values, result.error, "Wipe on loops"))
        return result;

    if (!parse_speed(input.initial_layer_speed, "initial_layer_speed", result.values, result.error) ||
        !parse_speed(input.initial_layer_infill_speed, "initial_layer_infill_speed", result.values, result.error) ||
        !parse_speed_or_percent(input.initial_layer_travel_speed, "initial_layer_travel_speed", false, result.values,
                                result.error) ||
        !parse_speed(input.outer_wall_speed, "outer_wall_speed", result.values, result.error) ||
        !parse_speed(input.inner_wall_speed, "inner_wall_speed", result.values, result.error) ||
        !parse_speed_or_percent(input.small_perimeter_speed, "small_perimeter_speed", false, result.values,
                                result.error) ||
        !parse_speed(input.sparse_infill_speed, "sparse_infill_speed", result.values, result.error) ||
        !parse_speed(input.internal_solid_infill_speed, "internal_solid_infill_speed", result.values, result.error) ||
        !parse_speed(input.top_surface_speed, "top_surface_speed", result.values, result.error) ||
        !parse_boolean(input.enable_overhang_speed, "enable_overhang_speed", result.values, result.error,
                       "Slow down for overhangs") ||
        !parse_boolean(input.slowdown_for_curled_perimeters, "slowdown_for_curled_perimeters", result.values,
                       result.error, "Slow down for curled perimeters") ||
        !parse_boolean(input.allow_overhang_speedup, "allow_overhang_speedup", result.values, result.error,
                       "Allow overhang speeds above wall speed") ||
        !parse_speed_or_percent(input.overhang_0_4_speed, "overhang_0_4_speed", true, result.values, result.error) ||
        !parse_speed_or_percent(input.overhang_1_4_speed, "overhang_1_4_speed", true, result.values, result.error) ||
        !parse_speed_or_percent(input.overhang_2_4_speed, "overhang_2_4_speed", true, result.values, result.error) ||
        !parse_speed_or_percent(input.overhang_3_4_speed, "overhang_3_4_speed", true, result.values, result.error) ||
        !parse_speed_or_percent(input.overhang_4_4_speed, "overhang_4_4_speed", true, result.values, result.error) ||
        !parse_speed_or_percent(input.overhang_totally_speed, "overhang_totally_speed", true, result.values,
                                result.error) ||
        !parse_speed_or_percent(input.internal_bridge_speed, "internal_bridge_speed", false, result.values,
                                result.error) ||
        !parse_speed(input.bridge_speed, "bridge_speed", result.values, result.error) ||
        !parse_speed_or_percent(input.wave_bridge_speed, "wave_bridge_speed", false, result.values, result.error) ||
        !parse_speed(input.gap_infill_speed, "gap_infill_speed", result.values, result.error) ||
        !parse_speed(input.support_speed, "support_speed", result.values, result.error) ||
        !parse_speed(input.support_interface_speed, "support_interface_speed", result.values, result.error) ||
        !parse_speed_or_percent(input.small_support_perimeter_speed, "small_support_perimeter_speed", false,
                                result.values, result.error) ||
        !parse_speed(input.travel_speed, "travel_speed", result.values, result.error))
        return result;

    if (!parse_nonnegative(input.default_acceleration, "default_acceleration", 1000000.0, "mm/s2", result.values,
                           result.error, "Default acceleration") ||
        !parse_nonnegative(input.travel_acceleration, "travel_acceleration", 1000000.0, "mm/s2", result.values,
                           result.error, "Travel acceleration") ||
        !parse_nonnegative_or_percent(input.initial_layer_travel_acceleration, "initial_layer_travel_acceleration",
                                      1000000.0, "mm/s2", result.values, result.error,
                                      "First-layer travel acceleration") ||
        !parse_nonnegative_or_percent(input.bridge_acceleration, "bridge_acceleration", 1000000.0, "mm/s2",
                                      result.values, result.error, "Bridge acceleration") ||
        !parse_nonnegative(input.top_surface_acceleration, "top_surface_acceleration", 1000000.0, "mm/s2",
                           result.values, result.error, "Top-surface acceleration") ||
        !parse_nonnegative(input.outer_wall_acceleration, "outer_wall_acceleration", 1000000.0, "mm/s2",
                           result.values, result.error, "Outer-wall acceleration") ||
        !parse_nonnegative(input.inner_wall_acceleration, "inner_wall_acceleration", 1000000.0, "mm/s2",
                           result.values, result.error, "Inner-wall acceleration") ||
        !parse_nonnegative_or_percent(input.sparse_infill_acceleration, "sparse_infill_acceleration", 1000000.0,
                                      "mm/s2", result.values, result.error, "Sparse-infill acceleration") ||
        !parse_nonnegative_or_percent(input.internal_solid_infill_acceleration,
                                      "internal_solid_infill_acceleration", 1000000.0, "mm/s2", result.values,
                                      result.error, "Internal solid-infill acceleration") ||
        !parse_nonnegative(input.initial_layer_acceleration, "initial_layer_acceleration", 1000000.0, "mm/s2",
                           result.values, result.error, "First-layer acceleration") ||
        !parse_boolean(input.accel_to_decel_enable, "accel_to_decel_enable", result.values, result.error,
                       "Acceleration to deceleration conversion") ||
        !parse_percentage(input.accel_to_decel_factor, "accel_to_decel_factor", 1.0, 100.0, result.values,
                          result.error, "Acceleration to deceleration factor") ||
        !parse_nonnegative(input.default_jerk, "default_jerk", 2000.0, "mm/s", result.values, result.error,
                           "Default jerk") ||
        !parse_nonnegative(input.default_junction_deviation, "default_junction_deviation", 0.3, "mm", result.values,
                           result.error, "Junction deviation") ||
        !parse_nonnegative(input.outer_wall_jerk, "outer_wall_jerk", 2000.0, "mm/s", result.values, result.error,
                           "Outer-wall jerk") ||
        !parse_nonnegative(input.inner_wall_jerk, "inner_wall_jerk", 2000.0, "mm/s", result.values, result.error,
                           "Inner-wall jerk") ||
        !parse_nonnegative(input.top_surface_jerk, "top_surface_jerk", 2000.0, "mm/s", result.values,
                           result.error, "Top-surface jerk") ||
        !parse_nonnegative(input.infill_jerk, "infill_jerk", 2000.0, "mm/s", result.values, result.error,
                           "Infill jerk") ||
        !parse_nonnegative(input.initial_layer_jerk, "initial_layer_jerk", 2000.0, "mm/s", result.values,
                           result.error, "First-layer jerk") ||
        !parse_nonnegative(input.travel_jerk, "travel_jerk", 2000.0, "mm/s", result.values, result.error,
                           "Travel jerk") ||
        !parse_nonnegative_or_percent(input.initial_layer_travel_jerk, "initial_layer_travel_jerk", 2000.0, "mm/s",
                                      result.values, result.error, "First-layer travel jerk"))
        return result;

    if (!input.brim_width.empty()) {
        double width = 0.0;
        if (!parse_number(input.brim_width, width) || width < 0.0 || width > 100.0) {
            result.error = "Brim width must be a number from 0 to 100 mm.";
            return result;
        }
        result.values["brim_width"] = input.brim_width;
    }
    if (!input.brim_type.empty()) {
        static constexpr std::array<const char*, 7> supported{
            "auto_brim", "brim_ears", "painted", "outer_only", "inner_only", "outer_and_inner", "no_brim",
        };
        if (std::find(supported.begin(), supported.end(), input.brim_type) == supported.end()) {
            result.error = "Choose a supported brim type.";
            return result;
        }
        result.values["brim_type"] = input.brim_type;
    }
    static constexpr std::array<const char*, 2> skirt_types{"combined", "perobject"};
    static constexpr std::array<const char*, 2> draft_shield_types{"disabled", "enabled"};
    if (!parse_bounded(input.brim_object_gap, "brim_object_gap", 0.0, 2.0, result.values, result.error,
                       "Brim/object gap") ||
        !parse_bounded(input.brim_flow_ratio, "brim_flow_ratio", 0.0, 2.0, result.values, result.error,
                       "Brim flow ratio") ||
        !parse_boolean(input.brim_use_efc_outline, "brim_use_efc_outline", result.values, result.error,
                       "Brim follows compensated outline") ||
        !parse_boolean(input.combine_brims, "combine_brims", result.values, result.error, "Combine brims") ||
        !parse_boolean(input.brim_ears, "brim_ears", result.values, result.error, "Brim ears") ||
        !parse_bounded(input.brim_ears_max_angle, "brim_ears_max_angle", 0.0, 180.0, result.values, result.error,
                       "Brim ear maximum angle") ||
        !parse_bounded(input.brim_ears_detection_length, "brim_ears_detection_length", 0.0, 1000.0, result.values,
                       result.error, "Brim ear detection radius") ||
        !parse_boolean(input.brim_ears_outer_only, "brim_ears_outer_only", result.values, result.error,
                       "Brim ears outer only") ||
        !parse_integer_range(input.skirt_loops, "skirt_loops", 0, 10, result.values, result.error, "Skirt loops") ||
        !parse_bounded(input.skirt_distance, "skirt_distance", 0.0, 60.0, result.values, result.error,
                       "Skirt distance") ||
        !parse_integer_range(input.skirt_height, "skirt_height", 0, 10000, result.values, result.error,
                             "Skirt height") ||
        !parse_nonnegative(input.skirt_speed, "skirt_speed", 2000.0, "mm/s", result.values, result.error,
                           "Skirt speed") ||
        !parse_bounded(input.min_skirt_length, "min_skirt_length", 0.0, 1000.0, result.values, result.error,
                       "Minimum skirt length") ||
        !parse_choice(input.skirt_type, "skirt_type", skirt_types, result.values, result.error, "Skirt type") ||
        !parse_choice(input.draft_shield, "draft_shield", draft_shield_types, result.values, result.error,
                      "Draft shield") ||
        !parse_boolean(input.single_loop_draft_shield, "single_loop_draft_shield", result.values, result.error,
                       "Single loop after first layer"))
        return result;

    if (!parse_integer_range(input.nozzle_temperature, "nozzle_temperature", 0, 500, result.values, result.error,
                             "Nozzle temperature") ||
        !parse_integer_range(input.nozzle_temperature_initial_layer, "nozzle_temperature_initial_layer", 0, 500,
                             result.values, result.error, "First-layer nozzle temperature") ||
        !parse_integer_range(input.supertack_plate_temp, "supertack_plate_temp", 0, 120, result.values,
                             result.error, "Supertack plate temperature") ||
        !parse_integer_range(input.supertack_plate_temp_initial_layer, "supertack_plate_temp_initial_layer", 0, 120,
                             result.values, result.error, "First-layer Supertack plate temperature") ||
        !parse_integer_range(input.cool_plate_temp, "cool_plate_temp", 0, 300, result.values, result.error,
                             "Cool plate temperature") ||
        !parse_integer_range(input.cool_plate_temp_initial_layer, "cool_plate_temp_initial_layer", 0, 120,
                             result.values, result.error, "First-layer cool plate temperature") ||
        !parse_integer_range(input.textured_cool_plate_temp, "textured_cool_plate_temp", 0, 300, result.values,
                             result.error, "Textured cool plate temperature") ||
        !parse_integer_range(input.textured_cool_plate_temp_initial_layer,
                             "textured_cool_plate_temp_initial_layer", 0, 120, result.values, result.error,
                             "First-layer textured cool plate temperature") ||
        !parse_integer_range(input.eng_plate_temp, "eng_plate_temp", 0, 300, result.values, result.error,
                             "Engineering plate temperature") ||
        !parse_integer_range(input.eng_plate_temp_initial_layer, "eng_plate_temp_initial_layer", 0, 300,
                             result.values, result.error, "First-layer engineering plate temperature") ||
        !parse_integer_range(input.hot_plate_temp, "hot_plate_temp", 0, 300, result.values, result.error,
                             "High-temperature plate temperature") ||
        !parse_integer_range(input.hot_plate_temp_initial_layer, "hot_plate_temp_initial_layer", 0, 300,
                             result.values, result.error, "First-layer high-temperature plate temperature") ||
        !parse_integer_range(input.textured_plate_temp, "textured_plate_temp", 0, 300, result.values, result.error,
                             "Textured plate temperature") ||
        !parse_integer_range(input.textured_plate_temp_initial_layer, "textured_plate_temp_initial_layer", 0, 300,
                             result.values, result.error, "First-layer textured plate temperature") ||
        !parse_integer_range(input.chamber_temperature, "chamber_temperature", 0, 500, result.values, result.error,
                             "Chamber temperature") ||
        !parse_integer_range(input.chamber_minimal_temperature, "chamber_minimal_temperature", 0, 500,
                             result.values, result.error, "Minimum chamber temperature"))
        return result;
    if (!input.filament_flow_ratio.empty()) {
        double ratio = 0.0;
        if (!parse_number(input.filament_flow_ratio, ratio) || ratio <= 0.0 || ratio > 2.0) {
            result.error = "Filament flow ratio must be greater than 0 and no more than 2.";
            return result;
        }
        result.values["filament_flow_ratio"] = input.filament_flow_ratio;
    }
    if (!parse_boolean(input.enable_pressure_advance, "enable_pressure_advance", result.values,
                       result.error, "Pressure advance") ||
        !parse_bounded(input.pressure_advance, "pressure_advance", 0.0, 2.0, result.values,
                       result.error, "Pressure-advance value"))
        return result;
    if (!parse_bounded(input.print_flow_ratio, "print_flow_ratio", 0.01, 2.0, result.values, result.error,
                       "Object flow ratio") ||
        !parse_boolean(input.set_other_flow_ratios, "set_other_flow_ratios", result.values, result.error,
                       "Set other flow ratios") ||
        !parse_bounded(input.first_layer_flow_ratio, "first_layer_flow_ratio", 0.0, 2.0, result.values,
                       result.error, "First-layer flow ratio") ||
        !parse_bounded(input.outer_wall_flow_ratio, "outer_wall_flow_ratio", 0.0, 2.0, result.values, result.error,
                       "Outer-wall flow ratio") ||
        !parse_bounded(input.inner_wall_flow_ratio, "inner_wall_flow_ratio", 0.0, 2.0, result.values, result.error,
                       "Inner-wall flow ratio") ||
        !parse_bounded(input.overhang_flow_ratio, "overhang_flow_ratio", 0.0, 2.0, result.values, result.error,
                       "Overhang flow ratio") ||
        !parse_bounded(input.sparse_infill_flow_ratio, "sparse_infill_flow_ratio", 0.0, 2.0, result.values,
                       result.error, "Sparse-infill flow ratio") ||
        !parse_bounded(input.internal_solid_infill_flow_ratio, "internal_solid_infill_flow_ratio", 0.0, 2.0,
                       result.values, result.error, "Internal solid-infill flow ratio") ||
        !parse_bounded(input.top_solid_infill_flow_ratio, "top_solid_infill_flow_ratio", 0.0, 2.0, result.values,
                       result.error, "Top-surface flow ratio") ||
        !parse_bounded(input.bottom_solid_infill_flow_ratio, "bottom_solid_infill_flow_ratio", 0.0, 2.0,
                       result.values, result.error, "Bottom-surface flow ratio") ||
        !parse_bounded(input.gap_fill_flow_ratio, "gap_fill_flow_ratio", 0.0, 2.0, result.values, result.error,
                       "Gap-fill flow ratio") ||
        !parse_bounded(input.support_flow_ratio, "support_flow_ratio", 0.0, 2.0, result.values, result.error,
                       "Support flow ratio") ||
        !parse_bounded(input.support_interface_flow_ratio, "support_interface_flow_ratio", 0.0, 2.0, result.values,
                       result.error, "Support interface flow ratio") ||
        !parse_bounded(input.bridge_flow, "bridge_flow", 0.0, 2.0, result.values, result.error,
                       "Bridge flow ratio") ||
        !parse_bounded(input.internal_bridge_flow, "internal_bridge_flow", 0.0, 2.0, result.values, result.error,
                       "Internal bridge flow ratio"))
        return result;

    static constexpr std::array<const char*, 4> extra_bridge_layers{
        "disabled", "external_bridge_only", "internal_bridge_only", "apply_to_all",
    };
    static constexpr std::array<const char*, 3> internal_bridge_filters{"disabled", "limited", "nofilter"};
    if (!parse_bounded(input.internal_bridge_angle, "internal_bridge_angle", 0.0, 180.0, result.values,
                       result.error, "Internal bridge angle") ||
        !parse_boolean(input.relative_bridge_angle, "relative_bridge_angle", result.values, result.error,
                       "Relative bridge angle") ||
        !parse_percentage(input.bridge_density, "bridge_density", 10.0, 125.0, result.values, result.error,
                          "External bridge density") ||
        !parse_percentage(input.internal_bridge_density, "internal_bridge_density", 10.0, 125.0, result.values,
                          result.error, "Internal bridge density") ||
        !parse_nonnegative_or_percent(input.bridge_line_width, "bridge_line_width", 100.0, "mm", result.values,
                                      result.error, "Bridge line width") ||
        !parse_boolean(input.thick_bridges, "thick_bridges", result.values, result.error,
                       "Thick external bridges") ||
        !parse_boolean(input.thick_internal_bridges, "thick_internal_bridges", result.values, result.error,
                       "Thick internal bridges") ||
        !parse_choice(input.enable_extra_bridge_layer, "enable_extra_bridge_layer", extra_bridge_layers,
                      result.values, result.error, "Extra bridge layers") ||
        !parse_choice(input.dont_filter_internal_bridges, "dont_filter_internal_bridges",
                      internal_bridge_filters, result.values, result.error, "Small internal bridge filtering") ||
        !parse_boolean(input.bridge_no_support, "bridge_no_support", result.values, result.error,
                       "Do not support bridges") ||
        !parse_bounded(input.max_bridge_length, "max_bridge_length", 0.0, 1000.0, result.values, result.error,
                       "Maximum unsupported bridge length"))
        return result;
    if (!input.max_volumetric_speed.empty()) {
        double speed = 0.0;
        if (!parse_number(input.max_volumetric_speed, speed) || speed <= 0.0 || speed > 1000.0) {
            result.error = "Maximum volumetric speed must be greater than 0 and no more than 1000 mm3/s.";
            return result;
        }
        result.values["filament_max_volumetric_speed"] = input.max_volumetric_speed;
    }

    static constexpr std::array<const char*, 4> z_hop_types{
        "Auto Lift", "Normal Lift", "Slope Lift", "Spiral Lift",
    };
    if (!parse_integer_range(input.close_fan_layers, "close_fan_the_first_x_layers", 0, 100, result.values,
                             result.error, "Close fan layer count") ||
        !parse_integer_range(input.full_fan_speed_layer, "full_fan_speed_layer", 0, 1000, result.values,
                             result.error, "Full fan speed layer") ||
        !parse_bounded(input.fan_min_speed, "fan_min_speed", 0.0, 100.0, result.values, result.error,
                       "Minimum fan speed") ||
        !parse_bounded(input.fan_max_speed, "fan_max_speed", 0.0, 100.0, result.values, result.error,
                       "Maximum fan speed") ||
        !parse_bounded(input.slow_down_layer_time, "slow_down_layer_time", 0.0, 1000.0, result.values, result.error,
                       "Slow-down layer time") ||
        !parse_boolean(input.slow_down_for_layer_cooling, "slow_down_for_layer_cooling", result.values,
                       result.error, "Slow down for layer cooling") ||
        !parse_nonnegative(input.fan_cooling_layer_time, "fan_cooling_layer_time", 1000.0, "s", result.values,
                           result.error, "Minimum fan-speed layer time") ||
        !parse_integer_range(input.slow_down_layers, "slow_down_layers", 0, 1000, result.values, result.error,
                             "Slow layer count") ||
        !parse_nonnegative(input.slow_down_min_speed, "slow_down_min_speed", 2000.0, "mm/s", result.values,
                           result.error, "Minimum print speed") ||
        !parse_boolean(input.reduce_fan_stop_start_freq, "reduce_fan_stop_start_freq", result.values, result.error,
                       "Keep fan always on") ||
        !parse_boolean(input.dont_slow_down_outer_wall, "dont_slow_down_outer_wall", result.values, result.error,
                       "Do not slow down outer walls") ||
        !parse_integer_range(input.overhang_fan_speed, "overhang_fan_speed", 0, 100, result.values, result.error,
                             "Overhang fan speed") ||
        !parse_integer_range(input.initial_layer_fan_speed, "initial_layer_fan_speed", -1, 100, result.values,
                             result.error, "First-layer fan speed") ||
        !parse_integer_range(input.support_material_interface_fan_speed,
                             "support_material_interface_fan_speed", -1, 100, result.values, result.error,
                             "Support interface fan speed") ||
        !parse_integer_range(input.internal_bridge_fan_speed, "internal_bridge_fan_speed", -1, 100, result.values,
                             result.error, "Internal bridge fan speed") ||
        !parse_integer_range(input.ironing_fan_speed, "ironing_fan_speed", -1, 100, result.values, result.error,
                             "Ironing fan speed") ||
        !parse_boolean(input.auxiliary_fan, "auxiliary_fan", result.values, result.error, "Auxiliary fan") ||
        !parse_integer_range(input.additional_cooling_fan_speed, "additional_cooling_fan_speed", 0, 100,
                             result.values, result.error, "Auxiliary fan speed") ||
        !parse_nonnegative(input.fan_speedup_time, "fan_speedup_time", 1000.0, "s", result.values, result.error,
                           "Fan speed-up time") ||
        !parse_boolean(input.fan_speedup_overhangs, "fan_speedup_overhangs", result.values, result.error,
                       "Fan speed up for overhangs only") ||
        !parse_nonnegative(input.fan_kickstart, "fan_kickstart", 1000.0, "s", result.values, result.error,
                           "Fan kick-start time") ||
        !parse_bounded(input.retraction_length, "retraction_length", 0.0, 20.0, result.values, result.error,
                       "Retraction length") ||
        !parse_bounded(input.retraction_speed, "retraction_speed", 0.0, 200.0, result.values, result.error,
                       "Retraction speed") ||
        !parse_boolean(input.retract_when_changing_layer, "retract_when_changing_layer", result.values,
                       result.error, "Retract on layer change") ||
        !parse_bounded(input.z_hop, "z_hop", 0.0, 5.0, result.values, result.error, "Z-hop height") ||
        !parse_choice(input.z_hop_types, "z_hop_types", z_hop_types, result.values, result.error, "Z-hop type") ||
        !parse_bounded(input.retract_lift_above, "retract_lift_above", 0.0, 1000.0, result.values, result.error,
                       "Z-hop lower boundary") ||
        !parse_bounded(input.retract_lift_below, "retract_lift_below", 0.0, 1000.0, result.values, result.error,
                       "Z-hop upper boundary") ||
        !parse_boolean(input.wipe, "wipe", result.values, result.error, "Wipe while retracting") ||
        !parse_bounded(input.wipe_distance, "wipe_distance", 0.0, 1000.0, result.values, result.error,
                       "Wipe distance") ||
        !parse_nonnegative_or_percent(input.wipe_speed, "wipe_speed", 2000.0, "mm/s", result.values,
                                      result.error, "Wipe speed") ||
        !parse_bounded(input.retract_restart_extra, "retract_restart_extra", -100.0, 100.0, result.values,
                       result.error, "Extra length on restart") ||
        !parse_text(input.machine_start_gcode, "machine_start_gcode", result.values, result.error,
                    "Start G-code") ||
        !parse_text(input.machine_end_gcode, "machine_end_gcode", result.values, result.error, "End G-code") ||
        !parse_text(input.printing_by_object_gcode, "printing_by_object_gcode", result.values, result.error,
                    "Between-object G-code") ||
        !parse_text(input.change_filament_gcode, "change_filament_gcode", result.values, result.error,
                    "Filament-change G-code") ||
        !parse_text(input.before_layer_change_gcode, "before_layer_change_gcode", result.values, result.error,
                    "Before-layer-change G-code") ||
        !parse_text(input.layer_change_gcode, "layer_change_gcode", result.values, result.error,
                    "Layer-change G-code") ||
        !parse_text(input.process_change_extrusion_role_gcode, "process_change_extrusion_role_gcode", result.values,
                    result.error, "Process extrusion-role-change G-code") ||
        !parse_text(input.change_extrusion_role_gcode, "change_extrusion_role_gcode", result.values, result.error,
                    "Extrusion-role-change G-code"))
        return result;

    static constexpr std::array<const char*, 5> gcode_flavors{
        "marlin", "klipper", "reprapfirmware", "repetier", "marlin2",
    };
    if (!parse_numeric_list(input.nozzle_diameter, "nozzle_diameter", 0.01, 100.0, false, 16, result.values,
                            result.error, "Nozzle diameter") ||
        !parse_positive(input.printable_height, "printable_height", 100000.0, "mm", result.values, result.error,
                        "Printable height") ||
        !parse_bounded(input.z_offset, "z_offset", -1000.0, 1000.0, result.values, result.error, "Z offset") ||
        !parse_choice(input.gcode_flavor, "gcode_flavor", gcode_flavors, result.values, result.error,
                      "G-code flavor") ||
        !parse_boolean(input.use_relative_e_distances, "use_relative_e_distances", result.values, result.error,
                       "Relative E distances") ||
        !parse_boolean(input.use_firmware_retraction, "use_firmware_retraction", result.values, result.error,
                       "Firmware retraction") ||
        !parse_boolean(input.gcode_skip_config_block, "gcode_skip_config_block", result.values, result.error,
                       "Skip G-code config block") ||
        !parse_numeric_list(input.machine_max_speed_x, "machine_max_speed_x", 0.0, 100000.0, true, 2,
                            result.values, result.error, "Maximum speed X") ||
        !parse_numeric_list(input.machine_max_speed_y, "machine_max_speed_y", 0.0, 100000.0, true, 2,
                            result.values, result.error, "Maximum speed Y") ||
        !parse_numeric_list(input.machine_max_speed_z, "machine_max_speed_z", 0.0, 100000.0, true, 2,
                            result.values, result.error, "Maximum speed Z") ||
        !parse_numeric_list(input.machine_max_speed_e, "machine_max_speed_e", 0.0, 100000.0, true, 2,
                            result.values, result.error, "Maximum speed E") ||
        !parse_numeric_list(input.machine_max_acceleration_x, "machine_max_acceleration_x", 0.0, 100000000.0,
                            true, 2, result.values, result.error, "Maximum acceleration X") ||
        !parse_numeric_list(input.machine_max_acceleration_y, "machine_max_acceleration_y", 0.0, 100000000.0,
                            true, 2, result.values, result.error, "Maximum acceleration Y") ||
        !parse_numeric_list(input.machine_max_acceleration_z, "machine_max_acceleration_z", 0.0, 100000000.0,
                            true, 2, result.values, result.error, "Maximum acceleration Z") ||
        !parse_numeric_list(input.machine_max_acceleration_e, "machine_max_acceleration_e", 0.0, 100000000.0,
                            true, 2, result.values, result.error, "Maximum acceleration E") ||
        !parse_numeric_list(input.machine_max_acceleration_extruding, "machine_max_acceleration_extruding", 0.0,
                            100000000.0, true, 2, result.values, result.error, "Extruding acceleration limit") ||
        !parse_numeric_list(input.machine_max_acceleration_retracting, "machine_max_acceleration_retracting", 0.0,
                            100000000.0, true, 2, result.values, result.error, "Retracting acceleration limit") ||
        !parse_numeric_list(input.machine_max_acceleration_travel, "machine_max_acceleration_travel", 0.0,
                            100000000.0, true, 2, result.values, result.error, "Travel acceleration limit") ||
        !parse_numeric_list(input.machine_max_jerk_x, "machine_max_jerk_x", 0.0, 100000.0, true, 2, result.values,
                            result.error, "Maximum jerk X") ||
        !parse_numeric_list(input.machine_max_jerk_y, "machine_max_jerk_y", 0.0, 100000.0, true, 2, result.values,
                            result.error, "Maximum jerk Y") ||
        !parse_numeric_list(input.machine_max_jerk_z, "machine_max_jerk_z", 0.0, 100000.0, true, 2, result.values,
                            result.error, "Maximum jerk Z") ||
        !parse_numeric_list(input.machine_max_jerk_e, "machine_max_jerk_e", 0.0, 100000.0, true, 2, result.values,
                            result.error, "Maximum jerk E"))
        return result;

    if (!input.filament_colour.empty()) {
        std::string color = input.filament_colour;
        while (!color.empty() && std::isspace(static_cast<unsigned char>(color.front())))
            color.erase(color.begin());
        while (!color.empty() && std::isspace(static_cast<unsigned char>(color.back())))
            color.pop_back();
        if (!color.empty() && color.front() != '#')
            color.insert(color.begin(), '#');
        const bool valid_hex = color.size() == 7 && color.front() == '#' &&
                               std::all_of(color.begin() + 1, color.end(),
                                           [](unsigned char c) { return std::isxdigit(c) != 0; });
        if (!valid_hex) {
            result.error = "Filament color must be a 6-digit hex color such as #FFFFFF.";
            return result;
        }
        for (std::size_t index = 1; index < color.size(); ++index)
            color[index] = static_cast<char>(std::toupper(static_cast<unsigned char>(color[index])));
        result.values["filament_colour"] = std::move(color);
    }

    result.ok = true;
    return result;
}

ParsedPrintOverrides parse_print_overrides(const PrintOverrides& values)
{
    using InputField = std::string PrintOverrideInput::*;
    using KeyField   = std::pair<const char*, InputField>;
    static constexpr KeyField fields[]{
        {"layer_height", &PrintOverrideInput::layer_height},
        {"initial_layer_print_height", &PrintOverrideInput::initial_layer_height},
        {"wall_loops", &PrintOverrideInput::wall_loops},
        {"sparse_infill_density", &PrintOverrideInput::infill_density},
        {"enable_support", &PrintOverrideInput::support},
        {"top_shell_layers", &PrintOverrideInput::top_shell_layers},
        {"bottom_shell_layers", &PrintOverrideInput::bottom_shell_layers},
        {"top_shell_thickness", &PrintOverrideInput::top_shell_thickness},
        {"bottom_shell_thickness", &PrintOverrideInput::bottom_shell_thickness},
        {"ensure_vertical_shell_thickness", &PrintOverrideInput::ensure_vertical_shell_thickness},
        {"top_surface_pattern", &PrintOverrideInput::top_surface_pattern},
        {"top_surface_density", &PrintOverrideInput::top_surface_density},
        {"bottom_surface_pattern", &PrintOverrideInput::bottom_surface_pattern},
        {"bottom_surface_density", &PrintOverrideInput::bottom_surface_density},
        {"internal_solid_infill_pattern", &PrintOverrideInput::internal_solid_infill_pattern},
        {"bridge_angle", &PrintOverrideInput::bridge_angle},
        {"top_layer_direction", &PrintOverrideInput::top_layer_direction},
        {"bottom_layer_direction", &PrintOverrideInput::bottom_layer_direction},
        {"fill_multiline", &PrintOverrideInput::fill_multiline},
        {"sparse_infill_strategy", &PrintOverrideInput::sparse_infill_strategy},
        {"sparse_infill_smooth_factor", &PrintOverrideInput::sparse_infill_smooth_factor},
        {"infill_combination", &PrintOverrideInput::infill_combination},
        {"infill_shift_step", &PrintOverrideInput::infill_shift_step},
        {"infill_combination_max_layer_height", &PrintOverrideInput::infill_combination_max_layer_height},
        {"infill_anchor", &PrintOverrideInput::infill_anchor},
        {"infill_anchor_max", &PrintOverrideInput::infill_anchor_max},
        {"infill_wall_overlap", &PrintOverrideInput::infill_wall_overlap},
        {"top_bottom_infill_wall_overlap", &PrintOverrideInput::top_bottom_infill_wall_overlap},
        {"support_threshold_angle", &PrintOverrideInput::support_threshold_angle},
        {"support_type", &PrintOverrideInput::support_type},
        {"support_style", &PrintOverrideInput::support_style},
        {"support_on_build_plate_only", &PrintOverrideInput::support_on_build_plate_only},
        {"support_critical_regions_only", &PrintOverrideInput::support_critical_regions_only},
        {"support_remove_small_overhang", &PrintOverrideInput::support_remove_small_overhang},
        {"support_object_xy_distance", &PrintOverrideInput::support_object_xy_distance},
        {"support_top_z_distance", &PrintOverrideInput::support_top_z_distance},
        {"support_bottom_z_distance", &PrintOverrideInput::support_bottom_z_distance},
        {"support_interface_loop_pattern", &PrintOverrideInput::support_interface_loop_pattern},
        {"support_interface_top_layers", &PrintOverrideInput::support_interface_top_layers},
        {"support_interface_bottom_layers", &PrintOverrideInput::support_interface_bottom_layers},
        {"support_interface_spacing", &PrintOverrideInput::support_interface_spacing},
        {"support_bottom_interface_spacing", &PrintOverrideInput::support_bottom_interface_spacing},
        {"support_base_pattern", &PrintOverrideInput::support_base_pattern},
        {"support_interface_pattern", &PrintOverrideInput::support_interface_pattern},
        {"support_expansion", &PrintOverrideInput::support_expansion},
        {"line_width", &PrintOverrideInput::line_width},
        {"initial_layer_line_width", &PrintOverrideInput::initial_layer_line_width},
        {"outer_wall_line_width", &PrintOverrideInput::outer_wall_line_width},
        {"inner_wall_line_width", &PrintOverrideInput::inner_wall_line_width},
        {"sparse_infill_line_width", &PrintOverrideInput::sparse_infill_line_width},
        {"internal_solid_infill_line_width", &PrintOverrideInput::internal_solid_infill_line_width},
        {"top_surface_line_width", &PrintOverrideInput::top_surface_line_width},
        {"support_line_width", &PrintOverrideInput::support_line_width},
        {"wall_generator", &PrintOverrideInput::wall_generator},
        {"wall_distribution_count", &PrintOverrideInput::wall_distribution_count},
        {"resolution", &PrintOverrideInput::resolution},
        {"slice_closing_radius", &PrintOverrideInput::slice_closing_radius},
        {"xy_contour_compensation", &PrintOverrideInput::xy_contour_compensation},
        {"xy_hole_compensation", &PrintOverrideInput::xy_hole_compensation},
        {"hole_to_polyhole", &PrintOverrideInput::hole_to_polyhole},
        {"wall_transition_length", &PrintOverrideInput::wall_transition_length},
        {"wall_transition_filter_deviation", &PrintOverrideInput::wall_transition_filter_deviation},
        {"wall_transition_angle", &PrintOverrideInput::wall_transition_angle},
        {"enable_arc_fitting", &PrintOverrideInput::enable_arc_fitting},
        {"wall_sequence", &PrintOverrideInput::wall_sequence},
        {"wall_direction", &PrintOverrideInput::wall_direction},
        {"precise_outer_wall", &PrintOverrideInput::precise_outer_wall},
        {"is_infill_first", &PrintOverrideInput::is_infill_first},
        {"first_layer_infill_first", &PrintOverrideInput::first_layer_infill_first},
        {"detect_overhang_wall", &PrintOverrideInput::detect_overhang_wall},
        {"spiral_mode", &PrintOverrideInput::spiral_mode},
        {"spiral_mode_smooth", &PrintOverrideInput::spiral_mode_smooth},
        {"elefant_foot_compensation", &PrintOverrideInput::elefant_foot_compensation},
        {"elefant_foot_compensation_layers", &PrintOverrideInput::elefant_foot_compensation_layers},
        {"detect_thin_wall", &PrintOverrideInput::detect_thin_wall},
        {"only_one_wall_first_layer", &PrintOverrideInput::only_one_wall_first_layer},
        {"only_one_wall_top", &PrintOverrideInput::only_one_wall_top},
        {"only_one_wall_bottom", &PrintOverrideInput::only_one_wall_bottom},
        {"reduce_crossing_wall", &PrintOverrideInput::reduce_crossing_wall},
        {"max_travel_detour_distance", &PrintOverrideInput::max_travel_detour_distance},
        {"infill_direction", &PrintOverrideInput::infill_direction},
        {"solid_infill_direction", &PrintOverrideInput::solid_infill_direction},
        {"sparse_infill_pattern", &PrintOverrideInput::sparse_infill_pattern},
        {"ironing_type", &PrintOverrideInput::ironing_type},
        {"ironing_pattern", &PrintOverrideInput::ironing_pattern},
        {"ironing_flow", &PrintOverrideInput::ironing_flow},
        {"ironing_spacing", &PrintOverrideInput::ironing_spacing},
        {"ironing_inset", &PrintOverrideInput::ironing_inset},
        {"ironing_speed", &PrintOverrideInput::ironing_speed},
        {"ironing_angle", &PrintOverrideInput::ironing_angle},
        {"ironing_angle_fixed", &PrintOverrideInput::ironing_angle_fixed},
        {"ironing_expansion", &PrintOverrideInput::ironing_expansion},
        {"seam_position", &PrintOverrideInput::seam_position},
        {"staggered_inner_seams", &PrintOverrideInput::staggered_inner_seams},
        {"seam_gap", &PrintOverrideInput::seam_gap},
        {"seam_slope_type", &PrintOverrideInput::seam_slope_type},
        {"seam_slope_conditional", &PrintOverrideInput::seam_slope_conditional},
        {"scarf_angle_threshold", &PrintOverrideInput::scarf_angle_threshold},
        {"scarf_overhang_threshold", &PrintOverrideInput::scarf_overhang_threshold},
        {"scarf_joint_speed", &PrintOverrideInput::scarf_joint_speed},
        {"scarf_joint_flow_ratio", &PrintOverrideInput::scarf_joint_flow_ratio},
        {"seam_slope_start_height", &PrintOverrideInput::seam_slope_start_height},
        {"role_based_wipe_speed", &PrintOverrideInput::role_based_wipe_speed},
        {"wipe_on_loops", &PrintOverrideInput::wipe_on_loops},
        {"initial_layer_speed", &PrintOverrideInput::initial_layer_speed},
        {"initial_layer_infill_speed", &PrintOverrideInput::initial_layer_infill_speed},
        {"initial_layer_travel_speed", &PrintOverrideInput::initial_layer_travel_speed},
        {"outer_wall_speed", &PrintOverrideInput::outer_wall_speed},
        {"inner_wall_speed", &PrintOverrideInput::inner_wall_speed},
        {"small_perimeter_speed", &PrintOverrideInput::small_perimeter_speed},
        {"sparse_infill_speed", &PrintOverrideInput::sparse_infill_speed},
        {"internal_solid_infill_speed", &PrintOverrideInput::internal_solid_infill_speed},
        {"top_surface_speed", &PrintOverrideInput::top_surface_speed},
        {"enable_overhang_speed", &PrintOverrideInput::enable_overhang_speed},
        {"slowdown_for_curled_perimeters", &PrintOverrideInput::slowdown_for_curled_perimeters},
        {"allow_overhang_speedup", &PrintOverrideInput::allow_overhang_speedup},
        {"overhang_0_4_speed", &PrintOverrideInput::overhang_0_4_speed},
        {"overhang_1_4_speed", &PrintOverrideInput::overhang_1_4_speed},
        {"overhang_2_4_speed", &PrintOverrideInput::overhang_2_4_speed},
        {"overhang_3_4_speed", &PrintOverrideInput::overhang_3_4_speed},
        {"overhang_4_4_speed", &PrintOverrideInput::overhang_4_4_speed},
        {"overhang_totally_speed", &PrintOverrideInput::overhang_totally_speed},
        {"internal_bridge_speed", &PrintOverrideInput::internal_bridge_speed},
        {"bridge_speed", &PrintOverrideInput::bridge_speed},
        {"wave_bridge_speed", &PrintOverrideInput::wave_bridge_speed},
        {"gap_infill_speed", &PrintOverrideInput::gap_infill_speed},
        {"support_speed", &PrintOverrideInput::support_speed},
        {"support_interface_speed", &PrintOverrideInput::support_interface_speed},
        {"small_support_perimeter_speed", &PrintOverrideInput::small_support_perimeter_speed},
        {"travel_speed", &PrintOverrideInput::travel_speed},
        {"print_sequence", &PrintOverrideInput::print_sequence},
        {"print_order", &PrintOverrideInput::print_order},
        {"default_acceleration", &PrintOverrideInput::default_acceleration},
        {"travel_acceleration", &PrintOverrideInput::travel_acceleration},
        {"initial_layer_travel_acceleration", &PrintOverrideInput::initial_layer_travel_acceleration},
        {"bridge_acceleration", &PrintOverrideInput::bridge_acceleration},
        {"top_surface_acceleration", &PrintOverrideInput::top_surface_acceleration},
        {"outer_wall_acceleration", &PrintOverrideInput::outer_wall_acceleration},
        {"inner_wall_acceleration", &PrintOverrideInput::inner_wall_acceleration},
        {"sparse_infill_acceleration", &PrintOverrideInput::sparse_infill_acceleration},
        {"internal_solid_infill_acceleration", &PrintOverrideInput::internal_solid_infill_acceleration},
        {"initial_layer_acceleration", &PrintOverrideInput::initial_layer_acceleration},
        {"accel_to_decel_enable", &PrintOverrideInput::accel_to_decel_enable},
        {"accel_to_decel_factor", &PrintOverrideInput::accel_to_decel_factor},
        {"default_jerk", &PrintOverrideInput::default_jerk},
        {"default_junction_deviation", &PrintOverrideInput::default_junction_deviation},
        {"outer_wall_jerk", &PrintOverrideInput::outer_wall_jerk},
        {"inner_wall_jerk", &PrintOverrideInput::inner_wall_jerk},
        {"top_surface_jerk", &PrintOverrideInput::top_surface_jerk},
        {"infill_jerk", &PrintOverrideInput::infill_jerk},
        {"initial_layer_jerk", &PrintOverrideInput::initial_layer_jerk},
        {"travel_jerk", &PrintOverrideInput::travel_jerk},
        {"initial_layer_travel_jerk", &PrintOverrideInput::initial_layer_travel_jerk},
        {"brim_type", &PrintOverrideInput::brim_type},
        {"brim_width", &PrintOverrideInput::brim_width},
        {"brim_object_gap", &PrintOverrideInput::brim_object_gap},
        {"brim_flow_ratio", &PrintOverrideInput::brim_flow_ratio},
        {"brim_use_efc_outline", &PrintOverrideInput::brim_use_efc_outline},
        {"combine_brims", &PrintOverrideInput::combine_brims},
        {"brim_ears", &PrintOverrideInput::brim_ears},
        {"brim_ears_max_angle", &PrintOverrideInput::brim_ears_max_angle},
        {"brim_ears_detection_length", &PrintOverrideInput::brim_ears_detection_length},
        {"brim_ears_outer_only", &PrintOverrideInput::brim_ears_outer_only},
        {"skirt_loops", &PrintOverrideInput::skirt_loops},
        {"skirt_distance", &PrintOverrideInput::skirt_distance},
        {"skirt_height", &PrintOverrideInput::skirt_height},
        {"skirt_speed", &PrintOverrideInput::skirt_speed},
        {"min_skirt_length", &PrintOverrideInput::min_skirt_length},
        {"skirt_type", &PrintOverrideInput::skirt_type},
        {"draft_shield", &PrintOverrideInput::draft_shield},
        {"single_loop_draft_shield", &PrintOverrideInput::single_loop_draft_shield},
        {"nozzle_temperature", &PrintOverrideInput::nozzle_temperature},
        {"nozzle_temperature_initial_layer", &PrintOverrideInput::nozzle_temperature_initial_layer},
        {"supertack_plate_temp", &PrintOverrideInput::supertack_plate_temp},
        {"supertack_plate_temp_initial_layer", &PrintOverrideInput::supertack_plate_temp_initial_layer},
        {"cool_plate_temp", &PrintOverrideInput::cool_plate_temp},
        {"cool_plate_temp_initial_layer", &PrintOverrideInput::cool_plate_temp_initial_layer},
        {"textured_cool_plate_temp", &PrintOverrideInput::textured_cool_plate_temp},
        {"textured_cool_plate_temp_initial_layer", &PrintOverrideInput::textured_cool_plate_temp_initial_layer},
        {"eng_plate_temp", &PrintOverrideInput::eng_plate_temp},
        {"eng_plate_temp_initial_layer", &PrintOverrideInput::eng_plate_temp_initial_layer},
        {"hot_plate_temp", &PrintOverrideInput::hot_plate_temp},
        {"hot_plate_temp_initial_layer", &PrintOverrideInput::hot_plate_temp_initial_layer},
        {"textured_plate_temp", &PrintOverrideInput::textured_plate_temp},
        {"textured_plate_temp_initial_layer", &PrintOverrideInput::textured_plate_temp_initial_layer},
        {"chamber_temperature", &PrintOverrideInput::chamber_temperature},
        {"chamber_minimal_temperature", &PrintOverrideInput::chamber_minimal_temperature},
        {"filament_flow_ratio", &PrintOverrideInput::filament_flow_ratio},
        {"enable_pressure_advance", &PrintOverrideInput::enable_pressure_advance},
        {"pressure_advance", &PrintOverrideInput::pressure_advance},
        {"print_flow_ratio", &PrintOverrideInput::print_flow_ratio},
        {"set_other_flow_ratios", &PrintOverrideInput::set_other_flow_ratios},
        {"first_layer_flow_ratio", &PrintOverrideInput::first_layer_flow_ratio},
        {"outer_wall_flow_ratio", &PrintOverrideInput::outer_wall_flow_ratio},
        {"inner_wall_flow_ratio", &PrintOverrideInput::inner_wall_flow_ratio},
        {"overhang_flow_ratio", &PrintOverrideInput::overhang_flow_ratio},
        {"sparse_infill_flow_ratio", &PrintOverrideInput::sparse_infill_flow_ratio},
        {"internal_solid_infill_flow_ratio", &PrintOverrideInput::internal_solid_infill_flow_ratio},
        {"top_solid_infill_flow_ratio", &PrintOverrideInput::top_solid_infill_flow_ratio},
        {"bottom_solid_infill_flow_ratio", &PrintOverrideInput::bottom_solid_infill_flow_ratio},
        {"gap_fill_flow_ratio", &PrintOverrideInput::gap_fill_flow_ratio},
        {"support_flow_ratio", &PrintOverrideInput::support_flow_ratio},
        {"support_interface_flow_ratio", &PrintOverrideInput::support_interface_flow_ratio},
        {"bridge_flow", &PrintOverrideInput::bridge_flow},
        {"internal_bridge_flow", &PrintOverrideInput::internal_bridge_flow},
        {"internal_bridge_angle", &PrintOverrideInput::internal_bridge_angle},
        {"relative_bridge_angle", &PrintOverrideInput::relative_bridge_angle},
        {"bridge_density", &PrintOverrideInput::bridge_density},
        {"internal_bridge_density", &PrintOverrideInput::internal_bridge_density},
        {"bridge_line_width", &PrintOverrideInput::bridge_line_width},
        {"thick_bridges", &PrintOverrideInput::thick_bridges},
        {"thick_internal_bridges", &PrintOverrideInput::thick_internal_bridges},
        {"enable_extra_bridge_layer", &PrintOverrideInput::enable_extra_bridge_layer},
        {"dont_filter_internal_bridges", &PrintOverrideInput::dont_filter_internal_bridges},
        {"bridge_no_support", &PrintOverrideInput::bridge_no_support},
        {"max_bridge_length", &PrintOverrideInput::max_bridge_length},
        {"filament_max_volumetric_speed", &PrintOverrideInput::max_volumetric_speed},
        {"fan_min_speed", &PrintOverrideInput::fan_min_speed},
        {"fan_max_speed", &PrintOverrideInput::fan_max_speed},
        {"close_fan_the_first_x_layers", &PrintOverrideInput::close_fan_layers},
        {"full_fan_speed_layer", &PrintOverrideInput::full_fan_speed_layer},
        {"slow_down_layer_time", &PrintOverrideInput::slow_down_layer_time},
        {"slow_down_for_layer_cooling", &PrintOverrideInput::slow_down_for_layer_cooling},
        {"fan_cooling_layer_time", &PrintOverrideInput::fan_cooling_layer_time},
        {"slow_down_layers", &PrintOverrideInput::slow_down_layers},
        {"slow_down_min_speed", &PrintOverrideInput::slow_down_min_speed},
        {"reduce_fan_stop_start_freq", &PrintOverrideInput::reduce_fan_stop_start_freq},
        {"dont_slow_down_outer_wall", &PrintOverrideInput::dont_slow_down_outer_wall},
        {"overhang_fan_speed", &PrintOverrideInput::overhang_fan_speed},
        {"initial_layer_fan_speed", &PrintOverrideInput::initial_layer_fan_speed},
        {"support_material_interface_fan_speed", &PrintOverrideInput::support_material_interface_fan_speed},
        {"internal_bridge_fan_speed", &PrintOverrideInput::internal_bridge_fan_speed},
        {"ironing_fan_speed", &PrintOverrideInput::ironing_fan_speed},
        {"auxiliary_fan", &PrintOverrideInput::auxiliary_fan},
        {"additional_cooling_fan_speed", &PrintOverrideInput::additional_cooling_fan_speed},
        {"fan_speedup_time", &PrintOverrideInput::fan_speedup_time},
        {"fan_speedup_overhangs", &PrintOverrideInput::fan_speedup_overhangs},
        {"fan_kickstart", &PrintOverrideInput::fan_kickstart},
        {"retraction_length", &PrintOverrideInput::retraction_length},
        {"retraction_speed", &PrintOverrideInput::retraction_speed},
        {"retract_when_changing_layer", &PrintOverrideInput::retract_when_changing_layer},
        {"z_hop", &PrintOverrideInput::z_hop},
        {"z_hop_types", &PrintOverrideInput::z_hop_types},
        {"retract_lift_above", &PrintOverrideInput::retract_lift_above},
        {"retract_lift_below", &PrintOverrideInput::retract_lift_below},
        {"wipe", &PrintOverrideInput::wipe},
        {"wipe_distance", &PrintOverrideInput::wipe_distance},
        {"wipe_speed", &PrintOverrideInput::wipe_speed},
        {"retract_restart_extra", &PrintOverrideInput::retract_restart_extra},
        {"nozzle_diameter", &PrintOverrideInput::nozzle_diameter},
        {"printable_height", &PrintOverrideInput::printable_height},
        {"z_offset", &PrintOverrideInput::z_offset},
        {"gcode_flavor", &PrintOverrideInput::gcode_flavor},
        {"use_relative_e_distances", &PrintOverrideInput::use_relative_e_distances},
        {"use_firmware_retraction", &PrintOverrideInput::use_firmware_retraction},
        {"gcode_skip_config_block", &PrintOverrideInput::gcode_skip_config_block},
        {"machine_max_speed_x", &PrintOverrideInput::machine_max_speed_x},
        {"machine_max_speed_y", &PrintOverrideInput::machine_max_speed_y},
        {"machine_max_speed_z", &PrintOverrideInput::machine_max_speed_z},
        {"machine_max_speed_e", &PrintOverrideInput::machine_max_speed_e},
        {"machine_max_acceleration_x", &PrintOverrideInput::machine_max_acceleration_x},
        {"machine_max_acceleration_y", &PrintOverrideInput::machine_max_acceleration_y},
        {"machine_max_acceleration_z", &PrintOverrideInput::machine_max_acceleration_z},
        {"machine_max_acceleration_e", &PrintOverrideInput::machine_max_acceleration_e},
        {"machine_max_acceleration_extruding", &PrintOverrideInput::machine_max_acceleration_extruding},
        {"machine_max_acceleration_retracting", &PrintOverrideInput::machine_max_acceleration_retracting},
        {"machine_max_acceleration_travel", &PrintOverrideInput::machine_max_acceleration_travel},
        {"machine_max_jerk_x", &PrintOverrideInput::machine_max_jerk_x},
        {"machine_max_jerk_y", &PrintOverrideInput::machine_max_jerk_y},
        {"machine_max_jerk_z", &PrintOverrideInput::machine_max_jerk_z},
        {"machine_max_jerk_e", &PrintOverrideInput::machine_max_jerk_e},
        {"machine_start_gcode", &PrintOverrideInput::machine_start_gcode},
        {"machine_end_gcode", &PrintOverrideInput::machine_end_gcode},
        {"printing_by_object_gcode", &PrintOverrideInput::printing_by_object_gcode},
        {"change_filament_gcode", &PrintOverrideInput::change_filament_gcode},
        {"before_layer_change_gcode", &PrintOverrideInput::before_layer_change_gcode},
        {"layer_change_gcode", &PrintOverrideInput::layer_change_gcode},
        {"process_change_extrusion_role_gcode", &PrintOverrideInput::process_change_extrusion_role_gcode},
        {"change_extrusion_role_gcode", &PrintOverrideInput::change_extrusion_role_gcode},
        {"filament_colour", &PrintOverrideInput::filament_colour},
    };

    PrintOverrideInput input;
    for (const auto& [key, value] : values) {
        const auto found = std::find_if(std::begin(fields), std::end(fields), [&](const KeyField& field) {
            return key == field.first;
        });
        if (found == std::end(fields)) {
            ParsedPrintOverrides result;
            result.error = "Unknown print override: " + key + ".";
            return result;
        }
        input.*found->second = value;
    }
    return parse_print_overrides(input);
}

} // namespace orca::web
