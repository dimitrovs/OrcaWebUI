#include "test_helpers.hpp"

#include "engine/SliceJob.hpp"
#include "engine/ProfileCatalog.hpp"
#include "engine/ProfileBundleInternal.hpp"
#include "engine/ModelTransformEngine.hpp"
#include "engine/ProjectFileJob.hpp"
#include "engine/ModelPreviewJob.hpp"
#include "engine/ModelExportJob.hpp"
#include "engine/GCodeImportJob.hpp"
#include "engine/LayerHeightProfileJob.hpp"
#include "model/PrintOverrides.hpp"
#include "model/SessionBackup.hpp"

#include <libslic3r/Config.hpp>
#include <libslic3r/Format/bbs_3mf.hpp>
#include <libslic3r/Format/STL.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {

class TemporaryDirectory
{
public:
    TemporaryDirectory()
    {
        static std::atomic<unsigned> next{1};
        path = std::filesystem::temp_directory_path() /
               ("orcaslicer-web-slice-test-" + std::to_string(next.fetch_add(1)));
        std::filesystem::create_directories(path);
    }

    ~TemporaryDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }

    std::filesystem::path path;
};

} // namespace

TEST_CASE("A web slice job loads a model and emits downloadable G-code", "[WebGuiSlice]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "cube.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));

    auto input = orca::web::ModelFile{
        1,
        "cube.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    input.transform.x_mm = 20.0;
    input.transform.y_mm = 20.0;
    input.transform.rotation_x_degrees = 5.0;
    input.transform.rotation_y_degrees = -5.0;
    input.transform.rotation_z_degrees = 15.0;
    input.transform.mirror_z = true;
    auto second_input = input;
    second_input.id = 2;
    second_input.client_name = "second-cube.stl";
    second_input.transform = {};
    second_input.transform.x_mm = 80.0;
    second_input.transform.y_mm = 80.0;
    const auto gcode_path = temporary.path / "cube.gcode";
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    auto profiles = orca::web::default_profile_selection(catalog);
    profiles.overrides["layer_height"]  = "0.3";
    profiles.overrides["wall_loops"]    = "3";
    profiles.overrides["top_shell_layers"] = "4";
    profiles.overrides["top_shell_thickness"] = "0.8";
    profiles.overrides["bottom_shell_thickness"] = "0.6";
    profiles.overrides["ensure_vertical_shell_thickness"] = "ensure_all";
    profiles.overrides["top_surface_pattern"] = "monotonicline";
    profiles.overrides["top_surface_density"] = "90";
    profiles.overrides["bottom_surface_pattern"] = "monotonic";
    profiles.overrides["bottom_surface_density"] = "100";
    profiles.overrides["support_type"] = "tree(auto)";
    profiles.overrides["support_style"] = "organic";
    profiles.overrides["support_on_build_plate_only"] = "1";
    profiles.overrides["support_critical_regions_only"] = "0";
    profiles.overrides["support_remove_small_overhang"] = "1";
    profiles.overrides["support_object_xy_distance"] = "0.4";
    profiles.overrides["support_top_z_distance"] = "0.2";
    profiles.overrides["support_bottom_z_distance"] = "0.3";
    profiles.overrides["support_interface_loop_pattern"] = "0";
    profiles.overrides["support_interface_top_layers"] = "3";
    profiles.overrides["support_interface_bottom_layers"] = "2";
    profiles.overrides["support_interface_spacing"] = "0.4";
    profiles.overrides["support_bottom_interface_spacing"] = "0.6";
    profiles.overrides["support_base_pattern"] = "honeycomb";
    profiles.overrides["support_interface_pattern"] = "grid";
    profiles.overrides["support_expansion"] = "0.1";
    profiles.overrides["brim_type"] = "outer_only";
    profiles.overrides["brim_width"] = "4.5";
    profiles.overrides["brim_object_gap"] = "0.2";
    profiles.overrides["brim_flow_ratio"] = "1.1";
    profiles.overrides["brim_use_efc_outline"] = "1";
    profiles.overrides["combine_brims"] = "0";
    profiles.overrides["brim_ears"] = "1";
    profiles.overrides["brim_ears_max_angle"] = "130";
    profiles.overrides["brim_ears_detection_length"] = "1.5";
    profiles.overrides["brim_ears_outer_only"] = "0";
    profiles.overrides["skirt_loops"] = "2";
    profiles.overrides["skirt_distance"] = "3";
    profiles.overrides["skirt_height"] = "2";
    profiles.overrides["skirt_speed"] = "40";
    profiles.overrides["min_skirt_length"] = "10";
    profiles.overrides["skirt_type"] = "perobject";
    profiles.overrides["draft_shield"] = "enabled";
    profiles.overrides["single_loop_draft_shield"] = "1";
    profiles.overrides["internal_solid_infill_pattern"] = "rectilinear";
    profiles.overrides["bridge_angle"] = "90";
    profiles.overrides["top_layer_direction"] = "-1";
    profiles.overrides["bottom_layer_direction"] = "175";
    profiles.overrides["fill_multiline"] = "3";
    profiles.overrides["sparse_infill_strategy"] = "non_crossing";
    profiles.overrides["sparse_infill_smooth_factor"] = "50";
    profiles.overrides["infill_combination"] = "1";
    profiles.overrides["infill_shift_step"] = "0.4";
    profiles.overrides["infill_combination_max_layer_height"] = "90%";
    profiles.overrides["infill_anchor"] = "15%";
    profiles.overrides["infill_anchor_max"] = "4";
    profiles.overrides["infill_wall_overlap"] = "15";
    profiles.overrides["top_bottom_infill_wall_overlap"] = "25";
    profiles.overrides["line_width"] = "0.45";
    profiles.overrides["initial_layer_line_width"] = "110%";
    profiles.overrides["outer_wall_line_width"] = "0.42";
    profiles.overrides["inner_wall_line_width"] = "0.48";
    profiles.overrides["sparse_infill_line_width"] = "0.5";
    profiles.overrides["internal_solid_infill_line_width"] = "0.46";
    profiles.overrides["top_surface_line_width"] = "0.4";
    profiles.overrides["support_line_width"] = "0.36";
    profiles.overrides["wall_generator"] = "arachne";
    profiles.overrides["resolution"] = "0.02";
    profiles.overrides["slice_closing_radius"] = "0.05";
    profiles.overrides["xy_contour_compensation"] = "0.1";
    profiles.overrides["xy_hole_compensation"] = "-0.1";
    profiles.overrides["hole_to_polyhole"] = "1";
    profiles.overrides["wall_transition_length"] = "120";
    profiles.overrides["wall_transition_filter_deviation"] = "30";
    profiles.overrides["wall_transition_angle"] = "45";
    profiles.overrides["enable_arc_fitting"] = "enabled";
    profiles.overrides["wall_sequence"] = "inner-outer-inner wall";
    profiles.overrides["wall_direction"] = "cw";
    profiles.overrides["precise_outer_wall"] = "1";
    profiles.overrides["is_infill_first"] = "1";
    profiles.overrides["first_layer_infill_first"] = "0";
    profiles.overrides["wall_distribution_count"] = "2";
    profiles.overrides["detect_overhang_wall"] = "1";
    profiles.overrides["spiral_mode"] = "0";
    profiles.overrides["spiral_mode_smooth"] = "1";
    profiles.overrides["elefant_foot_compensation"] = "0.2";
    profiles.overrides["elefant_foot_compensation_layers"] = "3";
    profiles.overrides["detect_thin_wall"] = "1";
    profiles.overrides["only_one_wall_first_layer"] = "1";
    profiles.overrides["only_one_wall_top"] = "1";
    profiles.overrides["only_one_wall_bottom"] = "0";
    profiles.overrides["reduce_crossing_wall"] = "1";
    profiles.overrides["max_travel_detour_distance"] = "120%";
    profiles.overrides["infill_direction"] = "45";
    profiles.overrides["solid_infill_direction"] = "135";
    profiles.overrides["sparse_infill_pattern"] = "gyroid";
    profiles.overrides["ironing_type"] = "topmost";
    profiles.overrides["ironing_pattern"] = "concentric";
    profiles.overrides["ironing_flow"] = "15";
    profiles.overrides["ironing_spacing"] = "0.12";
    profiles.overrides["ironing_inset"] = "1.5";
    profiles.overrides["ironing_speed"] = "18";
    profiles.overrides["ironing_angle"] = "30";
    profiles.overrides["ironing_angle_fixed"] = "1";
    profiles.overrides["ironing_expansion"] = "0.2";
    profiles.overrides["seam_position"] = "aligned_back";
    profiles.overrides["staggered_inner_seams"] = "1";
    profiles.overrides["seam_gap"] = "12%";
    profiles.overrides["seam_slope_type"] = "all";
    profiles.overrides["seam_slope_conditional"] = "1";
    profiles.overrides["scarf_angle_threshold"] = "155";
    profiles.overrides["scarf_overhang_threshold"] = "40";
    profiles.overrides["scarf_joint_speed"] = "80%";
    profiles.overrides["scarf_joint_flow_ratio"] = "1.05";
    profiles.overrides["seam_slope_start_height"] = "1.2";
    profiles.overrides["role_based_wipe_speed"] = "1";
    profiles.overrides["wipe_on_loops"] = "1";
    profiles.overrides["initial_layer_speed"] = "20";
    profiles.overrides["initial_layer_infill_speed"] = "45";
    profiles.overrides["initial_layer_travel_speed"] = "80%";
    profiles.overrides["outer_wall_speed"] = "77";
    profiles.overrides["small_perimeter_speed"] = "80%";
    profiles.overrides["internal_solid_infill_speed"] = "140";
    profiles.overrides["top_surface_speed"] = "90";
    profiles.overrides["enable_overhang_speed"] = "1";
    profiles.overrides["slowdown_for_curled_perimeters"] = "0";
    profiles.overrides["allow_overhang_speedup"] = "0";
    profiles.overrides["overhang_0_4_speed"] = "0";
    profiles.overrides["overhang_1_4_speed"] = "85%";
    profiles.overrides["overhang_2_4_speed"] = "70%";
    profiles.overrides["overhang_3_4_speed"] = "55%";
    profiles.overrides["overhang_4_4_speed"] = "40%";
    profiles.overrides["overhang_totally_speed"] = "30%";
    profiles.overrides["internal_bridge_speed"] = "125%";
    profiles.overrides["bridge_speed"] = "35";
    profiles.overrides["wave_bridge_speed"] = "50%";
    profiles.overrides["gap_infill_speed"] = "40";
    profiles.overrides["support_speed"] = "65";
    profiles.overrides["support_interface_speed"] = "55";
    profiles.overrides["small_support_perimeter_speed"] = "75%";
    profiles.overrides["print_sequence"] = "by object";
    profiles.overrides["print_order"] = "snake";
    profiles.overrides["nozzle_temperature"] = "215";
    profiles.overrides["supertack_plate_temp"] = "35";
    profiles.overrides["supertack_plate_temp_initial_layer"] = "35";
    profiles.overrides["cool_plate_temp"] = "40";
    profiles.overrides["cool_plate_temp_initial_layer"] = "45";
    profiles.overrides["textured_cool_plate_temp"] = "45";
    profiles.overrides["textured_cool_plate_temp_initial_layer"] = "50";
    profiles.overrides["eng_plate_temp"] = "50";
    profiles.overrides["eng_plate_temp_initial_layer"] = "55";
    profiles.overrides["hot_plate_temp"] = "55";
    profiles.overrides["hot_plate_temp_initial_layer"] = "60";
    profiles.overrides["textured_plate_temp"] = "60";
    profiles.overrides["textured_plate_temp_initial_layer"] = "65";
    profiles.overrides["chamber_temperature"] = "45";
    profiles.overrides["chamber_minimal_temperature"] = "40";
    profiles.overrides["default_acceleration"] = "6500";
    profiles.overrides["travel_acceleration"] = "12000";
    profiles.overrides["initial_layer_travel_acceleration"] = "80%";
    profiles.overrides["bridge_acceleration"] = "60%";
    profiles.overrides["top_surface_acceleration"] = "800";
    profiles.overrides["outer_wall_acceleration"] = "1000";
    profiles.overrides["inner_wall_acceleration"] = "9000";
    profiles.overrides["sparse_infill_acceleration"] = "90%";
    profiles.overrides["internal_solid_infill_acceleration"] = "85%";
    profiles.overrides["initial_layer_acceleration"] = "300";
    profiles.overrides["accel_to_decel_enable"] = "1";
    profiles.overrides["accel_to_decel_factor"] = "50";
    profiles.overrides["default_jerk"] = "10";
    profiles.overrides["default_junction_deviation"] = "0.05";
    profiles.overrides["outer_wall_jerk"] = "8";
    profiles.overrides["inner_wall_jerk"] = "9";
    profiles.overrides["top_surface_jerk"] = "7";
    profiles.overrides["infill_jerk"] = "11";
    profiles.overrides["initial_layer_jerk"] = "6";
    profiles.overrides["travel_jerk"] = "15";
    profiles.overrides["initial_layer_travel_jerk"] = "75%";
    profiles.overrides["filament_flow_ratio"] = "0.98";
    profiles.overrides["print_flow_ratio"] = "0.95";
    profiles.overrides["set_other_flow_ratios"] = "1";
    profiles.overrides["first_layer_flow_ratio"] = "1.02";
    profiles.overrides["outer_wall_flow_ratio"] = "0.98";
    profiles.overrides["inner_wall_flow_ratio"] = "1.01";
    profiles.overrides["overhang_flow_ratio"] = "0.9";
    profiles.overrides["sparse_infill_flow_ratio"] = "1.03";
    profiles.overrides["internal_solid_infill_flow_ratio"] = "0.99";
    profiles.overrides["top_solid_infill_flow_ratio"] = "0.95";
    profiles.overrides["bottom_solid_infill_flow_ratio"] = "1.04";
    profiles.overrides["gap_fill_flow_ratio"] = "0.9";
    profiles.overrides["support_flow_ratio"] = "0.92";
    profiles.overrides["support_interface_flow_ratio"] = "0.94";
    profiles.overrides["bridge_flow"] = "0.97";
    profiles.overrides["internal_bridge_flow"] = "0.96";
    profiles.overrides["internal_bridge_angle"] = "45";
    profiles.overrides["relative_bridge_angle"] = "1";
    profiles.overrides["bridge_density"] = "110";
    profiles.overrides["internal_bridge_density"] = "105";
    profiles.overrides["bridge_line_width"] = "0.42";
    profiles.overrides["thick_bridges"] = "1";
    profiles.overrides["thick_internal_bridges"] = "0";
    profiles.overrides["enable_extra_bridge_layer"] = "internal_bridge_only";
    profiles.overrides["dont_filter_internal_bridges"] = "limited";
    profiles.overrides["bridge_no_support"] = "1";
    profiles.overrides["max_bridge_length"] = "25";
    profiles.overrides["fan_max_speed"] = "85";
    profiles.overrides["slow_down_for_layer_cooling"] = "1";
    profiles.overrides["fan_cooling_layer_time"] = "30";
    profiles.overrides["slow_down_layers"] = "2";
    profiles.overrides["slow_down_min_speed"] = "8";
    profiles.overrides["reduce_fan_stop_start_freq"] = "1";
    profiles.overrides["dont_slow_down_outer_wall"] = "0";
    profiles.overrides["overhang_fan_speed"] = "85";
    profiles.overrides["initial_layer_fan_speed"] = "20";
    profiles.overrides["support_material_interface_fan_speed"] = "60";
    profiles.overrides["internal_bridge_fan_speed"] = "50";
    profiles.overrides["ironing_fan_speed"] = "30";
    profiles.overrides["auxiliary_fan"] = "1";
    profiles.overrides["additional_cooling_fan_speed"] = "40";
    profiles.overrides["fan_speedup_time"] = "1.5";
    profiles.overrides["fan_speedup_overhangs"] = "1";
    profiles.overrides["fan_kickstart"] = "2";
    profiles.overrides["retraction_length"] = "1.2";
    profiles.overrides["retract_when_changing_layer"] = "1";
    profiles.overrides["z_hop"] = "0.6";
    profiles.overrides["z_hop_types"] = "Spiral Lift";
    profiles.overrides["retract_lift_above"] = "0.2";
    profiles.overrides["retract_lift_below"] = "10";
    profiles.overrides["wipe"] = "1";
    profiles.overrides["wipe_distance"] = "2";
    profiles.overrides["wipe_speed"] = "75%";
    profiles.overrides["retract_restart_extra"] = "0.1";
    profiles.overrides["nozzle_diameter"] = "0.4";
    profiles.overrides["printable_height"] = "250";
    profiles.overrides["z_offset"] = "0.05";
    profiles.overrides["gcode_flavor"] = "marlin2";
    profiles.overrides["use_relative_e_distances"] = "1";
    profiles.overrides["use_firmware_retraction"] = "0";
    profiles.overrides["machine_max_speed_x"] = "500,300";
    profiles.overrides["machine_max_acceleration_x"] = "10000,7000";
    profiles.overrides["machine_max_jerk_x"] = "10,8";
    REQUIRE(orca::web::profile_selection_valid(catalog, profiles));

    std::promise<orca::web::SliceResult> completed;
    auto future = completed.get_future();
    std::atomic<int> progress_count{0};

    orca::web::SliceJob job;
    REQUIRE(job.start({input, second_input}, gcode_path, profiles,
                      [&progress_count](const orca::web::SliceProgress&) { ++progress_count; },
                      [&completed](orca::web::SliceResult result) {
                          completed.set_value(std::move(result));
                      }));

    REQUIRE(future.wait_for(std::chrono::minutes(2)) == std::future_status::ready);
    const orca::web::SliceResult result = future.get();
    REQUIRE(result.success);
    REQUIRE(std::filesystem::exists(result.gcode_path));
    CHECK(result.statistics.gcode_bytes > 1000);
    CHECK(result.statistics.estimated_print_time.empty() == false);
    CHECK(result.statistics.used_filament_mm > 0.0);
    CHECK(result.statistics.filament_weight_g > 0.0);
    CHECK(progress_count.load() > 0);
    REQUIRE(result.toolpaths);
    float maximum_x = std::numeric_limits<float>::lowest();
    for (std::size_t index = 0; index + 2 < result.toolpaths->segments.size(); index += 14)
        maximum_x = std::max(maximum_x, result.toolpaths->segments[index]);
    CHECK(maximum_x > 60.0f);
    CHECK(result.toolpaths->segment_count > 0);
    CHECK(result.toolpaths->segments.size() == result.toolpaths->segment_count * 28);
    CHECK(result.toolpaths->extrusion_segments > 0);
    CHECK(result.toolpaths->wall_segments > 0);
    CHECK(result.toolpaths->infill_segments > 0);
    CHECK(result.toolpaths->travel_segments > 0);
    CHECK(result.toolpaths->ribbon_segments > 0);
    CHECK(result.toolpaths->extrusion_triangles.size() == result.toolpaths->ribbon_segments * 6 * 14);
    CHECK(result.toolpaths->max_speed > 0.0f);
    CHECK(result.toolpaths->max_flow > 0.0f);
    CHECK(result.toolpaths->max_acceleration > 0.0f);
    CHECK(result.toolpaths->max_temperature > 0.0f);
    CHECK(result.toolpaths->max_layer_time > 0.0f);
    CHECK(result.toolpaths->max_height > result.toolpaths->min_height);
    CHECK(result.toolpaths->max_layer > 0);

    std::promise<orca::web::ModelExportResult> export_completed;
    auto export_future = export_completed.get_future();
    orca::web::ModelExportJob export_job;
    const auto export_path = temporary.path / "transformed-cube.stl";
    REQUIRE(export_job.start(input, export_path,
                             [&export_completed](orca::web::ModelExportResult export_result) {
                                 export_completed.set_value(std::move(export_result));
                             }));
    REQUIRE(export_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    const orca::web::ModelExportResult export_result = export_future.get();
    REQUIRE(export_result.success);
    CHECK(export_result.path == export_path);
    CHECK(export_result.bytes > 84);
    CHECK(std::filesystem::file_size(export_path) == export_result.bytes);

    std::ifstream input_file(result.gcode_path, std::ios::binary);
    const std::string gcode{std::istreambuf_iterator<char>(input_file), std::istreambuf_iterator<char>()};
    CHECK(gcode.find("G1 ") != std::string::npos);
    CHECK(gcode.find("; layer_height = 0.3") != std::string::npos);
    CHECK(gcode.find("; top_shell_thickness = 0.8") != std::string::npos);
    CHECK(gcode.find("; ensure_vertical_shell_thickness = ensure_all") != std::string::npos);
    CHECK(gcode.find("; top_surface_pattern = monotonicline") != std::string::npos);
    CHECK(gcode.find("; top_surface_density = 90") != std::string::npos);
    CHECK(gcode.find("; support_type = tree(auto)") != std::string::npos);
    CHECK(gcode.find("; support_style = organic") != std::string::npos);
    CHECK(gcode.find("; support_on_build_plate_only = 1") != std::string::npos);
    CHECK(gcode.find("; support_interface_top_layers = 3") != std::string::npos);
    CHECK(gcode.find("; support_base_pattern = honeycomb") != std::string::npos);
    CHECK(gcode.find("; support_interface_pattern = grid") != std::string::npos);
    CHECK(gcode.find("; brim_width = 4.5") != std::string::npos);
    CHECK(gcode.find("; brim_object_gap = 0.2") != std::string::npos);
    CHECK(gcode.find("; skirt_loops = 2") != std::string::npos);
    CHECK(gcode.find("; skirt_type = perobject") != std::string::npos);
    CHECK(gcode.find("; draft_shield = enabled") != std::string::npos);
    CHECK(gcode.find("; nozzle_diameter = 0.4") != std::string::npos);
    CHECK(gcode.find("; printable_height = 250") != std::string::npos);
    CHECK(gcode.find("; z_offset = 0.05") != std::string::npos);
    CHECK(gcode.find("; gcode_flavor = marlin2") != std::string::npos);
    CHECK(gcode.find("; machine_max_speed_x = 500,300") != std::string::npos);
    CHECK(gcode.find("; machine_max_acceleration_x = 10000,7000") != std::string::npos);
    CHECK(gcode.find("; machine_max_jerk_x = 10,8") != std::string::npos);
    CHECK(gcode.find("; bridge_angle = 90") != std::string::npos);
    CHECK(gcode.find("; fill_multiline = 3") != std::string::npos);
    CHECK(gcode.find("; sparse_infill_strategy = non_crossing") != std::string::npos);
    CHECK(gcode.find("; infill_combination = 1") != std::string::npos);
    CHECK(gcode.find("; infill_anchor = 15%") != std::string::npos);
    CHECK(gcode.find("; infill_wall_overlap = 15") != std::string::npos);
    CHECK(gcode.find("; line_width = 0.45") != std::string::npos);
    CHECK(gcode.find("; initial_layer_line_width = 110%") != std::string::npos);
    CHECK(gcode.find("; wall_generator = arachne") != std::string::npos);
    CHECK(gcode.find("; resolution = 0.02") != std::string::npos);
    CHECK(gcode.find("; xy_contour_compensation = 0.1") != std::string::npos);
    CHECK(gcode.find("; wall_transition_length = 120") != std::string::npos);
    CHECK(gcode.find("; enable_arc_fitting = enabled") != std::string::npos);
    CHECK(gcode.find("; wall_sequence = inner-outer-inner wall") != std::string::npos);
    CHECK(gcode.find("; wall_direction = cw") != std::string::npos);
    CHECK(gcode.find("; precise_outer_wall = 1") != std::string::npos);
    CHECK(gcode.find("; is_infill_first = 1") != std::string::npos);
    CHECK(gcode.find("; detect_overhang_wall = 1") != std::string::npos);
    CHECK(gcode.find("; elefant_foot_compensation = 0.2") != std::string::npos);
    CHECK(gcode.find("; detect_thin_wall = 1") != std::string::npos);
    CHECK(gcode.find("; only_one_wall_top = 1") != std::string::npos);
    CHECK(gcode.find("; reduce_crossing_wall = 1") != std::string::npos);
    CHECK(gcode.find("; max_travel_detour_distance = 120%") != std::string::npos);
    CHECK(gcode.find("; infill_direction = 45") != std::string::npos);
    CHECK(gcode.find("; sparse_infill_pattern = gyroid") != std::string::npos);
    CHECK(gcode.find("; ironing_type = topmost") != std::string::npos);
    CHECK(gcode.find("; ironing_pattern = concentric") != std::string::npos);
    CHECK(gcode.find("; ironing_flow = 15") != std::string::npos);
    CHECK(gcode.find("; ironing_speed = 18") != std::string::npos);
    CHECK(gcode.find("; ironing_angle_fixed = 1") != std::string::npos);
    CHECK(gcode.find("; seam_position = aligned_back") != std::string::npos);
    CHECK(gcode.find("; seam_gap = 12%") != std::string::npos);
    CHECK(gcode.find("; seam_slope_type = all") != std::string::npos);
    CHECK(gcode.find("; scarf_joint_speed = 80%") != std::string::npos);
    CHECK(gcode.find("; initial_layer_speed = 20") != std::string::npos);
    CHECK(gcode.find("; initial_layer_travel_speed = 80%") != std::string::npos);
    CHECK(gcode.find("; outer_wall_speed = 77") != std::string::npos);
    CHECK(gcode.find("; small_perimeter_speed = 80%") != std::string::npos);
    CHECK(gcode.find("; internal_solid_infill_speed = 140") != std::string::npos);
    CHECK(gcode.find("; top_surface_speed = 90") != std::string::npos);
    CHECK(gcode.find("; enable_overhang_speed = 1") != std::string::npos);
    CHECK(gcode.find("; overhang_0_4_speed = 0") != std::string::npos);
    CHECK(gcode.find("; overhang_4_4_speed = 40%") != std::string::npos);
    CHECK(gcode.find("; internal_bridge_speed = 125%") != std::string::npos);
    CHECK(gcode.find("; bridge_speed = 35") != std::string::npos);
    CHECK(gcode.find("; wave_bridge_speed = 50%") != std::string::npos);
    CHECK(gcode.find("; gap_infill_speed = 40") != std::string::npos);
    CHECK(gcode.find("; support_speed = 65") != std::string::npos);
    CHECK(gcode.find("; support_interface_speed = 55") != std::string::npos);
    CHECK(gcode.find("; print_sequence = by object") != std::string::npos);
    CHECK(gcode.find("; print_order = snake") != std::string::npos);
    CHECK(gcode.find("; default_acceleration = 6500") != std::string::npos);
    CHECK(gcode.find("; bridge_acceleration = 60%") != std::string::npos);
    CHECK(gcode.find("; accel_to_decel_enable = 1") != std::string::npos);
    CHECK(gcode.find("; accel_to_decel_factor = 50") != std::string::npos);
    CHECK(gcode.find("; default_junction_deviation = 0.05") != std::string::npos);
    CHECK(gcode.find("; initial_layer_travel_jerk = 75%") != std::string::npos);
    CHECK(gcode.find("; nozzle_temperature = 215") != std::string::npos);
    CHECK(gcode.find("; cool_plate_temp = 40") != std::string::npos);
    CHECK(gcode.find("; hot_plate_temp_initial_layer = 60") != std::string::npos);
    CHECK(gcode.find("; textured_plate_temp = 60") != std::string::npos);
    CHECK(gcode.find("; chamber_temperature = 45") != std::string::npos);
    CHECK(gcode.find("; fan_max_speed = 85") != std::string::npos);
    CHECK(gcode.find("; print_flow_ratio = 0.95") != std::string::npos);
    CHECK(gcode.find("; first_layer_flow_ratio = 1.02") != std::string::npos);
    CHECK(gcode.find("; top_solid_infill_flow_ratio = 0.95") != std::string::npos);
    CHECK(gcode.find("; bridge_flow = 0.97") != std::string::npos);
    CHECK(gcode.find("; bridge_density = 110") != std::string::npos);
    CHECK(gcode.find("; bridge_line_width = 0.42") != std::string::npos);
    CHECK(gcode.find("; enable_extra_bridge_layer = internal_bridge_only") != std::string::npos);
    CHECK(gcode.find("; bridge_no_support = 1") != std::string::npos);
    CHECK(gcode.find("; slow_down_for_layer_cooling = 1") != std::string::npos);
    CHECK(gcode.find("; fan_cooling_layer_time = 30") != std::string::npos);
    CHECK(gcode.find("; initial_layer_fan_speed = 20") != std::string::npos);
    CHECK(gcode.find("; auxiliary_fan = 1") != std::string::npos);
    CHECK(gcode.find("; fan_speedup_time = 1.5") != std::string::npos);
    CHECK(gcode.find("; retraction_length = 1.2") != std::string::npos);
    CHECK(gcode.find("; z_hop = 0.6") != std::string::npos);
    CHECK(gcode.find("; z_hop_types = Spiral Lift") != std::string::npos);
    CHECK(gcode.find("; wipe = 1") != std::string::npos);
    CHECK(gcode.find("; wipe_speed = 75%") != std::string::npos);
}

TEST_CASE("A web slice rejects a plate with no printable objects", "[WebGuiSlice]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "excluded.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));

    orca::web::ModelFile input{
        1,
        "excluded.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    input.objects = {{"Excluded body", 1, true, false, {{"Excluded shell", "normal_part", true}}}};

    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const auto profiles = orca::web::default_profile_selection(catalog);
    std::promise<orca::web::SliceResult> completed;
    auto future = completed.get_future();
    orca::web::SliceJob job;
    REQUIRE(job.start(
        {input}, temporary.path / "excluded.gcode", profiles, {},
        [&completed](orca::web::SliceResult result) { completed.set_value(std::move(result)); }));
    REQUIRE(future.wait_for(std::chrono::seconds(15)) == std::future_status::ready);

    const auto result = future.get();
    CHECK_FALSE(result.success);
    CHECK(result.error.find("No printable objects") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(temporary.path / "excluded.gcode"));
}

TEST_CASE("A web slice applies build plate settings", "[WebGuiSlice]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "plate-settings.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));

    orca::web::ModelFile input{
        1,
        "plate-settings.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const auto profiles = orca::web::default_profile_selection(catalog);
    const orca::web::PlateSettings plate_settings{
        orca::web::PlateBedType::textured_pei,
        orca::web::PlatePrintSequence::by_object,
        orca::web::PlateSpiralMode::off,
        false,
        30.0,
        {1},
        {{2, 3, {1}}},
    };
    const auto gcode_path = temporary.path / "plate-settings.gcode";
    std::promise<orca::web::SliceResult> completed;
    auto future = completed.get_future();
    orca::web::SliceJob job;
    REQUIRE(job.start(
        {input}, gcode_path, profiles, plate_settings, {},
        [&completed](orca::web::SliceResult result) { completed.set_value(std::move(result)); }));
    REQUIRE(future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);

    const auto result = future.get();
    REQUIRE(result.success);
    std::ifstream input_file(result.gcode_path, std::ios::binary);
    const std::string gcode{std::istreambuf_iterator<char>(input_file), std::istreambuf_iterator<char>()};
    CHECK(gcode.find("; curr_bed_type = Textured PEI Plate") != std::string::npos);
    CHECK(gcode.find("; print_sequence = by object") != std::string::npos);
    CHECK(gcode.find("; spiral_mode = 0") != std::string::npos);
    CHECK(gcode.find("; skirt_start_angle = 30") != std::string::npos);
    CHECK(gcode.find("; first_layer_print_sequence = 1") != std::string::npos);
    CHECK(gcode.find("; other_layers_print_sequence_nums = 1") != std::string::npos);
    CHECK(gcode.find("; other_layers_print_sequence = 2,3,1") != std::string::npos);
}

TEST_CASE("An object layer height override changes native slicing", "[WebGuiProfiles]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "object-settings.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));

    orca::web::ModelFile input{
        1,
        "object-settings.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    orca::web::ProfileSelection profiles = orca::web::default_profile_selection(catalog);
    profiles.overrides["layer_height"] = "0.2";
    std::string profile_error;
    const auto  resolved_profile = orca::web::detail::profile_config(profiles, profile_error);
    INFO("printer=" << profiles.printer << " process=" << profiles.process << " filament=" << profiles.filament);
    INFO("profile_error=" << profile_error << " nozzle=" << resolved_profile.opt_serialize("nozzle_diameter")
                           << " line_width=" << resolved_profile.opt_serialize("line_width")
                           << " layer_height=" << resolved_profile.opt_serialize("layer_height"));

    const auto slice = [&](const orca::web::ModelFile& model, const std::string& filename) {
        std::promise<orca::web::SliceResult> completed;
        auto future = completed.get_future();
        orca::web::SliceJob job;
        REQUIRE(job.start({model}, temporary.path / filename, profiles, {},
                          [&completed](orca::web::SliceResult result) {
                              completed.set_value(std::move(result));
                          }));
        REQUIRE(future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
        return future.get();
    };

    const auto baseline = slice(input, "object-baseline.gcode");
    INFO(baseline.error);
    REQUIRE(baseline.success);
    REQUIRE(baseline.toolpaths);

    orca::web::ModelObjectState object{"Cube", 1, true, true, {{"Shell", "normal_part", true}}};
    object.config_resolved = true;
    object.config = {{"layer_height", "0.3"}};
    input.objects = {object};
    const auto overridden = slice(input, "object-overridden.gcode");
    INFO(overridden.error);
    REQUIRE(overridden.success);
    REQUIRE(overridden.toolpaths);
    CHECK(overridden.toolpaths->max_layer < baseline.toolpaths->max_layer);
}

TEST_CASE("Variable layer height jobs run the native adaptive and smoothing algorithms",
          "[WebGuiVariableLayerHeight]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "profile.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));

    orca::web::ModelFile input{
        1,
        "profile.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    orca::web::ProfileSelection profiles = orca::web::default_profile_selection(catalog);
    profiles.overrides["layer_height"] = "0.2";
    profiles.overrides["initial_layer_print_height"] = "0.2";
    profiles.overrides["enable_support"] = "0";

    orca::web::LayerProfileRequest request;
    request.models = {input};
    request.target_model_id = input.id;
    request.target_object_index = 0;
    request.profiles = profiles;
    request.operation = orca::web::LayerProfileOperation::adaptive;
    request.adaptive_quality = 0.5f;

    std::promise<orca::web::LayerProfileResult> adaptive_promise;
    auto adaptive_future = adaptive_promise.get_future();
    orca::web::LayerHeightProfileJob adaptive_job;
    REQUIRE(adaptive_job.start(request, [&adaptive_promise](orca::web::LayerProfileResult result) {
        adaptive_promise.set_value(std::move(result));
    }));
    REQUIRE(adaptive_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    const auto adaptive = adaptive_future.get();
    INFO(adaptive.error);
    REQUIRE(adaptive.success);
    REQUIRE(adaptive.profile.size() >= 4);
    CHECK(adaptive.profile.size() % 2 == 0);
    CHECK(adaptive.control_points == adaptive.profile.size() / 2);
    CHECK(adaptive.layers > 0);
    CHECK(adaptive.minimum_layer_height > 0.0);
    CHECK(adaptive.maximum_layer_height >= adaptive.minimum_layer_height);
    CHECK_THAT(adaptive.object_height, Catch::Matchers::WithinAbs(10.0, 1e-3));
    CHECK_THAT(adaptive.profile.front(), Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(adaptive.profile[adaptive.profile.size() - 2], Catch::Matchers::WithinAbs(10.0, 1e-3));
    double previous_z = -1.0;
    for (std::size_t index = 0; index < adaptive.profile.size(); index += 2) {
        CHECK(adaptive.profile[index] >= previous_z);
        CHECK(adaptive.profile[index + 1] > 0.0);
        previous_z = adaptive.profile[index];
    }

    input.objects = {{"Cube", 1, true, true, {{"Shell", "normal_part", true}}}};
    input.objects.front().layer_profile_resolved = true;
    input.objects.front().layer_height_profile = adaptive.profile;
    request.models = {input};
    request.operation = orca::web::LayerProfileOperation::smooth;
    request.smoothing_radius = 5;
    request.smoothing_keep_min = true;

    std::promise<orca::web::LayerProfileResult> smooth_promise;
    auto smooth_future = smooth_promise.get_future();
    orca::web::LayerHeightProfileJob smooth_job;
    REQUIRE(smooth_job.start(request, [&smooth_promise](orca::web::LayerProfileResult result) {
        smooth_promise.set_value(std::move(result));
    }));
    REQUIRE(smooth_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    const auto smoothed = smooth_future.get();
    INFO(smoothed.error);
    REQUIRE(smoothed.success);
    REQUIRE(smoothed.profile.size() >= 4);
    CHECK(smoothed.profile.size() % 2 == 0);
    CHECK_THAT(smoothed.profile.front(), Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(smoothed.profile[smoothed.profile.size() - 2], Catch::Matchers::WithinAbs(10.0, 1e-3));
    CHECK(smoothed.minimum_layer_height > 0.0);
    CHECK(smoothed.maximum_layer_height >= smoothed.minimum_layer_height);
}

TEST_CASE("Native slicing uses a web object variable layer height profile", "[WebGuiVariableLayerHeight]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "varying-layers.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));

    orca::web::ModelFile input{
        1,
        "varying-layers.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    input.objects = {{"Cube", 1, true, true, {{"Shell", "normal_part", true}}}};
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    orca::web::ProfileSelection profiles = orca::web::default_profile_selection(catalog);
    profiles.overrides["layer_height"] = "0.2";
    profiles.overrides["initial_layer_print_height"] = "0.2";
    profiles.overrides["enable_support"] = "0";

    const auto slice = [&](const orca::web::ModelFile& model, const std::string& filename) {
        std::promise<orca::web::SliceResult> completed;
        auto future = completed.get_future();
        orca::web::SliceJob job;
        REQUIRE(job.start({model}, temporary.path / filename, profiles, {},
                          [&completed](orca::web::SliceResult result) {
                              completed.set_value(std::move(result));
                          }));
        REQUIRE(future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
        return future.get();
    };

    const auto baseline = slice(input, "varying-layers-baseline.gcode");
    INFO(baseline.error);
    REQUIRE(baseline.success);
    REQUIRE(baseline.toolpaths);

    input.objects.front().layer_profile_resolved = true;
    input.objects.front().layer_height_profile = {0.0, 0.2, 0.2, 0.28, 9.72, 0.28, 10.0, 0.2};
    const auto variable = slice(input, "varying-layers-profile.gcode");
    INFO(variable.error);
    REQUIRE(variable.success);
    REQUIRE(variable.toolpaths);
    CHECK(variable.toolpaths->max_layer < baseline.toolpaths->max_layer);
}

TEST_CASE("A standalone G-code import builds native toolpath preview data", "[WebGuiSlice]")
{
    TemporaryDirectory temporary;
    const auto          gcode_path = temporary.path / "existing.gcode";
    std::ofstream output(gcode_path, std::ios::binary);
    output << "M83\nG90\n"
              "; CHANGE_LAYER\n; LAYER_HEIGHT: 0.2\nG1 Z0.2 F12000\n"
              "; FEATURE: Outer wall\n"
              "G1 X10 Y10 F12000\nG1 X20 Y10 E1 F3000\nG1 X20 Y20 E1\n";
    output.close();

    std::promise<orca::web::SliceResult> completed;
    auto future = completed.get_future();
    orca::web::GCodeImportJob job;
    REQUIRE(job.start(gcode_path, [&completed](orca::web::SliceResult result) {
        completed.set_value(std::move(result));
    }));
    REQUIRE(future.wait_for(std::chrono::seconds(15)) == std::future_status::ready);

    const auto result = future.get();
    REQUIRE(result.success);
    REQUIRE(result.toolpaths);
    CHECK(result.statistics.imported_gcode);
    CHECK(result.statistics.gcode_bytes == std::filesystem::file_size(gcode_path));
    CHECK(result.toolpaths->extrusion_segments > 0);
    CHECK(result.toolpaths->max_layer == 0);
    CHECK_FALSE(result.statistics.estimated_print_time.empty());
}

TEST_CASE("A web profile exposes additional editable native settings", "[WebGuiProfiles]")
{
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    orca::web::ProfileSelection selection = orca::web::default_profile_selection(catalog);

    const auto definitions = orca::web::native_setting_definitions(selection);
    REQUIRE(definitions.size() > 100);
    const auto found = [&](const std::string& key) {
        return std::find_if(definitions.begin(), definitions.end(), [&](const orca::web::NativeSettingDefinition& definition) {
            return definition.key == key;
        });
    };

    for (const orca::web::NativeSettingDefinition& definition : definitions) {
        CHECK_FALSE(definition.label.empty());
        CHECK_FALSE(definition.category.empty());
        CHECK_FALSE(definition.key.empty());
        const bool manual = std::any_of(std::begin(orca::web::supported_print_override_keys),
                                        std::end(orca::web::supported_print_override_keys), [&](const char* key) {
                                            return definition.key == key;
                                        });
        CHECK_FALSE(manual);
        if (definition.kind == orca::web::NativeSettingKind::choice)
            CHECK_FALSE(definition.choices.empty());
    }

    CHECK(found("printer_technology") == definitions.end());
    CHECK(found("print_host") == definitions.end());
    CHECK(found("support_filament") == definitions.end());
    CHECK(found("range_spiral_mode") == definitions.end());
    CHECK(found("nozzle_diameter") == definitions.end());

    const auto fuzzy = found("fuzzy_skin_thickness");
    REQUIRE(fuzzy != definitions.end());
    CHECK(fuzzy->kind == orca::web::NativeSettingKind::number);
    CHECK(fuzzy->unit == "mm");
    CHECK(fuzzy->has_range);
    CHECK_THAT(fuzzy->min, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(fuzzy->max, Catch::Matchers::WithinAbs(2.0, 1e-9));
    const std::string profile_default = fuzzy->default_value;

    selection.native_overrides["fuzzy_skin_thickness"] = "0.75";
    const auto updated_definitions = orca::web::native_setting_definitions(selection);
    const auto updated_fuzzy = std::find_if(updated_definitions.begin(), updated_definitions.end(),
                                            [](const orca::web::NativeSettingDefinition& definition) {
                                                return definition.key == "fuzzy_skin_thickness";
                                            });
    REQUIRE(updated_fuzzy != updated_definitions.end());
    CHECK(updated_fuzzy->default_value == profile_default);

    std::string error;
    const auto canonical = orca::web::validate_native_override(selection, "fuzzy_skin_thickness", "1.2500", error);
    INFO(error);
    REQUIRE(canonical);
    CHECK(*canonical == "1.25");

    const orca::web::NativeOverrideMap valid{
        {"fuzzy_skin_thickness", "0.75"},
        {"tree_support_wall_count", "2"},
    };
    const auto canonical_map = orca::web::validate_native_overrides(selection, valid, error);
    INFO(error);
    REQUIRE(canonical_map);
    CHECK(canonical_map->at("fuzzy_skin_thickness") == "0.75");
    CHECK(canonical_map->at("tree_support_wall_count") == "2");

    const auto escaped =
        orca::web::validate_native_override(selection, "filename_format", "plate \"A\"\\draft", error);
    INFO(error);
    REQUIRE(escaped);
    const auto escaped_again = orca::web::validate_native_override(selection, "filename_format", *escaped, error);
    REQUIRE(escaped_again);
    CHECK(*escaped_again == *escaped);

    CHECK_FALSE(orca::web::validate_native_override(selection, "fuzzy_skin_thickness", "10", error));
    CHECK_FALSE(orca::web::validate_native_override(selection, "layer_height", "0.2", error));
    CHECK_FALSE(orca::web::validate_native_override(selection, "printer_technology", "SLA", error));
    CHECK_FALSE(orca::web::validate_native_override(selection, "print_host", "http://printer", error));
    CHECK_FALSE(orca::web::validate_native_override(selection, "nozzle_diameter", "0.6", error));
    CHECK_FALSE(orca::web::validate_native_override(selection, "unknown_native_setting", "1", error));
    const orca::web::NativeOverrideMap partially_invalid{
        {"fuzzy_skin_thickness", "0.75"},
        {"unknown_native_setting", "1"},
    };
    CHECK_FALSE(orca::web::validate_native_overrides(selection, partially_invalid, error));
}

TEST_CASE("A native setting override is applied to the resolved print config", "[WebGuiProfiles]")
{
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    orca::web::ProfileSelection selection = orca::web::default_profile_selection(catalog);
    selection.native_overrides["fuzzy_skin_thickness"] = "0.75";
    selection.native_overrides["tree_support_wall_count"] = "2";

    std::string error;
    Slic3r::DynamicPrintConfig config = orca::web::detail::profile_config(selection, error);
    INFO(error);
    REQUIRE_FALSE(config.empty());
    const auto* thickness = config.option<Slic3r::ConfigOptionFloat>("fuzzy_skin_thickness");
    const auto* support_walls = config.option<Slic3r::ConfigOptionInt>("tree_support_wall_count");
    REQUIRE(thickness != nullptr);
    REQUIRE(support_walls != nullptr);
    CHECK_THAT(thickness->value, Catch::Matchers::WithinAbs(0.75, 1e-9));
    CHECK(support_walls->value == 2);

    selection.native_overrides["fuzzy_skin_thickness"] = "10";
    error.clear();
    CHECK(orca::web::detail::profile_config(selection, error).empty());
    CHECK_FALSE(error.empty());
}

TEST_CASE("Multiple filament slots resolve with a manual extruder map", "[WebGuiProfiles]")
{
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const orca::web::PrinterProfiles* multi = nullptr;
    const orca::web::ProcessProfiles* process = nullptr;
    for (const orca::web::PrinterProfiles& printer : catalog.printers) {
        if (printer.extruder_count < 2)
            continue;
        for (const orca::web::ProcessProfiles& candidate : printer.processes) {
            if (candidate.filaments.size() >= 2) {
                multi = &printer;
                process = &candidate;
                break;
            }
        }
        if (multi != nullptr)
            break;
    }
    REQUIRE(multi != nullptr);
    REQUIRE(process != nullptr);

    orca::web::ProfileSelection selection;
    selection.vendor = catalog.vendor;
    selection.printer = multi->name;
    selection.process = process->name;
    selection.filament = process->filaments[0];
    selection.additional_filaments = {process->filaments[1]};
    selection.filament_map = {1, 2};
    selection.overrides["nozzle_temperature"] = "225";
    REQUIRE(orca::web::profile_selection_valid(catalog, selection));

    std::string error;
    Slic3r::DynamicPrintConfig config = orca::web::detail::profile_config(selection, error);
    INFO(error);
    REQUIRE_FALSE(config.empty());
    const auto* filament_ids = config.option<Slic3r::ConfigOptionStrings>("filament_settings_id");
    const auto* filament_map = config.option<Slic3r::ConfigOptionInts>("filament_map");
    const auto* filament_map_mode =
        config.option<Slic3r::ConfigOptionEnum<Slic3r::FilamentMapMode>>("filament_map_mode");
    const auto* nozzle_temperatures = config.option<Slic3r::ConfigOptionInts>("nozzle_temperature");
    REQUIRE(filament_ids != nullptr);
    REQUIRE(filament_map != nullptr);
    REQUIRE(filament_map_mode != nullptr);
    REQUIRE(nozzle_temperatures != nullptr);
    CHECK(filament_ids->values == orca::web::selected_filaments(selection));
    CHECK(filament_map->values == std::vector<int>({1, 2}));
    CHECK(filament_map_mode->value == Slic3r::FilamentMapMode::fmmManual);
    REQUIRE(nozzle_temperatures->values.size() >= 2);
    CHECK(std::all_of(nozzle_temperatures->values.begin(), nozzle_temperatures->values.end(),
                      [](int temperature) { return temperature == 225; }));

    selection.filament_overrides = {
        {{"nozzle_temperature", "210"}, {"filament_flow_ratio", "0.9"}},
        {{"nozzle_temperature", "240"}, {"filament_flow_ratio", "1.1"}},
    };
    REQUIRE(orca::web::profile_selection_valid(catalog, selection));
    config = orca::web::detail::profile_config(selection, error);
    INFO(error);
    REQUIRE_FALSE(config.empty());
    nozzle_temperatures = config.option<Slic3r::ConfigOptionInts>("nozzle_temperature");
    const auto* flow_ratios = config.option<Slic3r::ConfigOptionFloats>("filament_flow_ratio");
    REQUIRE(nozzle_temperatures != nullptr);
    REQUIRE(flow_ratios != nullptr);
    INFO("filament_self_index=" << config.opt_serialize("filament_self_index"));
    INFO("nozzle_temperature=" << nozzle_temperatures->serialize());
    INFO("filament_flow_ratio=" << flow_ratios->serialize());
    const auto* self_index = config.option<Slic3r::ConfigOptionInts>("filament_self_index");
    REQUIRE(self_index != nullptr);
    REQUIRE(self_index->values.size() == nozzle_temperatures->values.size());
    REQUIRE(self_index->values.size() == flow_ratios->values.size());
    std::array<bool, 2> saw_slot{};
    for (std::size_t column = 0; column < self_index->values.size(); ++column) {
        const int slot = self_index->values[column];
        if (slot == 1) {
            CHECK(nozzle_temperatures->values[column] == 210);
            CHECK_THAT(flow_ratios->values[column], Catch::Matchers::WithinAbs(0.9, 1e-9));
            saw_slot[0] = true;
        } else if (slot == 2) {
            CHECK(nozzle_temperatures->values[column] == 240);
            CHECK_THAT(flow_ratios->values[column], Catch::Matchers::WithinAbs(1.1, 1e-9));
            saw_slot[1] = true;
        } else {
            FAIL("Unexpected filament_self_index slot " << slot);
        }
    }
    CHECK(saw_slot[0]);
    CHECK(saw_slot[1]);

    selection.filament_overrides.resize(1);
    CHECK_FALSE(orca::web::profile_selection_valid(catalog, selection));
    selection.filament_overrides.resize(2);
    selection.filament_overrides[0] = {{"layer_height", "0.2"}};
    config = orca::web::detail::profile_config(selection, error);
    CHECK(config.empty());
    CHECK(error.find("cannot be overridden per filament slot") != std::string::npos);
    selection.filament_overrides[0] = {{"nozzle_temperature", "210"}, {"filament_flow_ratio", "0.9"}};

    const auto object_definitions =
        orca::web::model_setting_definitions(selection, orca::web::NativeSettingScope::object);
    CHECK(std::any_of(object_definitions.begin(), object_definitions.end(),
                      [](const orca::web::NativeSettingDefinition& definition) {
                          return definition.key == "outer_wall_filament_id";
                      }));
    CHECK(std::any_of(object_definitions.begin(), object_definitions.end(),
                      [](const orca::web::NativeSettingDefinition& definition) {
                          return definition.key == "support_filament";
                      }));

    selection.filament_map = {1, multi->extruder_count + 1};
    CHECK_FALSE(orca::web::profile_selection_valid(catalog, selection));
    selection.filament_map = {1, 2};
    selection.additional_filaments = {"not-a-filament"};
    CHECK_FALSE(orca::web::profile_selection_valid(catalog, selection));
}

TEST_CASE("Object and part setting catalogs expose native process overrides", "[WebGuiProfiles]")
{
    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const orca::web::ProfileSelection selection = orca::web::default_profile_selection(catalog);

    const auto object_definitions = orca::web::model_setting_definitions(selection, orca::web::NativeSettingScope::object);
    const auto part_definitions = orca::web::model_setting_definitions(selection, orca::web::NativeSettingScope::part);
    REQUIRE(object_definitions.size() > 50);
    REQUIRE(part_definitions.size() > 50);
    const auto contains = [](const std::vector<orca::web::NativeSettingDefinition>& definitions,
                             const std::string& key) {
        return std::any_of(definitions.begin(), definitions.end(),
                           [&](const orca::web::NativeSettingDefinition& definition) { return definition.key == key; });
    };
    CHECK(contains(object_definitions, "layer_height"));
    CHECK(contains(object_definitions, "brim_width"));
    CHECK(contains(object_definitions, "wall_loops"));
    CHECK(contains(object_definitions, "sparse_infill_density"));
    CHECK_FALSE(contains(part_definitions, "layer_height"));
    CHECK_FALSE(contains(part_definitions, "brim_width"));
    CHECK(contains(part_definitions, "wall_loops"));
    CHECK(contains(part_definitions, "sparse_infill_density"));
    CHECK_FALSE(contains(object_definitions, "extruder"));
    CHECK_FALSE(contains(object_definitions, "support_filament"));
    CHECK_FALSE(contains(object_definitions, "outer_wall_filament_id"));
    CHECK_FALSE(contains(object_definitions, "printer_technology"));
    CHECK_FALSE(contains(part_definitions, "range_spiral_mode"));

    std::string error;
    const auto object_values = orca::web::validate_model_overrides(
        selection, orca::web::NativeSettingScope::object,
        {{"layer_height", "0.3"}, {"wall_loops", "4"}, {"enable_support", "1"}}, error);
    INFO(error);
    REQUIRE(object_values);
    CHECK(object_values->at("layer_height") == "0.3");
    CHECK(object_values->at("wall_loops") == "4");

    const auto part_values = orca::web::validate_model_overrides(
        selection, orca::web::NativeSettingScope::part,
        {{"wall_loops", "3"}, {"sparse_infill_density", "30%"}}, error);
    INFO(error);
    REQUIRE(part_values);
    CHECK(part_values->at("wall_loops") == "3");
    CHECK(part_values->at("sparse_infill_density") == "30%");

    CHECK_FALSE(orca::web::validate_model_overrides(
        selection, orca::web::NativeSettingScope::part, {{"layer_height", "0.3"}}, error));
    CHECK_FALSE(orca::web::validate_model_overrides(
        selection, orca::web::NativeSettingScope::object, {{"layer_height", "100"}}, error));
    CHECK_FALSE(orca::web::validate_model_overrides(
        selection, orca::web::NativeSettingScope::object, {{"support_filament", "1"}}, error));
}

TEST_CASE("Object and part overrides are applied to the native model", "[WebGuiProfiles]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "cube.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));

    orca::web::ModelFile input{
        1,
        "cube.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    orca::web::ModelObjectState object{"Cube", 1, true, true, {{"Shell", "normal_part", true}}};
    object.config_resolved = true;
    object.config = {{"layer_height", "0.5"}};
    object.parts.front().config_resolved = true;
    object.parts.front().config = {{"wall_loops", "3"}};
    object.layer_profile_resolved = true;
    object.layer_height_profile = {0.0, 0.2, 4.0, 0.3, 10.0, 0.2};
    input.objects = {object};

    Slic3r::Model native = Slic3r::Model::read_from_file(model_path.string());
    REQUIRE(native.objects.size() == 1);
    REQUIRE(native.objects.front()->volumes.size() == 1);
    orca::web::detail::apply_model_structure(native, input);
    const auto* object_layer_height = native.objects[0]->config.get().option<Slic3r::ConfigOptionFloat>("layer_height");
    const auto* part_wall_loops =
        native.objects[0]->volumes[0]->config.get().option<Slic3r::ConfigOptionInt>("wall_loops");
    REQUIRE(object_layer_height != nullptr);
    REQUIRE(part_wall_loops != nullptr);
    CHECK_THAT(object_layer_height->value, Catch::Matchers::WithinAbs(0.5, 1e-9));
    CHECK(part_wall_loops->value == 3);
    CHECK(native.objects[0]->layer_height_profile.get() == object.layer_height_profile);

    input.objects.front().config.clear();
    input.objects.front().config_resolved = true;
    input.objects.front().layer_height_profile.clear();
    orca::web::detail::apply_model_structure(native, input);
    CHECK(native.objects[0]->config.get().option("layer_height") == nullptr);
    CHECK(native.objects[0]->volumes[0]->config.get().option("wall_loops") != nullptr);
    CHECK(native.objects[0]->layer_height_profile.empty());
}

TEST_CASE("Web primitive parts become native modifier volumes", "[WebGuiProfiles]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "primitives.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));

    orca::web::ModelFile input{
        1,
        "primitives.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    orca::web::ModelPartState original;
    original.name = "Shell";
    orca::web::ModelPartState primitive;
    primitive.name = "Cutout";
    primitive.kind = "negative_part";
    primitive.primitive_shape = "cube";
    primitive.primitive_size = {4.0, 4.0, 6.0};
    primitive.primitive_offset = {2.0, -1.0, 3.0};
    input.objects = {{"Cube", 1, true, true, {original, primitive}}};

    Slic3r::Model native = Slic3r::Model::read_from_file(model_path.string());
    REQUIRE(native.objects.size() == 1);
    orca::web::detail::apply_model_primitives(native, input);
    orca::web::detail::apply_model_transform(native, input.transform);
    orca::web::detail::apply_model_structure(native, input);
    REQUIRE(native.objects[0]->volumes.size() == 2);
    CHECK(native.objects[0]->volumes[0]->type() == Slic3r::ModelVolumeType::MODEL_PART);
    CHECK(native.objects[0]->volumes[1]->type() == Slic3r::ModelVolumeType::NEGATIVE_VOLUME);
    CHECK(native.objects[0]->volumes[1]->name == "Cutout");
    const Slic3r::ModelVolume& cut = *native.objects[0]->volumes[1];
    const Slic3r::BoundingBoxf3 cut_bbox = cut.mesh().transformed_bounding_box(cut.get_matrix());
    CHECK_THAT(cut_bbox.size().x(), Catch::Matchers::WithinAbs(4.0, 1e-4));
    CHECK_THAT(cut_bbox.size().y(), Catch::Matchers::WithinAbs(4.0, 1e-4));
    CHECK_THAT(cut_bbox.size().z(), Catch::Matchers::WithinAbs(6.0, 1e-4));
    CHECK_THAT(cut_bbox.center().x(), Catch::Matchers::WithinAbs(7.0, 1e-4));
    CHECK_THAT(cut_bbox.center().y(), Catch::Matchers::WithinAbs(4.0, 1e-4));
    CHECK_THAT(cut_bbox.center().z(), Catch::Matchers::WithinAbs(8.0, 1e-4));
}

TEST_CASE("A web part kind is applied to the native model volume", "[WebGuiProfiles]")
{
    Slic3r::TriangleMesh mesh = Slic3r::Test::cube(10.0);
    Slic3r::Model model;
    Slic3r::ModelObject* object = model.add_object("Body", "body.stl", mesh);
    REQUIRE(object != nullptr);
    object->add_volume(Slic3r::TriangleMesh(mesh));
    REQUIRE(object->volumes.size() == 2);

    orca::web::ModelFile input{
        1,
        "body.3mf",
        "model/3mf",
        {},
        0,
    };
    orca::web::ModelObjectState state{
        "Body", 1, true, true,
        {{"Shell", "normal_part", true}, {"Cut", "modifier_part", true}},
    };
    state.parts[0].config_resolved = true;
    state.parts[1].config_resolved = true;
    input.objects = {state};

    orca::web::detail::apply_model_structure(model, input);
    CHECK(object->volumes[0]->type() == Slic3r::ModelVolumeType::MODEL_PART);
    CHECK(object->volumes[1]->type() == Slic3r::ModelVolumeType::PARAMETER_MODIFIER);

    input.objects[0].parts[1].kind = "negative_part";
    orca::web::detail::apply_model_structure(model, input);
    CHECK(object->volumes[1]->type() == Slic3r::ModelVolumeType::NEGATIVE_VOLUME);

    input.objects[0].parts[1].kind = "support_blocker";
    orca::web::detail::apply_model_structure(model, input);
    CHECK(object->volumes[1]->type() == Slic3r::ModelVolumeType::SUPPORT_BLOCKER);

    input.objects[0].parts[1].kind = "painted_modifier";
    orca::web::detail::apply_model_structure(model, input);
    CHECK(object->volumes[1]->type() == Slic3r::ModelVolumeType::SUPPORT_BLOCKER);
}

TEST_CASE("A web project archive preserves geometry and selected profiles", "[WebGuiProject]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "cube.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));
    auto input = orca::web::ModelFile{
        1,
        "cube.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    input.transform.scale = 2.0;
    auto second = input;
    second.id = 2;
    second.client_name = "second.stl";
    second.transform = {};
    second.plate_id = 2;
    input.objects = {{"Named cube", 1, true, false, {{"Named shell", "normal_part", true}}}};
    input.objects.front().config_resolved = true;
    input.objects.front().config = {{"layer_height", "0.4"}, {"brim_width", "3"}};
    input.objects.front().layer_profile_resolved = true;
    input.objects.front().layer_height_profile = {0.0, 0.4, 10.0, 0.3, 20.0, 0.2};
    input.objects.front().parts.front().config_resolved = true;
    input.objects.front().parts.front().config = {{"wall_loops", "2"}};
    orca::web::ModelPartState primitive;
    primitive.name = "Hole cutter";
    primitive.kind = "negative_part";
    primitive.primitive_shape = "cube";
    primitive.primitive_size = {3.0, 3.0, 6.0};
    input.objects.front().parts.push_back(primitive);

    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    auto profiles = orca::web::default_profile_selection(catalog);
    profiles.overrides["layer_height"] = "0.25";
    profiles.overrides["enable_support"] = "1";
    profiles.native_overrides["fuzzy_skin_thickness"] = "0.45";
    profiles.native_overrides["tree_support_wall_count"] = "2";
    const auto project_path = temporary.path / "round-trip.3mf";
    const orca::web::PlateSettings front_settings{
        orca::web::PlateBedType::textured_pei,
        orca::web::PlatePrintSequence::by_object,
        orca::web::PlateSpiralMode::on,
        true,
        45.0,
        {2, 1},
        {{2, 3, {1, 2}}, {4, std::nullopt, {2, 1}}},
    };
    const orca::web::PlateSettings rear_settings{
        orca::web::PlateBedType::cool,
        orca::web::PlatePrintSequence::by_layer,
        orca::web::PlateSpiralMode::off,
    };
    const std::vector<orca::web::ModelPlate> plates{
        {1, "Front", front_settings},
        {2, "Rear", rear_settings},
    };

    std::promise<orca::web::ProjectFileResult> saved;
    auto save_future = saved.get_future();
    orca::web::ProjectFileJob save_job;
    REQUIRE(save_job.start_save({input, second}, plates, 2, profiles, project_path,
                                [&saved](orca::web::ProjectFileResult result) { saved.set_value(std::move(result)); }));
    REQUIRE(save_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    const auto save_result = save_future.get();
    REQUIRE(save_result.success);
    CHECK(save_result.bytes > 0);
    REQUIRE(std::filesystem::exists(save_result.project_path));

    std::promise<orca::web::ProjectFileResult> inspected;
    auto inspect_future = inspected.get_future();
    orca::web::ProjectFileJob inspect_job;
    REQUIRE(inspect_job.start_inspection(save_result.project_path,
                                         [&inspected](orca::web::ProjectFileResult result) {
                                             inspected.set_value(std::move(result));
                                         }));
    REQUIRE(inspect_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    const auto inspect_result = inspect_future.get();
    REQUIRE(inspect_result.success);
    CHECK(inspect_result.profiles.printer == profiles.printer);
    CHECK(inspect_result.profiles.process == profiles.process);
    CHECK(inspect_result.profiles.filament == profiles.filament);
    CHECK(inspect_result.profiles.vendor == profiles.vendor);
    CHECK(inspect_result.profiles.overrides.size() == 2);
    CHECK(inspect_result.profiles.overrides.at("layer_height") == "0.25");
    CHECK(inspect_result.profiles.overrides.at("enable_support") == "1");
    CHECK(inspect_result.profiles.overrides.find("line_width") == inspect_result.profiles.overrides.end());
    CHECK(inspect_result.profiles.native_overrides == profiles.native_overrides);
    REQUIRE(inspect_result.restored_plates.size() == 2);
    CHECK(inspect_result.restored_plates[0].name == "Front");
    CHECK(inspect_result.restored_plates[0].settings == front_settings);
    CHECK(inspect_result.restored_plates[1].name == "Rear");
    CHECK(inspect_result.restored_plates[1].settings == rear_settings);
    CHECK(inspect_result.restored_active_plate_index == 1);
    REQUIRE(inspect_result.restored_models.size() == 2);
    CHECK(inspect_result.restored_models.front().client_name == "cube.stl");
    CHECK(inspect_result.restored_models.front().media_type == "model/stl");
    CHECK(inspect_result.restored_models.front().bytes == input.size_bytes);
    CHECK(inspect_result.restored_models.front().transform.scale == 2.0);
    CHECK(inspect_result.restored_models.front().plate_index == 0);
    CHECK(inspect_result.restored_models[1].client_name == "second.stl");
    CHECK(inspect_result.restored_models[1].plate_index == 1);
    REQUIRE(inspect_result.restored_models[0].objects.size() == 1);
    CHECK(inspect_result.restored_models[0].objects.front().name == "Named cube");
    CHECK_FALSE(inspect_result.restored_models[0].objects.front().printable);
    CHECK(inspect_result.restored_models[0].objects.front().config_resolved);
    CHECK(inspect_result.restored_models[0].objects.front().config == input.objects.front().config);
    CHECK(inspect_result.restored_models[0].objects.front().layer_profile_resolved);
    CHECK(inspect_result.restored_models[0].objects.front().layer_height_profile ==
          input.objects.front().layer_height_profile);
    CHECK(inspect_result.restored_models[0].objects.front().parts.front().config_resolved);
    CHECK(inspect_result.restored_models[0].objects.front().parts.front().config ==
          input.objects.front().parts.front().config);
    REQUIRE(inspect_result.restored_models[0].objects.front().parts.size() == 2);
    CHECK(inspect_result.restored_models[0].objects.front().parts[1].primitive_shape == "cube");
    CHECK(inspect_result.restored_models[0].objects.front().parts[1].primitive_size ==
          std::vector<double>({3.0, 3.0, 6.0}));
    REQUIRE(inspect_result.restored_models[0].objects.front().instances.size() == 1);
    CHECK_FALSE(inspect_result.restored_models[0].objects.front().instances.front().printable);
    REQUIRE(std::filesystem::exists(inspect_result.restored_models.front().path));
    const auto original_bytes = std::filesystem::file_size(model_path);
    const auto restored_bytes = std::filesystem::file_size(inspect_result.restored_models.front().path);
    CHECK(restored_bytes == original_bytes);

    Slic3r::DynamicPrintConfig native_config;
    Slic3r::ConfigSubstitutionContext native_substitutions{Slic3r::ForwardCompatibilitySubstitutionRule::Enable};
    Slic3r::Model native_model;
    Slic3r::PlateDataPtrs native_plates;
    struct PlateGuard
    {
        Slic3r::PlateDataPtrs& plates;
        ~PlateGuard() { Slic3r::release_PlateData_list(plates); }
    } native_plate_guard{native_plates};
    bool is_bbl = false;
    bool is_orca = false;
    Slic3r::Semver version;
    REQUIRE(Slic3r::load_bbs_3mf(save_result.project_path.string().c_str(), &native_config,
                                 &native_substitutions, &native_model, &native_plates, nullptr,
                                 &is_bbl, &is_orca, &version, nullptr,
                                 Slic3r::LoadStrategy::LoadModel | Slic3r::LoadStrategy::LoadConfig));
    const auto* native_thickness = native_config.option<Slic3r::ConfigOptionFloat>("fuzzy_skin_thickness");
    const auto* native_support_walls = native_config.option<Slic3r::ConfigOptionInt>("tree_support_wall_count");
    REQUIRE(native_thickness != nullptr);
    REQUIRE(native_support_walls != nullptr);
    CHECK_THAT(native_thickness->value, Catch::Matchers::WithinAbs(0.45, 1e-9));
    CHECK(native_support_walls->value == 2);
    CHECK(native_model.objects.size() == 2);
    CHECK(native_model.objects[0]->name == "Named cube");
    CHECK_FALSE(native_model.objects[0]->printable);
    CHECK(native_model.objects[0]->layer_height_profile.get() == input.objects.front().layer_height_profile);
    const auto* native_object_layer_height =
        native_model.objects[0]->config.get().option<Slic3r::ConfigOptionFloat>("layer_height");
    const auto* native_object_brim_width =
        native_model.objects[0]->config.get().option<Slic3r::ConfigOptionFloat>("brim_width");
    REQUIRE(native_object_layer_height != nullptr);
    REQUIRE(native_object_brim_width != nullptr);
    CHECK_THAT(native_object_layer_height->value, Catch::Matchers::WithinAbs(0.4, 1e-9));
    CHECK_THAT(native_object_brim_width->value, Catch::Matchers::WithinAbs(3.0, 1e-9));
    REQUIRE(native_model.objects[0]->volumes.size() == 2);
    CHECK(native_model.objects[0]->volumes[0]->name == "Named shell");
    CHECK(native_model.objects[0]->volumes[1]->name == "Hole cutter");
    CHECK(native_model.objects[0]->volumes[1]->type() == Slic3r::ModelVolumeType::NEGATIVE_VOLUME);
    const Slic3r::BoundingBoxf3 cutter_bbox = native_model.objects[0]->volumes[1]->mesh().transformed_bounding_box(
        native_model.objects[0]->volumes[1]->get_matrix());
    CHECK_THAT(cutter_bbox.size().x(), Catch::Matchers::WithinAbs(6.0, 1e-3));
    CHECK_THAT(cutter_bbox.size().y(), Catch::Matchers::WithinAbs(6.0, 1e-3));
    CHECK_THAT(cutter_bbox.size().z(), Catch::Matchers::WithinAbs(12.0, 1e-3));
    const auto* native_part_wall_loops =
        native_model.objects[0]->volumes[0]->config.get().option<Slic3r::ConfigOptionInt>("wall_loops");
    REQUIRE(native_part_wall_loops != nullptr);
    CHECK(native_part_wall_loops->value == 2);
    REQUIRE(native_plates.size() == 2);
    CHECK(native_plates[0]->plate_name == "Front");
    CHECK(native_plates[1]->plate_name == "Rear");
    REQUIRE(native_plates[0]->objects_and_instances.size() == 1);
    REQUIRE(native_plates[1]->objects_and_instances.size() == 1);
    CHECK(native_plates[0]->objects_and_instances[0].first == 0);
    CHECK(native_plates[1]->objects_and_instances[0].first == 1);
    const auto* front_bed = native_plates[0]->config.option<Slic3r::ConfigOptionEnum<Slic3r::BedType>>("curr_bed_type");
    const auto* front_sequence =
        native_plates[0]->config.option<Slic3r::ConfigOptionEnum<Slic3r::PrintSequence>>("print_sequence");
    const auto* front_spiral = native_plates[0]->config.option<Slic3r::ConfigOptionBool>("spiral_mode");
    REQUIRE(front_bed != nullptr);
    REQUIRE(front_sequence != nullptr);
    REQUIRE(front_spiral != nullptr);
    CHECK(front_bed->value == Slic3r::btPTE);
    CHECK(front_sequence->value == Slic3r::PrintSequence::ByObject);
    CHECK(front_spiral->value);
    CHECK(native_plates[0]->locked);
    const auto* front_skirt = native_plates[0]->config.option<Slic3r::ConfigOptionFloat>("skirt_start_angle");
    const auto* front_filaments =
        native_plates[0]->config.option<Slic3r::ConfigOptionInts>("first_layer_print_sequence");
    REQUIRE(front_skirt != nullptr);
    REQUIRE(front_filaments != nullptr);
    CHECK_THAT(front_skirt->value, Catch::Matchers::WithinAbs(45.0, 1e-9));
    CHECK(front_filaments->values == std::vector<int>({2, 1}));
    const auto* front_other =
        native_plates[0]->config.option<Slic3r::ConfigOptionInts>("other_layers_print_sequence");
    const auto* front_other_nums =
        native_plates[0]->config.option<Slic3r::ConfigOptionInt>("other_layers_print_sequence_nums");
    REQUIRE(front_other != nullptr);
    REQUIRE(front_other_nums != nullptr);
    CHECK(front_other_nums->value == 2);
    CHECK(front_other->values == std::vector<int>({2, 3, 1, 2, 4, 2147483646, 2, 1}));
    const auto* rear_bed = native_plates[1]->config.option<Slic3r::ConfigOptionEnum<Slic3r::BedType>>("curr_bed_type");
    const auto* rear_sequence =
        native_plates[1]->config.option<Slic3r::ConfigOptionEnum<Slic3r::PrintSequence>>("print_sequence");
    const auto* rear_spiral = native_plates[1]->config.option<Slic3r::ConfigOptionBool>("spiral_mode");
    REQUIRE(rear_bed != nullptr);
    REQUIRE(rear_sequence != nullptr);
    REQUIRE(rear_spiral != nullptr);
    CHECK(rear_bed->value == Slic3r::btPC);
    CHECK(rear_sequence->value == Slic3r::PrintSequence::ByLayer);
    CHECK_FALSE(rear_spiral->value);
}

TEST_CASE("A web project round-trips multiple filament slots and extruder maps", "[WebGuiProject]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "multi.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));
    orca::web::ModelFile input{
        1,
        "multi.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };

    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const orca::web::PrinterProfiles* printer = nullptr;
    const orca::web::ProcessProfiles* process = nullptr;
    for (const orca::web::PrinterProfiles& candidate_printer : catalog.printers) {
        if (candidate_printer.extruder_count < 2)
            continue;
        for (const orca::web::ProcessProfiles& candidate_process : candidate_printer.processes) {
            if (candidate_process.filaments.size() >= 2) {
                printer = &candidate_printer;
                process = &candidate_process;
                break;
            }
        }
        if (printer != nullptr)
            break;
    }
    REQUIRE(printer != nullptr);
    REQUIRE(process != nullptr);

    orca::web::ProfileSelection profiles;
    profiles.vendor = catalog.vendor;
    profiles.printer = printer->name;
    profiles.process = process->name;
    profiles.filament = process->filaments[0];
    profiles.additional_filaments = {process->filaments[1]};
    profiles.filament_map = {1, 2};
    profiles.filament_overrides = {
        {{"nozzle_temperature", "210"}, {"filament_flow_ratio", "0.9"}},
        {{"nozzle_temperature", "240"}, {"filament_flow_ratio", "1.1"}},
    };
    const auto project_path = temporary.path / "multi-filament.3mf";
    const std::vector<orca::web::ModelPlate> plates{{1, "Plate 1", {}}};

    std::promise<orca::web::ProjectFileResult> saved;
    auto save_future = saved.get_future();
    orca::web::ProjectFileJob save_job;
    REQUIRE(save_job.start_save({input}, plates, 1, profiles, project_path,
                                [&saved](orca::web::ProjectFileResult result) {
                                    saved.set_value(std::move(result));
                                }));
    REQUIRE(save_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    REQUIRE(save_future.get().success);

    std::promise<orca::web::ProjectFileResult> inspected;
    auto inspect_future = inspected.get_future();
    orca::web::ProjectFileJob inspect_job;
    REQUIRE(inspect_job.start_inspection(project_path,
                                         [&inspected](orca::web::ProjectFileResult result) {
                                             inspected.set_value(std::move(result));
                                         }));
    REQUIRE(inspect_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    const auto inspected_result = inspect_future.get();
    REQUIRE(inspected_result.success);
    CHECK(inspected_result.profiles.printer == printer->name);
    CHECK(inspected_result.profiles.process == process->name);
    CHECK(inspected_result.profiles.filament == process->filaments[0]);
    CHECK(inspected_result.profiles.additional_filaments == std::vector<std::string>({process->filaments[1]}));
    CHECK(inspected_result.profiles.filament_map == std::vector<std::uint32_t>({1, 2}));
    CHECK(inspected_result.profiles.filament_overrides == profiles.filament_overrides);

    Slic3r::DynamicPrintConfig native_config;
    Slic3r::ConfigSubstitutionContext substitutions{Slic3r::ForwardCompatibilitySubstitutionRule::Enable};
    Slic3r::Model native_model;
    Slic3r::PlateDataPtrs native_plates;
    struct PlateGuard
    {
        Slic3r::PlateDataPtrs& plates;
        ~PlateGuard() { Slic3r::release_PlateData_list(plates); }
    } guard{native_plates};
    bool is_bbl = false;
    bool is_orca = false;
    Slic3r::Semver version;
    REQUIRE(Slic3r::load_bbs_3mf(project_path.string().c_str(), &native_config, &substitutions, &native_model,
                                 &native_plates, nullptr, &is_bbl, &is_orca, &version, nullptr,
                                 Slic3r::LoadStrategy::LoadModel | Slic3r::LoadStrategy::LoadConfig));
    const auto* ids = native_config.option<Slic3r::ConfigOptionStrings>("filament_settings_id");
    const auto* map = native_config.option<Slic3r::ConfigOptionInts>("filament_map");
    const auto* mode = native_config.option<Slic3r::ConfigOptionEnum<Slic3r::FilamentMapMode>>("filament_map_mode");
    const auto* temperatures = native_config.option<Slic3r::ConfigOptionInts>("nozzle_temperature");
    const auto* flow_ratios = native_config.option<Slic3r::ConfigOptionFloats>("filament_flow_ratio");
    const auto* self_index = native_config.option<Slic3r::ConfigOptionInts>("filament_self_index");
    REQUIRE(ids != nullptr);
    REQUIRE(map != nullptr);
    REQUIRE(mode != nullptr);
    REQUIRE(temperatures != nullptr);
    REQUIRE(flow_ratios != nullptr);
    REQUIRE(self_index != nullptr);
    CHECK(ids->values.size() == 2);
    CHECK(map->values == std::vector<int>({1, 2}));
    CHECK(mode->value == Slic3r::FilamentMapMode::fmmManual);
    REQUIRE(self_index->values.size() == temperatures->values.size());
    REQUIRE(self_index->values.size() == flow_ratios->values.size());
    std::array<bool, 2> saw_slot{};
    for (std::size_t column = 0; column < self_index->values.size(); ++column) {
        if (self_index->values[column] == 1) {
            CHECK(temperatures->values[column] == 210);
            CHECK_THAT(flow_ratios->values[column], Catch::Matchers::WithinAbs(0.9, 1e-9));
            saw_slot[0] = true;
        } else if (self_index->values[column] == 2) {
            CHECK(temperatures->values[column] == 240);
            CHECK_THAT(flow_ratios->values[column], Catch::Matchers::WithinAbs(1.1, 1e-9));
            saw_slot[1] = true;
        } else {
            FAIL("Unexpected filament_self_index slot");
        }
    }
    CHECK(saw_slot[0]);
    CHECK(saw_slot[1]);
}

TEST_CASE("Automatic backup archives survive session rotation", "[WebGuiProject]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "backup.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));
    orca::web::ModelFile input{
        1,
        "backup.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    input.objects = {{"Backup body", 1, true, true, {{"Shell", "normal_part", true}}}};

    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const orca::web::ProfileSelection profiles = orca::web::default_profile_selection(catalog);
    const std::vector<orca::web::ModelPlate> plates{{1, "Recovery plate", {}}};

    orca::web::SessionBackup backups(temporary.path / "backups");
    const std::string token = orca::web::SessionBackup::new_token();
    REQUIRE(orca::web::SessionBackup::valid_token(token));
    std::string error;
    REQUIRE(backups.prepare(token, error));
    const auto working = backups.working_path(token, 1);
    const auto archive = backups.archive_path(token);

    std::promise<orca::web::ProjectFileResult> saved;
    auto save_future = saved.get_future();
    orca::web::ProjectFileJob save_job;
    REQUIRE(save_job.start_save({input}, plates, 1, profiles, working,
                                [&saved](orca::web::ProjectFileResult result) {
                                    saved.set_value(std::move(result));
                                }));
    REQUIRE(save_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    const auto saved_result = save_future.get();
    INFO(saved_result.error);
    REQUIRE(saved_result.success);
    std::filesystem::rename(saved_result.project_path, archive);
    CHECK(backups.exists(token));
    CHECK_FALSE(std::filesystem::exists(working));

    std::promise<orca::web::ProjectFileResult> inspected;
    auto inspect_future = inspected.get_future();
    orca::web::ProjectFileJob inspect_job;
    REQUIRE(inspect_job.start_inspection(archive, [&inspected](orca::web::ProjectFileResult result) {
        inspected.set_value(std::move(result));
    }));
    REQUIRE(inspect_future.wait_for(std::chrono::seconds(30)) == std::future_status::ready);
    const auto inspected_result = inspect_future.get();
    INFO(inspected_result.error);
    REQUIRE(inspected_result.success);
    REQUIRE(inspected_result.restored_models.size() == 1);
    CHECK(inspected_result.restored_models.front().client_name == "backup.stl");
    REQUIRE(inspected_result.restored_plates.size() == 1);
    CHECK(inspected_result.restored_plates.front().name == "Recovery plate");
    REQUIRE(inspected_result.restored_models.front().objects.size() == 1);
    CHECK(inspected_result.restored_models.front().objects.front().name == "Backup body");
    if (!inspected_result.restored_directory.empty()) {
        std::error_code cleanup_error;
        std::filesystem::remove_all(inspected_result.restored_directory, cleanup_error);
    }
    CHECK(backups.discard(token));
    CHECK_FALSE(backups.exists(token));
}

TEST_CASE("A web model preview contains shaded triangles and camera bounds", "[WebGuiPreview]")
{
    TemporaryDirectory temporary;
    const auto          model_path = temporary.path / "cube.stl";
    Slic3r::TriangleMesh mesh       = Slic3r::Test::cube(10.0);
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &mesh, true));
    auto input = orca::web::ModelFile{
        1,
        "cube.stl",
        "model/stl",
        model_path,
        std::filesystem::file_size(model_path),
    };
    input.transform.scale = 2.0;

    std::promise<orca::web::ModelPreviewResult> completed;
    auto future = completed.get_future();
    orca::web::ModelPreviewJob job;
    REQUIRE(job.start(
        {input},
        [&completed](orca::web::ModelPreviewResult result) { completed.set_value(std::move(result)); },
        {{{0.0, 0.0}, {100.0, 0.0}, {100.0, 100.0}, {0.0, 100.0}}}));
    REQUIRE(future.wait_for(std::chrono::seconds(15)) == std::future_status::ready);

    const auto result = future.get();
    REQUIRE(result.success);
    REQUIRE(result.structures.size() == 1);
    CHECK(result.structures.front().model_id == input.id);
    REQUIRE(result.structures.front().objects.size() == 1);
    CHECK_FALSE(result.structures.front().objects.front().name.empty());
    CHECK(result.structures.front().objects.front().instance_count == 1);
    CHECK(result.structures.front().objects.front().printable);
    REQUIRE(result.structures.front().objects.front().instances.size() == 1);
    CHECK(result.structures.front().objects.front().instances.front().visible);
    CHECK(result.structures.front().objects.front().instances.front().printable);
    REQUIRE(result.structures.front().objects.front().parts.size() == 1);
    CHECK(result.structures.front().objects.front().parts.front().kind == "normal_part");
    REQUIRE(result.data.triangles > 0);
    REQUIRE(result.data.model_ranges.size() == 1);
    CHECK(result.data.model_ranges.front().model_id == input.id);
    CHECK(result.data.model_ranges.front().vertex_count == result.data.triangles * 3);
    CHECK(result.data.model_ranges.front().minimum[0] < result.data.model_ranges.front().maximum[0]);
    CHECK(result.data.model_ranges.front().minimum[1] < result.data.model_ranges.front().maximum[1]);
    CHECK(result.data.model_ranges.front().minimum[2] < result.data.model_ranges.front().maximum[2]);
    CHECK_THAT(result.data.bed_center[0], Catch::Matchers::WithinAbs(50.0, 0.001));
    CHECK_THAT(result.data.bed_center[1], Catch::Matchers::WithinAbs(50.0, 0.001));
    CHECK(result.data.bed_rectangular);
    CHECK_THAT(result.data.bed_minimum[0], Catch::Matchers::WithinAbs(0.0, 0.001));
    CHECK_THAT(result.data.bed_maximum[0], Catch::Matchers::WithinAbs(100.0, 0.001));
    CHECK(result.data.bed_vertex_count == 6);
    CHECK(result.data.bed_first_vertex == result.data.triangles * 3);
    CHECK(result.data.vertices.size() == result.data.triangles * 18 + result.data.bed_vertex_count * 6);
    CHECK(result.data.radius > 50.0f);

    input.objects = result.structures.front().objects;
    input.objects.front().config_resolved = true;
    input.objects.front().config = {{"layer_height", "0.35"}};
    input.objects.front().parts.front().visible = false;
    input.objects.front().parts.front().config_resolved = true;
    input.objects.front().parts.front().config = {{"wall_loops", "2"}};
    std::promise<orca::web::ModelPreviewResult> hidden_completed;
    auto hidden_future = hidden_completed.get_future();
    orca::web::ModelPreviewJob hidden_job;
    REQUIRE(hidden_job.start(
        {input},
        [&hidden_completed](orca::web::ModelPreviewResult hidden_result) {
            hidden_completed.set_value(std::move(hidden_result));
        },
        {{{0.0, 0.0}, {100.0, 0.0}, {100.0, 100.0}, {0.0, 100.0}}}));
    REQUIRE(hidden_future.wait_for(std::chrono::seconds(15)) == std::future_status::ready);
    const auto hidden_result = hidden_future.get();
    CHECK_FALSE(hidden_result.success);
    CHECK(hidden_result.error.find("hidden") != std::string::npos);
    REQUIRE(hidden_result.structures.size() == 1);
    CHECK_FALSE(hidden_result.structures.front().objects.front().parts.front().visible);
    CHECK(hidden_result.structures.front().objects.front().config_resolved);
    CHECK(hidden_result.structures.front().objects.front().config == input.objects.front().config);
    CHECK(hidden_result.structures.front().objects.front().parts.front().config_resolved);
    CHECK(hidden_result.structures.front().objects.front().parts.front().config ==
          input.objects.front().parts.front().config);
}
