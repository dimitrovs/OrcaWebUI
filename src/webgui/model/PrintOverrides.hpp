#pragma once

#include "ProjectSettings.hpp"

#include <string>
#include <string_view>

namespace orca::web {

inline constexpr const char* supported_print_override_keys[]{
    "layer_height",
    "initial_layer_print_height",
    "wall_loops",
    "sparse_infill_density",
    "enable_support",
    "top_shell_layers",
    "bottom_shell_layers",
    "top_shell_thickness",
    "bottom_shell_thickness",
    "ensure_vertical_shell_thickness",
    "top_surface_pattern",
    "top_surface_density",
    "bottom_surface_pattern",
    "bottom_surface_density",
    "internal_solid_infill_pattern",
    "bridge_angle",
    "top_layer_direction",
    "bottom_layer_direction",
    "fill_multiline",
    "sparse_infill_strategy",
    "sparse_infill_smooth_factor",
    "infill_combination",
    "infill_shift_step",
    "infill_combination_max_layer_height",
    "infill_anchor",
    "infill_anchor_max",
    "infill_wall_overlap",
    "top_bottom_infill_wall_overlap",
    "support_threshold_angle",
    "support_type",
    "support_style",
    "support_on_build_plate_only",
    "support_critical_regions_only",
    "support_remove_small_overhang",
    "support_object_xy_distance",
    "support_top_z_distance",
    "support_bottom_z_distance",
    "support_interface_loop_pattern",
    "support_interface_top_layers",
    "support_interface_bottom_layers",
    "support_interface_spacing",
    "support_bottom_interface_spacing",
    "support_base_pattern",
    "support_interface_pattern",
    "support_expansion",
    "line_width",
    "initial_layer_line_width",
    "outer_wall_line_width",
    "inner_wall_line_width",
    "sparse_infill_line_width",
    "internal_solid_infill_line_width",
    "top_surface_line_width",
    "support_line_width",
    "wall_generator",
    "wall_distribution_count",
    "resolution",
    "slice_closing_radius",
    "xy_contour_compensation",
    "xy_hole_compensation",
    "hole_to_polyhole",
    "wall_transition_length",
    "wall_transition_filter_deviation",
    "wall_transition_angle",
    "enable_arc_fitting",
    "detect_overhang_wall",
    "wall_sequence",
    "wall_direction",
    "precise_outer_wall",
    "is_infill_first",
    "first_layer_infill_first",
    "spiral_mode",
    "spiral_mode_smooth",
    "elefant_foot_compensation",
    "elefant_foot_compensation_layers",
    "detect_thin_wall",
    "only_one_wall_first_layer",
    "only_one_wall_top",
    "only_one_wall_bottom",
    "reduce_crossing_wall",
    "max_travel_detour_distance",
    "infill_direction",
    "solid_infill_direction",
    "sparse_infill_pattern",
    "ironing_type",
    "ironing_pattern",
    "ironing_flow",
    "ironing_spacing",
    "ironing_inset",
    "ironing_speed",
    "ironing_angle",
    "ironing_angle_fixed",
    "ironing_expansion",
    "seam_position",
    "staggered_inner_seams",
    "seam_gap",
    "seam_slope_type",
    "seam_slope_conditional",
    "scarf_angle_threshold",
    "scarf_overhang_threshold",
    "scarf_joint_speed",
    "scarf_joint_flow_ratio",
    "seam_slope_start_height",
    "role_based_wipe_speed",
    "wipe_on_loops",
    "initial_layer_speed",
    "initial_layer_infill_speed",
    "initial_layer_travel_speed",
    "outer_wall_speed",
    "inner_wall_speed",
    "small_perimeter_speed",
    "sparse_infill_speed",
    "internal_solid_infill_speed",
    "top_surface_speed",
    "enable_overhang_speed",
    "slowdown_for_curled_perimeters",
    "allow_overhang_speedup",
    "overhang_0_4_speed",
    "overhang_1_4_speed",
    "overhang_2_4_speed",
    "overhang_3_4_speed",
    "overhang_4_4_speed",
    "overhang_totally_speed",
    "internal_bridge_speed",
    "bridge_speed",
    "wave_bridge_speed",
    "gap_infill_speed",
    "support_speed",
    "support_interface_speed",
    "small_support_perimeter_speed",
    "travel_speed",
    "print_sequence",
    "print_order",
    "default_acceleration",
    "travel_acceleration",
    "initial_layer_travel_acceleration",
    "bridge_acceleration",
    "top_surface_acceleration",
    "outer_wall_acceleration",
    "inner_wall_acceleration",
    "sparse_infill_acceleration",
    "internal_solid_infill_acceleration",
    "initial_layer_acceleration",
    "accel_to_decel_enable",
    "accel_to_decel_factor",
    "default_jerk",
    "default_junction_deviation",
    "outer_wall_jerk",
    "inner_wall_jerk",
    "top_surface_jerk",
    "infill_jerk",
    "initial_layer_jerk",
    "travel_jerk",
    "initial_layer_travel_jerk",
    "brim_type",
    "brim_width",
    "brim_object_gap",
    "brim_flow_ratio",
    "brim_use_efc_outline",
    "combine_brims",
    "brim_ears",
    "brim_ears_max_angle",
    "brim_ears_detection_length",
    "brim_ears_outer_only",
    "skirt_loops",
    "skirt_distance",
    "skirt_height",
    "skirt_speed",
    "min_skirt_length",
    "skirt_type",
    "draft_shield",
    "single_loop_draft_shield",
    "nozzle_temperature",
    "nozzle_temperature_initial_layer",
    "supertack_plate_temp",
    "supertack_plate_temp_initial_layer",
    "cool_plate_temp",
    "cool_plate_temp_initial_layer",
    "textured_cool_plate_temp",
    "textured_cool_plate_temp_initial_layer",
    "eng_plate_temp",
    "eng_plate_temp_initial_layer",
    "hot_plate_temp",
    "hot_plate_temp_initial_layer",
    "textured_plate_temp",
    "textured_plate_temp_initial_layer",
    "chamber_temperature",
    "chamber_minimal_temperature",
    "filament_flow_ratio",
    "enable_pressure_advance",
    "pressure_advance",
    "print_flow_ratio",
    "set_other_flow_ratios",
    "first_layer_flow_ratio",
    "outer_wall_flow_ratio",
    "inner_wall_flow_ratio",
    "overhang_flow_ratio",
    "sparse_infill_flow_ratio",
    "internal_solid_infill_flow_ratio",
    "top_solid_infill_flow_ratio",
    "bottom_solid_infill_flow_ratio",
    "gap_fill_flow_ratio",
    "support_flow_ratio",
    "support_interface_flow_ratio",
    "bridge_flow",
    "internal_bridge_flow",
    "internal_bridge_angle",
    "relative_bridge_angle",
    "bridge_density",
    "internal_bridge_density",
    "bridge_line_width",
    "thick_bridges",
    "thick_internal_bridges",
    "enable_extra_bridge_layer",
    "dont_filter_internal_bridges",
    "bridge_no_support",
    "max_bridge_length",
    "filament_max_volumetric_speed",
    "fan_min_speed",
    "fan_max_speed",
    "close_fan_the_first_x_layers",
    "full_fan_speed_layer",
    "slow_down_layer_time",
    "slow_down_for_layer_cooling",
    "fan_cooling_layer_time",
    "slow_down_layers",
    "slow_down_min_speed",
    "reduce_fan_stop_start_freq",
    "dont_slow_down_outer_wall",
    "overhang_fan_speed",
    "initial_layer_fan_speed",
    "support_material_interface_fan_speed",
    "internal_bridge_fan_speed",
    "ironing_fan_speed",
    "auxiliary_fan",
    "additional_cooling_fan_speed",
    "fan_speedup_time",
    "fan_speedup_overhangs",
    "fan_kickstart",
    "retraction_length",
    "retraction_speed",
    "retract_when_changing_layer",
    "z_hop",
    "z_hop_types",
    "retract_lift_above",
    "retract_lift_below",
    "wipe",
    "wipe_distance",
    "wipe_speed",
    "retract_restart_extra",
    "nozzle_diameter",
    "printable_height",
    "z_offset",
    "gcode_flavor",
    "use_relative_e_distances",
    "use_firmware_retraction",
    "gcode_skip_config_block",
    "machine_max_speed_x",
    "machine_max_speed_y",
    "machine_max_speed_z",
    "machine_max_speed_e",
    "machine_max_acceleration_x",
    "machine_max_acceleration_y",
    "machine_max_acceleration_z",
    "machine_max_acceleration_e",
    "machine_max_acceleration_extruding",
    "machine_max_acceleration_retracting",
    "machine_max_acceleration_travel",
    "machine_max_jerk_x",
    "machine_max_jerk_y",
    "machine_max_jerk_z",
    "machine_max_jerk_e",
    "machine_start_gcode",
    "machine_end_gcode",
    "printing_by_object_gcode",
    "change_filament_gcode",
    "before_layer_change_gcode",
    "layer_change_gcode",
    "process_change_extrusion_role_gcode",
    "change_extrusion_role_gcode",
    "filament_colour",
};

// Portable print overrides that OrcaSlicer stores per filament in a resolved
// FFF configuration. These can be shared by every slot or overridden on an
// individual slot; other supported process and machine overrides remain shared.
inline constexpr const char* supported_filament_override_keys[]{
    "additional_cooling_fan_speed",
    "chamber_minimal_temperature",
    "chamber_temperature",
    "close_fan_the_first_x_layers",
    "cool_plate_temp",
    "cool_plate_temp_initial_layer",
    "dont_slow_down_outer_wall",
    "eng_plate_temp",
    "eng_plate_temp_initial_layer",
    "fan_cooling_layer_time",
    "fan_max_speed",
    "fan_min_speed",
    "filament_colour",
    "filament_flow_ratio",
    "filament_max_volumetric_speed",
    "full_fan_speed_layer",
    "hot_plate_temp",
    "hot_plate_temp_initial_layer",
    "internal_bridge_fan_speed",
    "ironing_fan_speed",
    "nozzle_temperature",
    "nozzle_temperature_initial_layer",
    "overhang_fan_speed",
    "reduce_fan_stop_start_freq",
    "slow_down_for_layer_cooling",
    "slow_down_layer_time",
    "slow_down_min_speed",
    "supertack_plate_temp",
    "supertack_plate_temp_initial_layer",
    "support_material_interface_fan_speed",
    "textured_cool_plate_temp",
    "textured_cool_plate_temp_initial_layer",
    "textured_plate_temp",
    "textured_plate_temp_initial_layer",
};

inline bool is_filament_slot_override_key(std::string_view key)
{
    for (const char* supported : supported_filament_override_keys) {
        if (key == supported)
            return true;
    }
    return false;
}

struct PrintOverrideInput
{
    std::string layer_height;
    std::string initial_layer_height;
    std::string wall_loops;
    std::string infill_density;
    std::string support; // empty follows profile, otherwise "true" or "false"
    std::string top_shell_layers;
    std::string bottom_shell_layers;
    std::string top_shell_thickness;
    std::string bottom_shell_thickness;
    std::string ensure_vertical_shell_thickness;
    std::string top_surface_pattern;
    std::string top_surface_density;
    std::string bottom_surface_pattern;
    std::string bottom_surface_density;
    std::string internal_solid_infill_pattern;
    std::string bridge_angle;
    std::string top_layer_direction;
    std::string bottom_layer_direction;
    std::string fill_multiline;
    std::string sparse_infill_strategy;
    std::string sparse_infill_smooth_factor;
    std::string infill_combination;
    std::string infill_shift_step;
    std::string infill_combination_max_layer_height;
    std::string infill_anchor;
    std::string infill_anchor_max;
    std::string infill_wall_overlap;
    std::string top_bottom_infill_wall_overlap;
    std::string support_threshold_angle;
    std::string support_type;
    std::string support_style;
    std::string support_on_build_plate_only;
    std::string support_critical_regions_only;
    std::string support_remove_small_overhang;
    std::string support_object_xy_distance;
    std::string support_top_z_distance;
    std::string support_bottom_z_distance;
    std::string support_interface_loop_pattern;
    std::string support_interface_top_layers;
    std::string support_interface_bottom_layers;
    std::string support_interface_spacing;
    std::string support_bottom_interface_spacing;
    std::string support_base_pattern;
    std::string support_interface_pattern;
    std::string support_expansion;
    std::string line_width;
    std::string initial_layer_line_width;
    std::string outer_wall_line_width;
    std::string inner_wall_line_width;
    std::string sparse_infill_line_width;
    std::string internal_solid_infill_line_width;
    std::string top_surface_line_width;
    std::string support_line_width;
    std::string wall_generator;
    std::string wall_distribution_count;
    std::string resolution;
    std::string slice_closing_radius;
    std::string xy_contour_compensation;
    std::string xy_hole_compensation;
    std::string hole_to_polyhole;
    std::string wall_transition_length;
    std::string wall_transition_filter_deviation;
    std::string wall_transition_angle;
    std::string enable_arc_fitting;
    std::string detect_overhang_wall;
    std::string wall_sequence;
    std::string wall_direction;
    std::string precise_outer_wall;
    std::string is_infill_first;
    std::string first_layer_infill_first;
    std::string spiral_mode;
    std::string spiral_mode_smooth;
    std::string elefant_foot_compensation;
    std::string elefant_foot_compensation_layers;
    std::string detect_thin_wall;
    std::string only_one_wall_first_layer;
    std::string only_one_wall_top;
    std::string only_one_wall_bottom;
    std::string reduce_crossing_wall;
    std::string max_travel_detour_distance;
    std::string infill_direction;
    std::string solid_infill_direction;
    std::string sparse_infill_pattern;
    std::string ironing_type;
    std::string ironing_pattern;
    std::string ironing_flow;
    std::string ironing_spacing;
    std::string ironing_inset;
    std::string ironing_speed;
    std::string ironing_angle;
    std::string ironing_angle_fixed;
    std::string ironing_expansion;
    std::string seam_position;
    std::string staggered_inner_seams;
    std::string seam_gap;
    std::string seam_slope_type;
    std::string seam_slope_conditional;
    std::string scarf_angle_threshold;
    std::string scarf_overhang_threshold;
    std::string scarf_joint_speed;
    std::string scarf_joint_flow_ratio;
    std::string seam_slope_start_height;
    std::string role_based_wipe_speed;
    std::string wipe_on_loops;
    std::string initial_layer_speed;
    std::string initial_layer_infill_speed;
    std::string initial_layer_travel_speed;
    std::string outer_wall_speed;
    std::string inner_wall_speed;
    std::string small_perimeter_speed;
    std::string sparse_infill_speed;
    std::string internal_solid_infill_speed;
    std::string top_surface_speed;
    std::string enable_overhang_speed;
    std::string slowdown_for_curled_perimeters;
    std::string allow_overhang_speedup;
    std::string overhang_0_4_speed;
    std::string overhang_1_4_speed;
    std::string overhang_2_4_speed;
    std::string overhang_3_4_speed;
    std::string overhang_4_4_speed;
    std::string overhang_totally_speed;
    std::string internal_bridge_speed;
    std::string bridge_speed;
    std::string wave_bridge_speed;
    std::string gap_infill_speed;
    std::string support_speed;
    std::string support_interface_speed;
    std::string small_support_perimeter_speed;
    std::string travel_speed;
    std::string print_sequence;
    std::string print_order;
    std::string default_acceleration;
    std::string travel_acceleration;
    std::string initial_layer_travel_acceleration;
    std::string bridge_acceleration;
    std::string top_surface_acceleration;
    std::string outer_wall_acceleration;
    std::string inner_wall_acceleration;
    std::string sparse_infill_acceleration;
    std::string internal_solid_infill_acceleration;
    std::string initial_layer_acceleration;
    std::string accel_to_decel_enable;
    std::string accel_to_decel_factor;
    std::string default_jerk;
    std::string default_junction_deviation;
    std::string outer_wall_jerk;
    std::string inner_wall_jerk;
    std::string top_surface_jerk;
    std::string infill_jerk;
    std::string initial_layer_jerk;
    std::string travel_jerk;
    std::string initial_layer_travel_jerk;
    std::string brim_type;
    std::string brim_width;
    std::string brim_object_gap;
    std::string brim_flow_ratio;
    std::string brim_use_efc_outline;
    std::string combine_brims;
    std::string brim_ears;
    std::string brim_ears_max_angle;
    std::string brim_ears_detection_length;
    std::string brim_ears_outer_only;
    std::string skirt_loops;
    std::string skirt_distance;
    std::string skirt_height;
    std::string skirt_speed;
    std::string min_skirt_length;
    std::string skirt_type;
    std::string draft_shield;
    std::string single_loop_draft_shield;
    std::string nozzle_temperature;
    std::string nozzle_temperature_initial_layer;
    std::string supertack_plate_temp;
    std::string supertack_plate_temp_initial_layer;
    std::string cool_plate_temp;
    std::string cool_plate_temp_initial_layer;
    std::string textured_cool_plate_temp;
    std::string textured_cool_plate_temp_initial_layer;
    std::string eng_plate_temp;
    std::string eng_plate_temp_initial_layer;
    std::string hot_plate_temp;
    std::string hot_plate_temp_initial_layer;
    std::string textured_plate_temp;
    std::string textured_plate_temp_initial_layer;
    std::string chamber_temperature;
    std::string chamber_minimal_temperature;
    std::string filament_flow_ratio;
    std::string enable_pressure_advance;
    std::string pressure_advance;
    std::string print_flow_ratio;
    std::string set_other_flow_ratios;
    std::string first_layer_flow_ratio;
    std::string outer_wall_flow_ratio;
    std::string inner_wall_flow_ratio;
    std::string overhang_flow_ratio;
    std::string sparse_infill_flow_ratio;
    std::string internal_solid_infill_flow_ratio;
    std::string top_solid_infill_flow_ratio;
    std::string bottom_solid_infill_flow_ratio;
    std::string gap_fill_flow_ratio;
    std::string support_flow_ratio;
    std::string support_interface_flow_ratio;
    std::string bridge_flow;
    std::string internal_bridge_flow;
    std::string internal_bridge_angle;
    std::string relative_bridge_angle;
    std::string bridge_density;
    std::string internal_bridge_density;
    std::string bridge_line_width;
    std::string thick_bridges;
    std::string thick_internal_bridges;
    std::string enable_extra_bridge_layer;
    std::string dont_filter_internal_bridges;
    std::string bridge_no_support;
    std::string max_bridge_length;
    std::string max_volumetric_speed;
    std::string fan_min_speed;
    std::string fan_max_speed;
    std::string close_fan_layers;
    std::string full_fan_speed_layer;
    std::string slow_down_layer_time;
    std::string slow_down_for_layer_cooling;
    std::string fan_cooling_layer_time;
    std::string slow_down_layers;
    std::string slow_down_min_speed;
    std::string reduce_fan_stop_start_freq;
    std::string dont_slow_down_outer_wall;
    std::string overhang_fan_speed;
    std::string initial_layer_fan_speed;
    std::string support_material_interface_fan_speed;
    std::string internal_bridge_fan_speed;
    std::string ironing_fan_speed;
    std::string auxiliary_fan;
    std::string additional_cooling_fan_speed;
    std::string fan_speedup_time;
    std::string fan_speedup_overhangs;
    std::string fan_kickstart;
    std::string retraction_length;
    std::string retraction_speed;
    std::string retract_when_changing_layer;
    std::string z_hop;
    std::string z_hop_types;
    std::string retract_lift_above;
    std::string retract_lift_below;
    std::string wipe;
    std::string wipe_distance;
    std::string wipe_speed;
    std::string retract_restart_extra;
    std::string nozzle_diameter;
    std::string printable_height;
    std::string z_offset;
    std::string gcode_flavor;
    std::string use_relative_e_distances;
    std::string use_firmware_retraction;
    std::string gcode_skip_config_block;
    std::string machine_max_speed_x;
    std::string machine_max_speed_y;
    std::string machine_max_speed_z;
    std::string machine_max_speed_e;
    std::string machine_max_acceleration_x;
    std::string machine_max_acceleration_y;
    std::string machine_max_acceleration_z;
    std::string machine_max_acceleration_e;
    std::string machine_max_acceleration_extruding;
    std::string machine_max_acceleration_retracting;
    std::string machine_max_acceleration_travel;
    std::string machine_max_jerk_x;
    std::string machine_max_jerk_y;
    std::string machine_max_jerk_z;
    std::string machine_max_jerk_e;
    std::string machine_start_gcode;
    std::string machine_end_gcode;
    std::string printing_by_object_gcode;
    std::string change_filament_gcode;
    std::string before_layer_change_gcode;
    std::string layer_change_gcode;
    std::string process_change_extrusion_role_gcode;
    std::string change_extrusion_role_gcode;
    std::string filament_colour;
};

struct ParsedPrintOverrides
{
    bool           ok{false};
    std::string    error;
    PrintOverrides values;
};

ParsedPrintOverrides parse_print_overrides(const PrintOverrideInput& input);
ParsedPrintOverrides parse_print_overrides(const PrintOverrides& values);

} // namespace orca::web
