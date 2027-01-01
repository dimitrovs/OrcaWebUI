#ifdef ORCA_WEBGUI_HAS_LIBSLIC3R
#define NANOSVG_IMPLEMENTATION
#include <nanosvg/nanosvg.h>
#define NANOSVGRAST_IMPLEMENTATION
#include <nanosvg/nanosvgrast.h>
#endif

#include "model/SessionStore.hpp"
#include "model/CookieCodec.hpp"
#include "model/PrintOverrides.hpp"
#include "model/ProfilePersistence.hpp"
#include "model/OverrideSetFile.hpp"
#include "model/PrinterConnection.hpp"
#include "model/ServerConfig.hpp"
#include "model/WebPreferences.hpp"
#include "model/WebShortcuts.hpp"
#include "model/ModelTransform.hpp"
#include "model/ModelCamera.hpp"
#include "model/SliceBatchPlan.hpp"
#include "model/SessionBackup.hpp"
#include "model/Localization.hpp"
#include "engine/SliceJob.hpp"
#include "engine/SliceViewState.hpp"
#include "engine/ProfileCatalog.hpp"
#include "engine/ProjectFileJob.hpp"
#include "engine/ProjectFileViewState.hpp"
#include "engine/ProjectManifest.hpp"
#include "engine/ModelPreviewJob.hpp"
#include "engine/ModelPicker.hpp"
#include "engine/AutoOrientJob.hpp"
#include "engine/AutoOrientInternal.hpp"
#include "engine/ModelExportJob.hpp"
#include "engine/GCodeImportJob.hpp"
#include "engine/ModelCutJob.hpp"
#include "engine/ModelSimplifyJob.hpp"
#include "engine/ModelBooleanJob.hpp"
#include "engine/ModelSplitJob.hpp"
#include "engine/ModelRepairJob.hpp"
#include "engine/ModelArrangeJob.hpp"
#include "engine/ModelReplaceJob.hpp"
#include "engine/CalibrationJob.hpp"
#include "engine/ProfileBundleInternal.hpp"
#ifdef ORCA_WEBGUI_HAS_LIBSLIC3R
#include "engine/ToolpathPreview.hpp"
#include <libslic3r/GCode/GCodeProcessor.hpp>
#endif

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <string_view>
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
               ("orcaslicer-webgui-test-" + std::to_string(next.fetch_add(1)));
        std::filesystem::create_directories(path);
    }

    ~TemporaryDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }

    std::filesystem::path path;
};

void write_file(const std::filesystem::path& path, const std::string& contents)
{
    std::ofstream output(path, std::ios::binary);
    output << contents;
}

void append_u32_le(std::string& output, std::uint32_t value)
{
    for (unsigned shift = 0; shift < 32; shift += 8)
        output.push_back(static_cast<char>((value >> shift) & 0xffU));
}

void append_u64_le(std::string& output, std::uint64_t value)
{
    for (unsigned shift = 0; shift < 64; shift += 8)
        output.push_back(static_cast<char>((value >> shift) & 0xffU));
}

void append_double_le(std::string& output, double value)
{
    std::uint64_t bits = 0;
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    append_u64_le(output, bits);
}

void append_block_le(std::string& output, const std::string& value)
{
    append_u32_le(output, static_cast<std::uint32_t>(value.size()));
    output.append(value);
}

std::string single_object_manifest(const char* magic, bool profile_resolved,
                                   const std::vector<double>& profile)
{
    std::string output(magic);
    append_u32_le(output, 1);
    append_u32_le(output, 1);
    append_u32_le(output, 0);
    append_block_le(output, "profile.stl");
    append_block_le(output, "model/stl");
    append_block_le(output, "Metadata/orca_web_sources/0.stl");
    append_u64_le(output, 128);
    for (double value : {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0})
        append_double_le(output, value);
    output.append(3, '\0');
    append_u32_le(output, 0);
    append_u32_le(output, 1);
    append_block_le(output, "Profile object");
    append_u32_le(output, 1);
    output.push_back(1);
    output.push_back(1);
    append_u32_le(output, 0);
    append_u32_le(output, 1);
    output.push_back(1);
    output.push_back(1);
    if (std::string_view(magic) == "OWM12") {
        for (double value : {1.5, -2.5, 30.0})
            append_double_le(output, value);
    }
    output.push_back(0);
    append_u32_le(output, 0);
    if (std::string_view(magic) == "OWM9" || std::string_view(magic) == "OWM10" ||
        std::string_view(magic) == "OWM11" || std::string_view(magic) == "OWM12") {
        output.push_back(profile_resolved ? 1 : 0);
        append_u32_le(output, static_cast<std::uint32_t>(profile.size()));
        for (double value : profile)
            append_double_le(output, value);
    }
    if (std::string_view(magic) == "OWM11" || std::string_view(magic) == "OWM12") {
        output.push_back(1);
        append_u32_le(output, 1);
        for (double value : {3.0, 4.0, -0.5, 2.5})
            append_double_le(output, value);
    }
    append_block_le(output, "Plate 1");
    output.append(3, '\0');
    output.push_back(0);
    output.push_back(0);
    append_u32_le(output, 0);
    append_u32_le(output, 0);
    return output;
}

using PickMatrix = orca::web::ModelPickMatrix4;

PickMatrix pick_perspective(double vertical_fov_degrees, double aspect, double near_plane, double far_plane)
{
    const double radians = vertical_fov_degrees * 3.14159265358979323846 / 180.0;
    const double scale = 1.0 / std::tan(radians * 0.5);
    PickMatrix matrix{};
    matrix[0] = scale / aspect;
    matrix[5] = scale;
    matrix[10] = (far_plane + near_plane) / (near_plane - far_plane);
    matrix[11] = -1.0;
    matrix[14] = 2.0 * far_plane * near_plane / (near_plane - far_plane);
    return matrix;
}

PickMatrix pick_look_at(const std::array<double, 3>& eye, const std::array<double, 3>& target,
                        const std::array<double, 3>& up)
{
    const auto normalize = [](std::array<double, 3> value) {
        const double length = std::sqrt(value[0] * value[0] + value[1] * value[1] + value[2] * value[2]);
        if (length > 0.0)
            for (double& component : value)
                component /= length;
        return value;
    };
    const std::array<double, 3> forward = normalize(
        {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]});
    const std::array<double, 3> side = normalize(
        {forward[1] * up[2] - forward[2] * up[1], forward[2] * up[0] - forward[0] * up[2],
         forward[0] * up[1] - forward[1] * up[0]});
    const std::array<double, 3> camera_up = {
        side[1] * forward[2] - side[2] * forward[1], side[2] * forward[0] - side[0] * forward[2],
        side[0] * forward[1] - side[1] * forward[0]};
    PickMatrix matrix{};
    matrix[0] = side[0];
    matrix[1] = camera_up[0];
    matrix[2] = -forward[0];
    matrix[4] = side[1];
    matrix[5] = camera_up[1];
    matrix[6] = -forward[1];
    matrix[8] = side[2];
    matrix[9] = camera_up[2];
    matrix[10] = -forward[2];
    matrix[12] = -(side[0] * eye[0] + side[1] * eye[1] + side[2] * eye[2]);
    matrix[13] = -(camera_up[0] * eye[0] + camera_up[1] * eye[1] + camera_up[2] * eye[2]);
    matrix[14] = forward[0] * eye[0] + forward[1] * eye[1] + forward[2] * eye[2];
    matrix[15] = 1.0;
    return matrix;
}

void append_pick_triangle(orca::web::ModelPreviewData& data, const std::array<float, 3>& first,
                          const std::array<float, 3>& second, const std::array<float, 3>& third)
{
    for (const auto& point : {first, second, third})
        data.vertices.insert(data.vertices.end(), {point[0], point[1], point[2], 0.0f, 0.0f, 1.0f});
}

void append_pick_square(orca::web::ModelPreviewData& data, float z)
{
    append_pick_triangle(data, {-1.0f, -1.0f, z}, {1.0f, -1.0f, z}, {1.0f, 1.0f, z});
    append_pick_triangle(data, {-1.0f, -1.0f, z}, {1.0f, 1.0f, z}, {-1.0f, 1.0f, z});
}

} // namespace

TEST_CASE("An uploaded model is copied into the browser session", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    const std::string   contents = "solid model\nendsolid model\n";
    write_file(upload, contents);

    const auto store_root = temporary.path / "session";
    {
        orca::web::SessionStore store(store_root);
        const auto result = store.import_file(upload, R"(C:\models\bracket.STL)");

        REQUIRE(result.ok());
        REQUIRE(result.model->client_name == "bracket.STL");
        REQUIRE(result.model->size_bytes == contents.size());
        REQUIRE(std::filesystem::exists(result.model->stored_path));

        const auto models = store.models();
        REQUIRE(models.size() == 1);
        REQUIRE(models.front().stored_path.parent_path() == store_root);
    }

    REQUIRE_FALSE(std::filesystem::exists(store_root));
}

TEST_CASE("Unsupported and empty uploads do not create session models", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          executable = temporary.path / "upload.spool";
    write_file(executable, "not a model");

    orca::web::SessionStore store(temporary.path / "session");
    const auto unsupported = store.import_file(executable, "notes.txt");
    CHECK(unsupported.error == orca::web::ImportError::unsupported_format);

    const auto empty_upload = temporary.path / "empty.spool";
    write_file(empty_upload, {});
    const auto empty = store.import_file(empty_upload, "empty.stl");
    CHECK(empty.error == orca::web::ImportError::empty_file);
    CHECK(store.models().empty());
}

TEST_CASE("Clearing a project removes its stored model files", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");

    orca::web::SessionStore store(temporary.path / "session");
    const auto result = store.import_file(upload, "part.obj");
    REQUIRE(result.ok());
    const auto stored_path = result.model->stored_path;
    REQUIRE(std::filesystem::exists(stored_path));

    store.clear();

    CHECK(store.models().empty());
    CHECK_FALSE(std::filesystem::exists(stored_path));
}

TEST_CASE("A Wt spool file is adopted by the session without a second copy", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");

    orca::web::SessionStore store(temporary.path / "session");
    const auto result = store.import_file(upload, "part.stl", orca::web::ImportTransfer::move);

    REQUIRE(result.ok());
    REQUIRE_FALSE(std::filesystem::exists(upload));
    REQUIRE(std::filesystem::exists(result.model->stored_path));
}

TEST_CASE("A file over the upload limit is rejected before it is copied", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "large.spool";
    {
        std::ofstream output(upload, std::ios::binary);
        output.close();
    }
    std::filesystem::resize_file(upload, orca::web::SessionStore::max_file_size + 1);

    orca::web::SessionStore store(temporary.path / "session");
    const auto result = store.import_file(upload, "large.3mf");

    CHECK(result.error == orca::web::ImportError::file_too_large);
    CHECK(store.models().empty());
}

TEST_CASE("A slice job with no models completes with an error", "[WebGUI]")
{
    TemporaryDirectory temporary;
    std::promise<orca::web::SliceResult> completed;
    auto future = completed.get_future();

    orca::web::SliceJob job;
    REQUIRE(job.start({}, temporary.path / "empty.gcode", {}, {},
                      [&completed](orca::web::SliceResult result) {
                          completed.set_value(std::move(result));
                      }));
    REQUIRE(future.wait_for(std::chrono::seconds(5)) == std::future_status::ready);

    const auto result = future.get();
    CHECK_FALSE(result.success);
    CHECK(result.error.empty() == false);
}

TEST_CASE("Slice view state ignores stale background callbacks", "[WebGUI]")
{
    orca::web::SliceViewState state;
    orca::web::begin_slice_view(state, 2);
    CHECK(state.running);
    CHECK(state.generation == 2);
    CHECK(state.progress.percent == 0);
    CHECK_FALSE(state.result.has_value());

    CHECK_FALSE(orca::web::update_slice_view(state, 1, {50, "stale"}));
    REQUIRE(orca::web::update_slice_view(state, 2, {50, "Working"}));
    CHECK(state.progress.percent == 50);
    CHECK(state.progress.message == "Working");

    orca::web::SliceResult stale;
    stale.error = "stale result";
    CHECK_FALSE(orca::web::complete_slice_view(state, 1, stale));
    CHECK(state.running);

    orca::web::SliceResult completed;
    completed.success = true;
    completed.gcode_path = "slice.gcode";
    REQUIRE(orca::web::complete_slice_view(state, 2, completed));
    CHECK_FALSE(state.running);
    REQUIRE(state.result.has_value());
    CHECK(state.result->success);
    CHECK(state.result->gcode_path == "slice.gcode");
    CHECK_FALSE(orca::web::update_slice_view(state, 2, {75, "late progress"}));

    orca::web::begin_slice_view(state, 3);
    CHECK(state.running);
    CHECK_FALSE(state.result.has_value());
    CHECK_FALSE(orca::web::complete_slice_view(state, 2, completed));
    CHECK(state.running);
}

TEST_CASE("The application status bar summarizes project and slice state", "[WebGUI]")
{
    orca::web::SliceViewState state;
    auto status = orca::web::frame_status_text(0, "", "", 0, state);
    CHECK(status.project == "No models");
    CHECK(status.activity == "Ready");
    CHECK_FALSE(status.preview_action);

    orca::web::begin_slice_view(state, 7);
    REQUIRE(orca::web::update_slice_view(state, 7, {42, "Generating perimeters"}));
    status = orca::web::frame_status_text(2, "Core One", "0.20mm Standard", 2, state);
    CHECK(status.project == "2 models • Core One / 0.20mm Standard • 2 overrides");
    CHECK(status.activity == "Slicing 42% • Generating perimeters");
    CHECK(status.preview_action);

    orca::web::SliceResult completed;
    completed.success = true;
    REQUIRE(orca::web::complete_slice_view(state, 7, completed));
    status = orca::web::frame_status_text(1, "Core One", "", 0, state);
    CHECK(status.project == "1 model • Core One");
    CHECK(status.activity == "Slice complete • G-code ready");
    CHECK(status.preview_action);
    status = orca::web::frame_status_text(1, "Core One", "", 0, state, false);
    CHECK(status.activity == "Slice out of date • Slice plate again");
    CHECK(status.preview_action);

    orca::web::SliceResult failed;
    failed.error = "No printable geometry";
    orca::web::begin_slice_view(state, 8);
    REQUIRE(orca::web::complete_slice_view(state, 8, failed));
    status = orca::web::frame_status_text(1, "Core One", "", 0, state);
    CHECK(status.activity == "Slice failed • No printable geometry");
}

TEST_CASE("Slice view states retain results independently for each build plate", "[WebGUI]")
{
    std::map<std::uint64_t, orca::web::SliceViewState> states;
    orca::web::SliceViewState& first = states[1];
    orca::web::SliceViewState& second = states[2];
    orca::web::begin_slice_view(first, 10);
    orca::web::begin_slice_view(second, 11);

    CHECK(orca::web::update_slice_view(first, 10, {45, "Generating walls"}));
    CHECK_FALSE(orca::web::update_slice_view(second, 10, {90, "Wrong plate"}));
    orca::web::SliceResult first_result;
    first_result.success = true;
    first_result.plate_id = 1;
    first_result.gcode_path = "plate-1.gcode";
    REQUIRE(orca::web::complete_slice_view(first, 10, first_result));
    CHECK(second.running);
    CHECK_FALSE(second.result.has_value());

    orca::web::SliceResult second_result;
    second_result.success = true;
    second_result.plate_id = 2;
    second_result.gcode_path = "plate-2.gcode";
    REQUIRE(orca::web::complete_slice_view(second, 11, second_result));
    REQUIRE(first.result.has_value());
    REQUIRE(second.result.has_value());
    CHECK(first.result->plate_id == 1);
    CHECK(first.result->gcode_path == "plate-1.gcode");
    CHECK(second.result->plate_id == 2);
    CHECK(second.result->gcode_path == "plate-2.gcode");
    CHECK_FALSE(orca::web::complete_slice_view(first, 11, first_result));
}

TEST_CASE("A slice batch preserves plate order and records each outcome", "[WebGUI]")
{
    orca::web::SliceBatchPlan batch;
    batch.start({11, 22, 33});
    REQUIRE(batch.active);
    CHECK(batch.total == 3);
    CHECK(batch.has_pending());

    const auto first = batch.take_next();
    REQUIRE(first.has_value());
    CHECK(first->plate_id == 11);
    CHECK(first->position == 1);
    batch.record(true, false);

    const auto second = batch.take_next();
    REQUIRE(second.has_value());
    CHECK(second->plate_id == 22);
    CHECK(second->position == 2);
    batch.record(false, false);

    const auto third = batch.take_next();
    REQUIRE(third.has_value());
    CHECK(third->plate_id == 33);
    CHECK(third->position == 3);
    batch.record(true, false);
    CHECK_FALSE(batch.take_next().has_value());
    CHECK(batch.completed == 3);
    CHECK(batch.succeeded == 2);
    CHECK(batch.failed == 1);

    batch.start({44, 55});
    const auto canceled_step = batch.take_next();
    REQUIRE(canceled_step.has_value());
    CHECK(canceled_step->plate_id == 44);
    batch.cancel();
    CHECK(batch.canceled);
    CHECK_FALSE(batch.has_pending());
    CHECK_FALSE(batch.take_next().has_value());
    batch.record(false, true);
    CHECK(batch.completed == 1);
    CHECK(batch.failed == 0);
    batch.finish();
    CHECK_FALSE(batch.active);
    CHECK_FALSE(batch.canceled);
}

TEST_CASE("The profile catalog resolves a complete compatible selection", "[WebGUI]")
{
    const auto& catalog = orca::web::load_profile_catalog();
    if (!orca::web::SliceJob::slicing_available()) {
        CHECK_FALSE(catalog.available());
        CHECK(catalog.error.empty() == false);
        return;
    }

    const auto vendors = orca::web::profile_vendors();
    CHECK(std::find(vendors.begin(), vendors.end(), "Custom") != vendors.end());
    CHECK(catalog.vendor == "Custom");
    REQUIRE(catalog.available());
    const auto selection = orca::web::default_profile_selection(catalog);
    CHECK(orca::web::profile_selection_valid(catalog, selection));
    CHECK(selection.vendor == catalog.vendor);

    auto stale = selection;
    stale.printer = "Missing printer";
    CHECK_FALSE(orca::web::profile_selection_valid(catalog, stale));
    stale = selection;
    stale.filament = "Missing filament";
    CHECK_FALSE(orca::web::profile_selection_valid(catalog, stale));
}

#ifdef ORCA_WEBGUI_HAS_LIBSLIC3R
TEST_CASE("Native calibration jobs generate the bundled test G-code", "[WebGUI]")
{
    if (!orca::web::SliceJob::slicing_available())
        return;
    const auto& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const orca::web::ProfileSelection profiles = orca::web::default_profile_selection(catalog);
    TemporaryDirectory temporary;

    orca::web::CalibrationParameters pressure_advance_defaults;
    REQUIRE(orca::web::calibration_default_params(
        profiles, orca::web::CalibrationKind::pressure_advance_line, pressure_advance_defaults));
    CHECK(pressure_advance_defaults.print_numbers);

    orca::web::CalibrationParameters klipper_shaping;
    REQUIRE(orca::web::calibration_default_params(
        profiles, orca::web::CalibrationKind::input_shaping_frequency, klipper_shaping));
    CHECK(klipper_shaping.shaper_types == std::vector<std::string>{
        "Default", "MZV", "ZV", "ZVD", "EI", "2HUMP_EI", "3HUMP_EI"});
    CHECK(klipper_shaping.shaper_type == "Default");
    CHECK_THAT(klipper_shaping.auxiliary_start, Catch::Matchers::WithinAbs(15.0, 1e-9));
    CHECK_THAT(klipper_shaping.auxiliary_end, Catch::Matchers::WithinAbs(110.0, 1e-9));
    CHECK_THAT(klipper_shaping.input_shaping_damping, Catch::Matchers::WithinAbs(0.15, 1e-9));

    const auto& reprap_catalog = orca::web::load_profile_catalog("SeeMeCNC");
    REQUIRE(reprap_catalog.available());
    const orca::web::ProfileSelection reprap_profiles =
        orca::web::default_profile_selection(reprap_catalog);
    orca::web::CalibrationParameters reprap_shaping;
    REQUIRE(orca::web::calibration_default_params(
        reprap_profiles, orca::web::CalibrationKind::input_shaping_frequency, reprap_shaping));
    CHECK(reprap_shaping.input_shaping_single_axis);
    CHECK(reprap_shaping.shaper_types == std::vector<std::string>{
        "Default", "MZV", "ZV", "ZVD", "ZVDD", "ZVDDD", "EI2", "EI3", "DAA"});

    const std::vector<double> vfa_layers =
        orca::web::detail::vfa_candidate_layer_heights_for_selection(profiles, 0);
    CHECK_FALSE(vfa_layers.empty());
    CHECK(std::find(vfa_layers.begin(), vfa_layers.end(), 0.2) != vfa_layers.end());

    const auto generate = [&](orca::web::CalibrationKind kind, const char* name,
                              std::function<void(orca::web::CalibrationRequest&)> configure = {}) {
        orca::web::CalibrationJob job;
        std::promise<orca::web::SliceResult> completed;
        auto future = completed.get_future();
        orca::web::CalibrationRequest request;
        REQUIRE(orca::web::calibration_default_params(profiles, kind, request.params));
        request.params.filament_id = 0;
        request.params.extruder_id = 0;
        request.profiles = profiles;
        request.gcode_path = temporary.path / (std::string(name) + ".gcode");
        request.display_name = std::string(name) + ".gcode";
        if (configure)
            configure(request);
        REQUIRE(job.start(std::move(request), {}, [&](orca::web::SliceResult result) {
            completed.set_value(std::move(result));
        }));
        REQUIRE(future.wait_for(std::chrono::seconds(60)) == std::future_status::ready);
        orca::web::SliceResult result = future.get();
        INFO(result.error);
        CHECK(result.calibration);
        CHECK(result.success);
        CHECK(std::filesystem::is_regular_file(result.gcode_path));
        CHECK(result.statistics.gcode_bytes > 1024);
        CHECK(result.toolpaths != nullptr);
        return result;
    };

    const auto read_text = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    };

    const orca::web::SliceResult temperature =
        generate(orca::web::CalibrationKind::temperature_tower, "temperature");
    const std::string temperature_gcode = read_text(temperature.gcode_path);
    CHECK(temperature_gcode.find("M104 S230") != std::string::npos);
    CHECK(temperature_gcode.find("M104 S190") != std::string::npos);
    generate(orca::web::CalibrationKind::max_volumetric_speed, "max-flow");
    const orca::web::SliceResult pressure_advance_numbered =
        generate(orca::web::CalibrationKind::pressure_advance_line, "pressure-advance-numbered");
    const orca::web::SliceResult pressure_advance_unlabeled =
        generate(orca::web::CalibrationKind::pressure_advance_line, "pressure-advance-unlabeled",
                 [](orca::web::CalibrationRequest& request) { request.params.print_numbers = false; });
    CHECK(std::filesystem::file_size(pressure_advance_numbered.gcode_path) >
          std::filesystem::file_size(pressure_advance_unlabeled.gcode_path));
    const orca::web::SliceResult pressure_advance_tower =
        generate(orca::web::CalibrationKind::pressure_advance_tower, "pressure-advance-tower");
    const std::string pressure_advance_tower_gcode = read_text(pressure_advance_tower.gcode_path);
    CHECK(pressure_advance_tower_gcode.find("; Override pressure advance value") != std::string::npos);
    const orca::web::SliceResult pressure_advance_pattern =
        generate(orca::web::CalibrationKind::pressure_advance_pattern, "pressure-advance-pattern");
    const std::string pressure_advance_pattern_gcode = read_text(pressure_advance_pattern.gcode_path);
    CHECK(pressure_advance_pattern_gcode.find("; start pressure advance pattern for layer") != std::string::npos);
    const orca::web::SliceResult pressure_advance_pattern_batch =
        generate(orca::web::CalibrationKind::pressure_advance_pattern, "pressure-advance-pattern-batch",
                 [](orca::web::CalibrationRequest& request) {
                     request.params.speeds = {60.0, 120.0};
                     request.params.accelerations = {1200.0};
                 });
    const std::string pressure_advance_pattern_batch_gcode =
        read_text(pressure_advance_pattern_batch.gcode_path);
    CHECK(pressure_advance_pattern_batch_gcode.find("pa_pattern_60_1200") != std::string::npos);
    CHECK(pressure_advance_pattern_batch_gcode.find("pa_pattern_120_1200") != std::string::npos);
    const orca::web::SliceResult flow_yolo =
        generate(orca::web::CalibrationKind::flow_rate, "flow-rate-yolo");
    const std::string flow_yolo_gcode = read_text(flow_yolo.gcode_path);
    CHECK(flow_yolo_gcode.find("flowrate_") != std::string::npos);
    generate(orca::web::CalibrationKind::flow_rate, "flow-rate-yolo-perfectionist",
             [](orca::web::CalibrationRequest& request) { request.params.flow_pass = 2; });
    generate(orca::web::CalibrationKind::flow_rate, "flow-rate-pass1",
             [](orca::web::CalibrationRequest& request) {
                 request.params.flow_linear = false;
                 request.params.flow_monotonic = true;
             });
    generate(orca::web::CalibrationKind::flow_rate, "flow-rate-pass2",
             [](orca::web::CalibrationRequest& request) {
                 request.params.flow_linear = false;
                 request.params.flow_pass = 2;
             });
    const orca::web::SliceResult retraction =
        generate(orca::web::CalibrationKind::retraction_tower, "retraction");
    const std::string retraction_gcode = read_text(retraction.gcode_path);
    CHECK(retraction_gcode.find("; Calib_Retraction_tower:") != std::string::npos);
    const orca::web::SliceResult vfa_auto =
        generate(orca::web::CalibrationKind::vfa_tower, "vfa-auto");
    const orca::web::SliceResult vfa_manual = generate(
        orca::web::CalibrationKind::vfa_tower, "vfa-manual",
        [](orca::web::CalibrationRequest& request) { request.params.vfa_auto_adjust = false; });
    CHECK(read_text(vfa_auto.gcode_path).find(";Z:0.16\n") != std::string::npos);
    CHECK(read_text(vfa_manual.gcode_path).find(";Z:0.2\n") != std::string::npos);
    generate(orca::web::CalibrationKind::cornering, "cornering");
    const orca::web::SliceResult shaping_frequency = generate(
        orca::web::CalibrationKind::input_shaping_frequency, "input-shaping-frequency",
        [](orca::web::CalibrationRequest& request) {
            request.params.start = 18.0;
            request.params.end = 92.0;
            request.params.auxiliary_start = 22.0;
            request.params.auxiliary_end = 96.0;
            request.params.input_shaping_damping = 0.2;
            if (std::find(request.params.shaper_types.begin(), request.params.shaper_types.end(),
                          "2HUMP_EI") != request.params.shaper_types.end())
                request.params.shaper_type = "2HUMP_EI";
            else if (!request.params.shaper_types.empty())
                request.params.shaper_type = request.params.shaper_types.front();
        });
    const std::string shaping_frequency_gcode = read_text(shaping_frequency.gcode_path);
    CHECK(shaping_frequency_gcode.find("; Override input shaping") != std::string::npos);
    if (std::find(klipper_shaping.shaper_types.begin(), klipper_shaping.shaper_types.end(), "2HUMP_EI") !=
        klipper_shaping.shaper_types.end())
        CHECK(shaping_frequency_gcode.find("SHAPER_TYPE=2HUMP_EI") != std::string::npos);
    const orca::web::SliceResult shaping_damping = generate(
        orca::web::CalibrationKind::input_shaping_damping, "input-shaping-damping",
        [](orca::web::CalibrationRequest& request) {
            request.params.start = 0.05;
            request.params.end = 0.35;
            request.params.auxiliary_start = 35.0;
            request.params.auxiliary_end = 40.0;
            if (!request.params.shaper_types.empty())
                request.params.shaper_type = request.params.shaper_types.front();
        });
    CHECK(read_text(shaping_damping.gcode_path).find("; Override input shaping") != std::string::npos);

    orca::web::CalibrationJob invalid_job;
    std::promise<orca::web::SliceResult> invalid_completed;
    auto invalid_future = invalid_completed.get_future();
    orca::web::CalibrationRequest invalid_request;
    REQUIRE(orca::web::calibration_default_params(profiles, orca::web::CalibrationKind::temperature_tower,
                                                  invalid_request.params));
    invalid_request.params.start = 190.0;
    invalid_request.params.end = 230.0;
    invalid_request.profiles = profiles;
    invalid_request.gcode_path = temporary.path / "invalid.gcode";
    REQUIRE(invalid_job.start(std::move(invalid_request), {}, [&](orca::web::SliceResult result) {
        invalid_completed.set_value(std::move(result));
    }));
    REQUIRE(invalid_future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    const orca::web::SliceResult invalid_result = invalid_future.get();
    CHECK_FALSE(invalid_result.success);
    CHECK(invalid_result.error.find("temperature") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(temporary.path / "invalid.gcode"));

    orca::web::CalibrationJob invalid_pattern_job;
    std::promise<orca::web::SliceResult> invalid_pattern_completed;
    auto invalid_pattern_future = invalid_pattern_completed.get_future();
    orca::web::CalibrationRequest invalid_pattern_request;
    REQUIRE(orca::web::calibration_default_params(
        profiles, orca::web::CalibrationKind::pressure_advance_pattern,
        invalid_pattern_request.params));
    invalid_pattern_request.params.speeds = {100.0};
    invalid_pattern_request.params.accelerations = {50.0};
    invalid_pattern_request.profiles = profiles;
    invalid_pattern_request.gcode_path = temporary.path / "invalid-pattern.gcode";
    REQUIRE(invalid_pattern_job.start(
        std::move(invalid_pattern_request), {}, [&](orca::web::SliceResult result) {
            invalid_pattern_completed.set_value(std::move(result));
        }));
    REQUIRE(invalid_pattern_future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    const orca::web::SliceResult invalid_pattern_result = invalid_pattern_future.get();
    CHECK_FALSE(invalid_pattern_result.success);
    CHECK(invalid_pattern_result.error.find("acceleration") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(temporary.path / "invalid-pattern.gcode"));

    orca::web::CalibrationJob invalid_shaper_job;
    std::promise<orca::web::SliceResult> invalid_shaper_completed;
    auto invalid_shaper_future = invalid_shaper_completed.get_future();
    orca::web::CalibrationRequest invalid_shaper_request;
    REQUIRE(orca::web::calibration_default_params(
        profiles, orca::web::CalibrationKind::input_shaping_frequency,
        invalid_shaper_request.params));
    invalid_shaper_request.params.shaper_type = "unsupported";
    invalid_shaper_request.profiles = profiles;
    invalid_shaper_request.gcode_path = temporary.path / "invalid-shaper.gcode";
    REQUIRE(invalid_shaper_job.start(
        std::move(invalid_shaper_request), {}, [&](orca::web::SliceResult result) {
            invalid_shaper_completed.set_value(std::move(result));
        }));
    REQUIRE(invalid_shaper_future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    const orca::web::SliceResult invalid_shaper_result = invalid_shaper_future.get();
    CHECK_FALSE(invalid_shaper_result.success);
    CHECK(invalid_shaper_result.error.find("shaper") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(temporary.path / "invalid-shaper.gcode"));
}
#endif

#ifdef ORCA_WEBGUI_HAS_LIBSLIC3R
TEST_CASE("Belt printers generate native calibration tests", "[WebGUI]")
{
    if (!orca::web::SliceJob::slicing_available())
        return;
    const auto& belt_catalog = orca::web::load_profile_catalog("Printcepts");
    REQUIRE(belt_catalog.available());
    const orca::web::ProfileSelection profiles = orca::web::default_profile_selection(belt_catalog);
    TemporaryDirectory temporary;

    const auto generate = [&](orca::web::CalibrationKind kind, const char* name,
                              std::function<void(orca::web::CalibrationRequest&)> configure = {}) {
        orca::web::CalibrationJob job;
        std::promise<orca::web::SliceResult> completed;
        auto future = completed.get_future();
        orca::web::CalibrationRequest request;
        REQUIRE(orca::web::calibration_default_params(profiles, kind, request.params));
        request.params.filament_id = 0;
        request.params.extruder_id = 0;
        request.profiles = profiles;
        request.gcode_path = temporary.path / (std::string(name) + ".gcode");
        request.display_name = std::string(name) + ".gcode";
        if (configure)
            configure(request);
        REQUIRE(job.start(std::move(request), {}, [&](orca::web::SliceResult result) {
            completed.set_value(std::move(result));
        }));
        REQUIRE(future.wait_for(std::chrono::seconds(60)) == std::future_status::ready);
        orca::web::SliceResult result = future.get();
        INFO(result.error);
        CHECK(result.success);
        CHECK(result.statistics.gcode_bytes > 1024);
        return result;
    };
    const auto read_text = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    };

    const orca::web::SliceResult temperature =
        generate(orca::web::CalibrationKind::temperature_tower, "belt-temperature");
    const std::string temperature_gcode = read_text(temperature.gcode_path);
    CHECK(temperature_gcode.find("M104 S190") != std::string::npos);
    generate(orca::web::CalibrationKind::max_volumetric_speed, "belt-max-flow");
    generate(orca::web::CalibrationKind::pressure_advance_tower, "belt-pa-tower");
    generate(orca::web::CalibrationKind::flow_rate, "belt-flow");
    generate(orca::web::CalibrationKind::retraction_tower, "belt-retraction");
    generate(orca::web::CalibrationKind::vfa_tower, "belt-vfa",
             [](orca::web::CalibrationRequest& request) { request.params.vfa_auto_adjust = false; });
    generate(orca::web::CalibrationKind::cornering, "belt-cornering");
    generate(orca::web::CalibrationKind::input_shaping_frequency, "belt-input-shaping-frequency");
    generate(orca::web::CalibrationKind::input_shaping_damping, "belt-input-shaping-damping");

    orca::web::CalibrationJob pa_line_job;
    std::promise<orca::web::SliceResult> pa_line_completed;
    auto pa_line_future = pa_line_completed.get_future();
    orca::web::CalibrationRequest pa_line;
    REQUIRE(orca::web::calibration_default_params(
        profiles, orca::web::CalibrationKind::pressure_advance_line, pa_line.params));
    pa_line.profiles = profiles;
    pa_line.gcode_path = temporary.path / "belt-pa-line.gcode";
    REQUIRE(pa_line_job.start(std::move(pa_line), {}, [&](orca::web::SliceResult result) {
        pa_line_completed.set_value(std::move(result));
    }));
    REQUIRE(pa_line_future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    const orca::web::SliceResult pa_line_result = pa_line_future.get();
    CHECK_FALSE(pa_line_result.success);
    CHECK(pa_line_result.error.find("belt") != std::string::npos);
}
#endif

TEST_CASE("Calibration results update the intended project overrides", "[WebGUI]")
{
    orca::web::ProfileSelection selection;
    orca::web::CalibrationParameters params;
    orca::web::CalibrationApplyResult applied;

    params.kind = orca::web::CalibrationKind::temperature_tower;
    applied = orca::web::apply_calibration_result(selection, params, 215.4);
    REQUIRE(applied.ok);
    CHECK(selection.overrides.at("nozzle_temperature") == "215");
    CHECK(selection.overrides.at("nozzle_temperature_initial_layer") == "215");

    params = {};
    params.kind = orca::web::CalibrationKind::max_volumetric_speed;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 18.5).ok);
    CHECK(selection.overrides.at("filament_max_volumetric_speed") == "18.5");

    params = {};
    params.kind = orca::web::CalibrationKind::pressure_advance_tower;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 0.04).ok);
    CHECK(selection.overrides.at("enable_pressure_advance") == "1");
    CHECK(selection.overrides.at("pressure_advance") == "0.04");

    params = {};
    params.kind = orca::web::CalibrationKind::flow_rate;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 0.97).ok);
    CHECK(selection.overrides.at("filament_flow_ratio") == "0.97");

    params = {};
    params.kind = orca::web::CalibrationKind::retraction_tower;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 0.8).ok);
    CHECK(selection.overrides.at("retraction_length") == "0.8");

    params = {};
    params.kind = orca::web::CalibrationKind::vfa_tower;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 125.0).ok);
    CHECK(selection.overrides.at("outer_wall_speed") == "125");

    params = {};
    params.kind = orca::web::CalibrationKind::cornering;
    params.cornering_junction_deviation = true;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 0.03).ok);
    CHECK(selection.overrides.at("default_junction_deviation") == "0.03");
    params.cornering_junction_deviation = false;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 8.0).ok);
    CHECK(selection.overrides.at("default_jerk") == "8");

    params = {};
    params.kind = orca::web::CalibrationKind::input_shaping_frequency;
    params.shaper_type = "ZV";
    params.input_shaping_damping = 0.15;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 48.5).ok);
    CHECK(selection.native_overrides.at("input_shaping_type") == "ZV");
    CHECK(selection.native_overrides.at("input_shaping_freq_x") == "48.5");
    CHECK(selection.native_overrides.at("input_shaping_freq_y") == "48.5");
    CHECK(selection.native_overrides.at("input_shaping_damp_x") == "0.15");
    CHECK(selection.native_overrides.at("input_shaping_damp_y") == "0.15");

    params = {};
    params.kind = orca::web::CalibrationKind::input_shaping_damping;
    params.shaper_type = "MZV";
    params.auxiliary_start = 42.0;
    params.auxiliary_end = 46.0;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 0.2).ok);
    CHECK(selection.native_overrides.at("input_shaping_type") == "MZV");
    CHECK(selection.native_overrides.at("input_shaping_freq_x") == "42");
    CHECK(selection.native_overrides.at("input_shaping_freq_y") == "46");
    CHECK(selection.native_overrides.at("input_shaping_damp_x") == "0.2");
    CHECK(selection.native_overrides.at("input_shaping_damp_y") == "0.2");

    const orca::web::ProfileSelection before_invalid = selection;
    params.kind = orca::web::CalibrationKind::flow_rate;
    applied = orca::web::apply_calibration_result(selection, params, 3.0);
    CHECK_FALSE(applied.ok);
    CHECK(selection.overrides == before_invalid.overrides);
    CHECK(selection.native_overrides == before_invalid.native_overrides);
}

#ifdef ORCA_WEBGUI_HAS_LIBSLIC3R
TEST_CASE("Calibration result overrides resolve through the real profile pipeline", "[WebGUI]")
{
    const auto& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    orca::web::ProfileSelection selection = orca::web::default_profile_selection(catalog);

    orca::web::CalibrationParameters params;
    params.kind = orca::web::CalibrationKind::flow_rate;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 0.97).ok);
    params = {};
    params.kind = orca::web::CalibrationKind::pressure_advance_pattern;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 0.04).ok);
    params = {};
    params.kind = orca::web::CalibrationKind::input_shaping_frequency;
    params.shaper_type = "2HUMP_EI";
    params.input_shaping_damping = 0.15;
    REQUIRE(orca::web::apply_calibration_result(selection, params, 48.5).ok);

    std::string error;
    const Slic3r::DynamicPrintConfig config = orca::web::detail::profile_config(selection, error);
    INFO(error);
    REQUIRE(error.empty());
    const auto* flow = config.option<Slic3r::ConfigOptionFloatsNullable>("filament_flow_ratio");
    REQUIRE(flow != nullptr);
    CHECK_THAT(flow->get_at(0), Catch::Matchers::WithinAbs(0.97, 1e-9));
    const auto* enabled = config.option<Slic3r::ConfigOptionBools>("enable_pressure_advance");
    REQUIRE(enabled != nullptr);
    CHECK(enabled->get_at(0));
    const auto* pressure_advance = config.option<Slic3r::ConfigOptionFloats>("pressure_advance");
    REQUIRE(pressure_advance != nullptr);
    CHECK_THAT(pressure_advance->get_at(0), Catch::Matchers::WithinAbs(0.04, 1e-9));
    const auto* shaper = config.option<Slic3r::ConfigOptionEnum<Slic3r::InputShaperType>>("input_shaping_type");
    REQUIRE(shaper != nullptr);
    CHECK(shaper->value == Slic3r::InputShaperType::TwoHumpEI);
    const auto* frequency_x = config.option<Slic3r::ConfigOptionFloat>("input_shaping_freq_x");
    const auto* frequency_y = config.option<Slic3r::ConfigOptionFloat>("input_shaping_freq_y");
    REQUIRE(frequency_x != nullptr);
    REQUIRE(frequency_y != nullptr);
    CHECK_THAT(frequency_x->value, Catch::Matchers::WithinAbs(48.5, 1e-9));
    CHECK_THAT(frequency_y->value, Catch::Matchers::WithinAbs(48.5, 1e-9));
}
#endif

#ifdef ORCA_WEBGUI_HAS_LIBSLIC3R
TEST_CASE("Processed G-code reports the filament slots actually used", "[WebGUI]")
{
    Slic3r::GCodeProcessorResult processed;
    processed.layer_filaments.emplace(std::vector<unsigned int>{0, 2}, std::vector<std::pair<int, int>>{{1, 1}});
    processed.layer_filaments.emplace(std::vector<unsigned int>{2}, std::vector<std::pair<int, int>>{{2, 2}});
    CHECK(orca::web::detail::build_used_filaments(processed) == std::vector<std::uint32_t>{0, 2});

    processed.layer_filaments.clear();
    Slic3r::GCodeProcessorResult::MoveVertex move;
    move.type = Slic3r::EMoveType::Extrude;
    move.extruder_id = 3;
    processed.moves.push_back(move);
    CHECK(orca::web::detail::build_used_filaments(processed) == std::vector<std::uint32_t>{3});
}
#endif

TEST_CASE("A project job with no models completes with an error", "[WebGUI]")
{
    TemporaryDirectory temporary;
    std::promise<orca::web::ProjectFileResult> completed;
    auto future = completed.get_future();

    orca::web::ProjectFileJob job;
    REQUIRE(job.start_save({}, {}, orca::web::SessionStore::default_plate_id,
                           {}, temporary.path / "empty.3mf",
                           [&completed](orca::web::ProjectFileResult result) {
                               completed.set_value(std::move(result));
                           }));
    REQUIRE(future.wait_for(std::chrono::seconds(5)) == std::future_status::ready);

    const auto result = future.get();
    CHECK_FALSE(result.success);
    CHECK(result.error.empty() == false);
    CHECK(job.operation() == orca::web::ProjectFileJob::Operation::none);
}

TEST_CASE("Project save view state ignores stale completion callbacks", "[WebGUI]")
{
    orca::web::ProjectFileViewState state;
    orca::web::begin_project_save_view(state, 4);
    CHECK(state.running);
    CHECK(state.generation == 4);
    CHECK_FALSE(state.result.has_value());

    orca::web::ProjectFileResult completed;
    completed.success = true;
    completed.project_path = "project.3mf";
    completed.bytes = 2048;
    CHECK_FALSE(orca::web::complete_project_save_view(state, 3, completed));
    CHECK(state.running);
    REQUIRE(orca::web::complete_project_save_view(state, 4, completed));
    CHECK_FALSE(state.running);
    REQUIRE(state.result.has_value());
    CHECK(state.result->success);
    CHECK(state.result->project_path == "project.3mf");
    CHECK(state.result->bytes == 2048);

    orca::web::begin_project_save_view(state, 5);
    CHECK(state.running);
    CHECK_FALSE(state.result.has_value());
    CHECK_FALSE(orca::web::complete_project_save_view(state, 4, completed));
}

TEST_CASE("Web project manifests round-trip models, plates and transforms", "[WebGUI]")
{
    orca::web::WebProjectManifest manifest;
    orca::web::WebProjectModelRecord bracket{
        "Front bracket.stl",
        "model/stl",
        "Metadata/orca_web_sources/0.stl",
        2048,
        orca::web::ModelTransform{12.5, -4.0, 0.2, 15.0, -20.0, 90.0, 1.25, true, false, true},
    };
    orca::web::WebProjectModelRecord plate{
        "Plate.3mf",
        "model/3mf",
        "Metadata/orca_web_sources/1.3mf",
        1024,
        orca::web::ModelTransform{},
    };
    bracket.plate_index = 0;
    bracket.objects = {
        {"Bracket body", 2, false, true,
         {{"Outer shell", "normal_part", false}, {"M4 hole", "negative_part", true}},
         {{false, true}, {true, false}}},
        {"Retaining insert", 1, true, false, {{"Insert", "normal_part", true}}},
    };
    bracket.objects[0].config_resolved = true;
    bracket.objects[0].config = {{"layer_height", "0.3"}, {"wall_loops", "4"}};
    bracket.objects[0].layer_profile_resolved = true;
    bracket.objects[0].layer_height_profile = {0.0, 0.2, 4.0, 0.3, 10.0, 0.15};
    bracket.objects[0].brim_ears_resolved = true;
    bracket.objects[0].brim_ears = {{{12.5, -4.0, -0.5}, 4.0}, {{25.0, 8.0, -0.2}, 2.5}};
    bracket.objects[0].instances[0].arrange_offset_x_mm = 42.5;
    bracket.objects[0].instances[0].arrange_offset_y_mm = -7.25;
    bracket.objects[0].instances[0].arrange_rotation_z_degrees = 15.0;
    bracket.objects[0].parts[0].config_resolved = true;
    bracket.objects[0].parts[0].config = {{"sparse_infill_density", "30%"}};
    orca::web::ModelPartState primitive;
    primitive.name = "Cylinder cut";
    primitive.kind = "negative_part";
    primitive.primitive_shape = "cylinder";
    primitive.primitive_size = {4.0, 12.0};
    primitive.primitive_offset = {1.0, -2.0, 3.0};
    primitive.primitive_rotation = {0.0, 30.0, 45.0};
    bracket.objects[0].parts.push_back(primitive);
    plate.plate_index = 1;
    manifest.models = {bracket, plate};
    const orca::web::PlateSettings front_settings{
        orca::web::PlateBedType::textured_pei,
        orca::web::PlatePrintSequence::by_object,
        orca::web::PlateSpiralMode::on,
        true,
        42.5,
        {2, 1},
        {{2, 3, {1, 2}}, {4, std::nullopt, {2, 1}}},
    };
    manifest.plates = {{"Front", front_settings}, {"Backup", {}}};
    manifest.active_plate_index = 1;
    const std::string serialized = orca::web::serialize_web_project_manifest(manifest);
    REQUIRE_FALSE(serialized.empty());
    CHECK(serialized.substr(0, 5) == "OWM12");

    orca::web::WebProjectManifest restored;
    std::string error;
    const bool parsed = orca::web::parse_web_project_manifest(serialized, restored, error);
    INFO(error);
    REQUIRE(parsed);
    REQUIRE(restored.models.size() == 2);
    CHECK(restored.models[0].client_name == bracket.client_name);
    CHECK(restored.models[0].media_type == bracket.media_type);
    CHECK(restored.models[0].source_entry == bracket.source_entry);
    CHECK(restored.models[0].bytes == bracket.bytes);
    CHECK_THAT(restored.models[0].transform.x_mm, Catch::Matchers::WithinAbs(12.5, 1e-9));
    CHECK_THAT(restored.models[0].transform.rotation_z_degrees, Catch::Matchers::WithinAbs(90.0, 1e-9));
    CHECK_THAT(restored.models[0].transform.scale, Catch::Matchers::WithinAbs(1.25, 1e-9));
    CHECK(restored.models[0].transform.mirror_x);
    CHECK_FALSE(restored.models[0].transform.mirror_y);
    CHECK(restored.models[0].transform.mirror_z);
    CHECK(restored.models[1].client_name == plate.client_name);
    CHECK(restored.models[0].plate_index == 0);
    CHECK(restored.models[1].plate_index == 1);
    REQUIRE(restored.plates.size() == 2);
    CHECK(restored.plates[0].name == "Front");
    CHECK(restored.plates[0].settings == front_settings);
    CHECK(restored.plates[0].settings.locked);
    REQUIRE(restored.plates[0].settings.skirt_start_angle.has_value());
    CHECK_THAT(*restored.plates[0].settings.skirt_start_angle, Catch::Matchers::WithinAbs(42.5, 1e-9));
    CHECK(restored.plates[0].settings.first_layer_print_sequence == std::vector<std::uint32_t>({2, 1}));
    REQUIRE(restored.plates[0].settings.other_layer_print_sequences.size() == 2);
    CHECK(restored.plates[0].settings.other_layer_print_sequences[0] ==
          orca::web::PlateLayerSequence{2, 3, {1, 2}});
    CHECK(restored.plates[0].settings.other_layer_print_sequences[1] ==
          orca::web::PlateLayerSequence{4, std::nullopt, {2, 1}});
    CHECK(restored.plates[1].name == "Backup");
    CHECK(restored.plates[1].settings.bed_type == orca::web::PlateBedType::inherit);
    CHECK_FALSE(restored.plates[1].settings.locked);
    CHECK_FALSE(restored.plates[1].settings.skirt_start_angle.has_value());
    CHECK(restored.plates[1].settings.first_layer_print_sequence.empty());
    CHECK(restored.plates[1].settings.other_layer_print_sequences.empty());
    CHECK(restored.active_plate_index == 1);
    REQUIRE(restored.models[0].objects.size() == 2);
    CHECK(restored.models[0].objects[0].name == "Bracket body");
    CHECK(restored.models[0].objects[0].instance_count == 2);
    CHECK_FALSE(restored.models[0].objects[0].visible);
    CHECK(restored.models[0].objects[0].printable);
    REQUIRE(restored.models[0].objects[0].parts.size() == 3);
    CHECK(restored.models[0].objects[0].parts[0].name == "Outer shell");
    CHECK(restored.models[0].objects[0].parts[0].kind == "normal_part");
    CHECK_FALSE(restored.models[0].objects[0].parts[0].visible);
    CHECK(restored.models[0].objects[0].parts[1].kind == "negative_part");
    CHECK(restored.models[0].objects[0].parts[2].name == "Cylinder cut");
    CHECK(restored.models[0].objects[0].parts[2].primitive_shape == "cylinder");
    CHECK(restored.models[0].objects[0].parts[2].primitive_size == std::vector<double>({4.0, 12.0}));
    CHECK(restored.models[0].objects[0].parts[2].primitive_offset == std::array<double, 3>({1.0, -2.0, 3.0}));
    CHECK(restored.models[0].objects[0].parts[2].primitive_rotation == std::array<double, 3>({0.0, 30.0, 45.0}));
    CHECK_FALSE(restored.models[0].objects[1].printable);
    REQUIRE(restored.models[0].objects[0].instances.size() == 2);
    CHECK_FALSE(restored.models[0].objects[0].instances[0].visible);
    CHECK(restored.models[0].objects[0].instances[0].printable);
    CHECK(restored.models[0].objects[0].instances[1].visible);
    CHECK_FALSE(restored.models[0].objects[0].instances[1].printable);
    CHECK_THAT(restored.models[0].objects[0].instances[0].arrange_offset_x_mm,
               Catch::Matchers::WithinAbs(42.5, 1e-9));
    CHECK_THAT(restored.models[0].objects[0].instances[0].arrange_offset_y_mm,
               Catch::Matchers::WithinAbs(-7.25, 1e-9));
    CHECK_THAT(restored.models[0].objects[0].instances[0].arrange_rotation_z_degrees,
               Catch::Matchers::WithinAbs(15.0, 1e-9));
    CHECK_THAT(restored.models[0].objects[0].instances[1].arrange_offset_x_mm,
               Catch::Matchers::WithinAbs(0.0, 1e-9));
    REQUIRE(restored.models[0].objects[1].instances.size() == 1);
    CHECK(restored.models[0].objects[1].instances[0].visible);
    CHECK_FALSE(restored.models[0].objects[1].instances[0].printable);
    CHECK(restored.models[0].objects[0].config_resolved);
    CHECK(restored.models[0].objects[0].config == bracket.objects[0].config);
    CHECK(restored.models[0].objects[0].layer_profile_resolved);
    CHECK(restored.models[0].objects[0].layer_height_profile == bracket.objects[0].layer_height_profile);
    CHECK(restored.models[0].objects[0].brim_ears_resolved);
    CHECK(restored.models[0].objects[0].brim_ears == bracket.objects[0].brim_ears);
    CHECK_FALSE(restored.models[0].objects[1].layer_profile_resolved);
    CHECK(restored.models[0].objects[1].layer_height_profile.empty());
    CHECK(restored.models[0].objects[0].parts[0].config_resolved);
    CHECK(restored.models[0].objects[0].parts[0].config == bracket.objects[0].parts[0].config);
    CHECK_FALSE(restored.models[0].objects[0].parts[1].config_resolved);
    CHECK(restored.models[0].objects[0].parts[1].config.empty());
    CHECK(restored.models[1].objects.empty());

    std::string legacy("OWM1", 4);
    append_u32_le(legacy, 1);
    append_block_le(legacy, "legacy.stl");
    append_block_le(legacy, "model/stl");
    append_block_le(legacy, "Metadata/orca_web_sources/0.stl");
    append_u64_le(legacy, 42);
    append_double_le(legacy, 3.5);
    append_double_le(legacy, 0.0);
    append_double_le(legacy, 0.0);
    append_double_le(legacy, 0.0);
    append_double_le(legacy, 0.0);
    append_double_le(legacy, 0.0);
    append_double_le(legacy, 1.0);
    legacy.append(3, '\0');
    orca::web::WebProjectManifest legacy_restored;
    REQUIRE(orca::web::parse_web_project_manifest(legacy, legacy_restored, error));
    REQUIRE(legacy_restored.models.size() == 1);
    CHECK(legacy_restored.models.front().client_name == "legacy.stl");
    CHECK(legacy_restored.models.front().plate_index == 0);
    REQUIRE(legacy_restored.plates.size() == 1);
    CHECK(legacy_restored.plates.front().name == "Plate 1");
    CHECK(legacy_restored.plates.front().settings.bed_type == orca::web::PlateBedType::inherit);
    CHECK(legacy_restored.active_plate_index == 0);
    CHECK(legacy_restored.models.front().objects.empty());

    std::string plate_manifest("OWM2", 4);
    append_u32_le(plate_manifest, 1);
    append_u32_le(plate_manifest, 2);
    append_u32_le(plate_manifest, 1);
    append_block_le(plate_manifest, "legacy-v2.stl");
    append_block_le(plate_manifest, "model/stl");
    append_block_le(plate_manifest, "Metadata/orca_web_sources/0.stl");
    append_u64_le(plate_manifest, 84);
    append_double_le(plate_manifest, 0.0);
    append_double_le(plate_manifest, 0.0);
    append_double_le(plate_manifest, 0.0);
    append_double_le(plate_manifest, 0.0);
    append_double_le(plate_manifest, 0.0);
    append_double_le(plate_manifest, 0.0);
    append_double_le(plate_manifest, 1.0);
    plate_manifest.append(3, '\0');
    append_u32_le(plate_manifest, 1);
    append_block_le(plate_manifest, "Front");
    append_block_le(plate_manifest, "Rear");
    orca::web::WebProjectManifest plate_restored;
    REQUIRE(orca::web::parse_web_project_manifest(plate_manifest, plate_restored, error));
    REQUIRE(plate_restored.models.size() == 1);
    CHECK(plate_restored.models.front().plate_index == 1);
    CHECK(plate_restored.models.front().objects.empty());
    REQUIRE(plate_restored.plates.size() == 2);
    CHECK(plate_restored.plates[0].name == "Front");
    CHECK(plate_restored.plates[1].name == "Rear");
    CHECK(plate_restored.plates[0].settings.print_sequence == orca::web::PlatePrintSequence::inherit);
    CHECK(plate_restored.active_plate_index == 1);

    std::string object_manifest("OWM3", 4);
    append_u32_le(object_manifest, 1);
    append_u32_le(object_manifest, 2);
    append_u32_le(object_manifest, 1);
    append_block_le(object_manifest, "legacy-v3.stl");
    append_block_le(object_manifest, "model/stl");
    append_block_le(object_manifest, "Metadata/orca_web_sources/0.stl");
    append_u64_le(object_manifest, 84);
    append_double_le(object_manifest, 0.0);
    append_double_le(object_manifest, 0.0);
    append_double_le(object_manifest, 0.0);
    append_double_le(object_manifest, 0.0);
    append_double_le(object_manifest, 0.0);
    append_double_le(object_manifest, 0.0);
    append_double_le(object_manifest, 1.0);
    object_manifest.append(3, '\0');
    append_u32_le(object_manifest, 1);
    append_u32_le(object_manifest, 0);
    append_block_le(object_manifest, "Front");
    append_block_le(object_manifest, "Rear");
    orca::web::WebProjectManifest object_restored;
    REQUIRE(orca::web::parse_web_project_manifest(object_manifest, object_restored, error));
    REQUIRE(object_restored.models.size() == 1);
    CHECK(object_restored.models.front().objects.empty());
    REQUIRE(object_restored.plates.size() == 2);
    CHECK(object_restored.plates[0].name == "Front");
    CHECK(object_restored.plates[1].name == "Rear");
    CHECK(object_restored.plates[1].settings.spiral_mode == orca::web::PlateSpiralMode::inherit);
    CHECK(object_restored.active_plate_index == 1);

    std::string bed_manifest("OWM4", 4);
    append_u32_le(bed_manifest, 1);
    append_u32_le(bed_manifest, 2);
    append_u32_le(bed_manifest, 1);
    append_block_le(bed_manifest, "legacy-v4.stl");
    append_block_le(bed_manifest, "model/stl");
    append_block_le(bed_manifest, "Metadata/orca_web_sources/0.stl");
    append_u64_le(bed_manifest, 84);
    append_double_le(bed_manifest, 0.0);
    append_double_le(bed_manifest, 0.0);
    append_double_le(bed_manifest, 0.0);
    append_double_le(bed_manifest, 0.0);
    append_double_le(bed_manifest, 0.0);
    append_double_le(bed_manifest, 0.0);
    append_double_le(bed_manifest, 1.0);
    bed_manifest.append(3, '\0');
    append_u32_le(bed_manifest, 1);
    append_u32_le(bed_manifest, 0);
    append_block_le(bed_manifest, "Front");
    bed_manifest.push_back(static_cast<char>(orca::web::PlateBedType::textured_pei));
    bed_manifest.push_back(static_cast<char>(orca::web::PlatePrintSequence::by_object));
    bed_manifest.push_back(static_cast<char>(orca::web::PlateSpiralMode::on));
    append_block_le(bed_manifest, "Rear");
    bed_manifest.append(3, '\0');
    orca::web::WebProjectManifest bed_restored;
    REQUIRE(orca::web::parse_web_project_manifest(bed_manifest, bed_restored, error));
    REQUIRE(bed_restored.plates.size() == 2);
    CHECK(bed_restored.plates[0].settings.bed_type == orca::web::PlateBedType::textured_pei);
    CHECK(bed_restored.plates[0].settings.print_sequence == orca::web::PlatePrintSequence::by_object);
    CHECK(bed_restored.plates[0].settings.spiral_mode == orca::web::PlateSpiralMode::on);
    CHECK_FALSE(bed_restored.plates[0].settings.locked);
    CHECK_FALSE(bed_restored.plates[0].settings.skirt_start_angle.has_value());
    CHECK(bed_restored.plates[0].settings.first_layer_print_sequence.empty());

    std::string lock_manifest("OWM5", 4);
    append_u32_le(lock_manifest, 1);
    append_u32_le(lock_manifest, 2);
    append_u32_le(lock_manifest, 1);
    append_block_le(lock_manifest, "legacy-v5.stl");
    append_block_le(lock_manifest, "model/stl");
    append_block_le(lock_manifest, "Metadata/orca_web_sources/0.stl");
    append_u64_le(lock_manifest, 84);
    append_double_le(lock_manifest, 0.0);
    append_double_le(lock_manifest, 0.0);
    append_double_le(lock_manifest, 0.0);
    append_double_le(lock_manifest, 0.0);
    append_double_le(lock_manifest, 0.0);
    append_double_le(lock_manifest, 0.0);
    append_double_le(lock_manifest, 1.0);
    lock_manifest.append(3, '\0');
    append_u32_le(lock_manifest, 1);
    append_u32_le(lock_manifest, 0);
    append_block_le(lock_manifest, "Front");
    lock_manifest.push_back(1);
    lock_manifest.push_back(2);
    lock_manifest.push_back(1);
    lock_manifest.push_back(1);
    lock_manifest.push_back(0);
    append_u32_le(lock_manifest, 0);
    append_block_le(lock_manifest, "Rear");
    lock_manifest.append(3, '\0');
    lock_manifest.push_back(0);
    lock_manifest.push_back(0);
    append_u32_le(lock_manifest, 0);
    orca::web::WebProjectManifest lock_restored;
    REQUIRE(orca::web::parse_web_project_manifest(lock_manifest, lock_restored, error));
    REQUIRE(lock_restored.plates.size() == 2);
    CHECK(lock_restored.plates[0].settings.bed_type == orca::web::PlateBedType::cool);
    CHECK(lock_restored.plates[0].settings.locked);
    CHECK_FALSE(lock_restored.plates[0].settings.skirt_start_angle.has_value());
    CHECK(lock_restored.plates[0].settings.first_layer_print_sequence.empty());
    CHECK(lock_restored.plates[0].settings.other_layer_print_sequences.empty());

    std::string sequence_manifest("OWM6", 4);
    append_u32_le(sequence_manifest, 1);
    append_u32_le(sequence_manifest, 1);
    append_u32_le(sequence_manifest, 0);
    append_block_le(sequence_manifest, "legacy-v6.stl");
    append_block_le(sequence_manifest, "model/stl");
    append_block_le(sequence_manifest, "Metadata/orca_web_sources/0.stl");
    append_u64_le(sequence_manifest, 84);
    append_double_le(sequence_manifest, 0.0);
    append_double_le(sequence_manifest, 0.0);
    append_double_le(sequence_manifest, 0.0);
    append_double_le(sequence_manifest, 0.0);
    append_double_le(sequence_manifest, 0.0);
    append_double_le(sequence_manifest, 0.0);
    append_double_le(sequence_manifest, 1.0);
    sequence_manifest.append(3, '\0');
    append_u32_le(sequence_manifest, 0);
    append_u32_le(sequence_manifest, 1);
    append_block_le(sequence_manifest, "Legacy object");
    append_u32_le(sequence_manifest, 2);
    sequence_manifest.push_back(1);
    sequence_manifest.push_back(1);
    append_u32_le(sequence_manifest, 0);
    append_block_le(sequence_manifest, "Plate 1");
    sequence_manifest.append(3, '\0');
    sequence_manifest.push_back(0);
    sequence_manifest.push_back(0);
    append_u32_le(sequence_manifest, 0);
    append_u32_le(sequence_manifest, 0);
    orca::web::WebProjectManifest sequence_restored;
    REQUIRE(orca::web::parse_web_project_manifest(sequence_manifest, sequence_restored, error));
    REQUIRE(sequence_restored.models.size() == 1);
    REQUIRE(sequence_restored.models.front().objects.size() == 1);
    const orca::web::ModelObjectState& legacy_object = sequence_restored.models.front().objects.front();
    CHECK(legacy_object.instance_count == 2);
    REQUIRE(legacy_object.instances.size() == 2);
    CHECK(legacy_object.instances[0].visible);
    CHECK(legacy_object.instances[0].printable);
    CHECK_FALSE(legacy_object.config_resolved);
    CHECK(legacy_object.config.empty());

    std::string instance_manifest("OWM7", 4);
    append_u32_le(instance_manifest, 1);
    append_u32_le(instance_manifest, 1);
    append_u32_le(instance_manifest, 0);
    append_block_le(instance_manifest, "legacy-v7.stl");
    append_block_le(instance_manifest, "model/stl");
    append_block_le(instance_manifest, "Metadata/orca_web_sources/0.stl");
    append_u64_le(instance_manifest, 84);
    append_double_le(instance_manifest, 0.0);
    append_double_le(instance_manifest, 0.0);
    append_double_le(instance_manifest, 0.0);
    append_double_le(instance_manifest, 0.0);
    append_double_le(instance_manifest, 0.0);
    append_double_le(instance_manifest, 0.0);
    append_double_le(instance_manifest, 1.0);
    instance_manifest.append(3, '\0');
    append_u32_le(instance_manifest, 0);
    append_u32_le(instance_manifest, 1);
    append_block_le(instance_manifest, "Legacy v7 object");
    append_u32_le(instance_manifest, 1);
    instance_manifest.push_back(1);
    instance_manifest.push_back(1);
    append_u32_le(instance_manifest, 1);
    append_block_le(instance_manifest, "Legacy v7 part");
    append_block_le(instance_manifest, "normal_part");
    instance_manifest.push_back(1);
    append_u32_le(instance_manifest, 1);
    instance_manifest.push_back(1);
    instance_manifest.push_back(1);
    append_block_le(instance_manifest, "Plate 1");
    instance_manifest.append(3, '\0');
    instance_manifest.push_back(0);
    instance_manifest.push_back(0);
    append_u32_le(instance_manifest, 0);
    append_u32_le(instance_manifest, 0);
    orca::web::WebProjectManifest instance_restored;
    REQUIRE(orca::web::parse_web_project_manifest(instance_manifest, instance_restored, error));
    REQUIRE(instance_restored.models.size() == 1);
    REQUIRE(instance_restored.models.front().objects.size() == 1);
    const orca::web::ModelObjectState& v7_object = instance_restored.models.front().objects.front();
    REQUIRE(v7_object.instances.size() == 1);
    CHECK(v7_object.instances[0].visible);
    CHECK(v7_object.instances[0].printable);
    CHECK_FALSE(v7_object.config_resolved);
    CHECK(v7_object.config.empty());
    REQUIRE(v7_object.parts.size() == 1);
    CHECK_FALSE(v7_object.parts[0].config_resolved);
    CHECK(v7_object.parts[0].config.empty());

    orca::web::WebProjectManifest invalid;
    CHECK_FALSE(orca::web::parse_web_project_manifest("", invalid, error));
    CHECK_FALSE(orca::web::parse_web_project_manifest(serialized + "x", invalid, error));
    CHECK_FALSE(orca::web::parse_web_project_manifest(serialized.substr(0, serialized.size() - 1), invalid, error));
    manifest.models[0].objects[0].parts[0].kind = "normal part";
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].name.clear();
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].instances.pop_back();
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].config = {{"Bad-Key", "1"}};
    manifest.models[0].objects[0].config_resolved = true;
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].config_resolved = false;
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].layer_height_profile = {0.0, 0.2};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].layer_height_profile = {0.0, 0.2, 5.0, 0.3, 4.0, 0.2};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].layer_height_profile = {1.0, 0.2, 5.0, 0.3};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].layer_profile_resolved = false;
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].brim_ears[0].radius = 0.05;
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].brim_ears[1].position[0] = std::numeric_limits<double>::infinity();
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].instances[0].arrange_offset_x_mm = 10001.0;
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].parts[2].primitive_size = {4.0};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[0].objects[0].parts[2].primitive_shape = "cube";
    manifest.models[0].objects[0].parts[2].primitive_size = {4.0, 4.0, 4.0};
    manifest.models[0].objects[0].parts[0].primitive_shape = "sphere";
    manifest.models[0].objects[0].parts[0].primitive_size = {4.0};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[0].objects = bracket.objects;
    manifest.models[1].source_entry = bracket.source_entry;
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models[1].source_entry = plate.source_entry;
    manifest.active_plate_index = 2;
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.active_plate_index = 1;
    manifest.plates.push_back({"", {}});
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.plates.back().name = "Bad settings";
    manifest.plates.back().settings.bed_type = static_cast<orca::web::PlateBedType>(255);
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.plates.back().settings = {};
    manifest.plates.back().settings.skirt_start_angle = 181.0;
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.plates.back().settings = {};
    manifest.plates.back().settings.first_layer_print_sequence = {1, 1};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.plates.back().settings.first_layer_print_sequence = {0};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.plates.back().settings = {};
    manifest.plates.back().settings.other_layer_print_sequences = {
        {2, 4, {1}},
        {4, 6, {2}},
    };
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.plates.back().settings.other_layer_print_sequences = {{1, 3, {1}}};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.plates.back().settings.other_layer_print_sequences = {{2, 3, {1, 1}}};
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
    manifest.models.clear();
    CHECK(orca::web::serialize_web_project_manifest(manifest).empty());
}

TEST_CASE("OWM12 manifests retain arranged instances while OWM8 through OWM11 remain readable", "[WebGUI]")
{
    orca::web::WebProjectManifest restored;
    std::string error;

    const std::string legacy = single_object_manifest("OWM8", false, {});
    REQUIRE(orca::web::parse_web_project_manifest(legacy, restored, error));
    REQUIRE(restored.models.size() == 1);
    REQUIRE(restored.models.front().objects.size() == 1);
    CHECK_FALSE(restored.models.front().objects.front().layer_profile_resolved);
    CHECK(restored.models.front().objects.front().layer_height_profile.empty());

    const std::vector<double> profile{0.0, 0.2, 4.0, 0.3, 10.0, 0.15};
    const std::string previous = single_object_manifest("OWM9", true, profile);
    REQUIRE(orca::web::parse_web_project_manifest(previous, restored, error));
    CHECK(restored.models.front().objects.front().layer_profile_resolved);
    CHECK(restored.models.front().objects.front().layer_height_profile == profile);
    CHECK_FALSE(restored.models.front().objects.front().brim_ears_resolved);

    const std::string previous_v11 = single_object_manifest("OWM11", true, profile);
    REQUIRE(orca::web::parse_web_project_manifest(previous_v11, restored, error));
    REQUIRE(restored.models.size() == 1);
    REQUIRE(restored.models.front().objects.size() == 1);
    CHECK(restored.models.front().objects.front().layer_profile_resolved);
    CHECK(restored.models.front().objects.front().layer_height_profile == profile);
    CHECK(restored.models.front().objects.front().brim_ears_resolved);
    REQUIRE(restored.models.front().objects.front().brim_ears.size() == 1);
    CHECK(restored.models.front().objects.front().brim_ears.front() ==
          orca::web::ModelBrimEarState{{3.0, 4.0, -0.5}, 2.5});
    CHECK(restored.models.front().objects.front().parts.empty());
    CHECK_THAT(restored.models.front().objects.front().instances.front().arrange_offset_x_mm,
               Catch::Matchers::WithinAbs(0.0, 1e-9));

    const std::string current = single_object_manifest("OWM12", true, profile);
    const bool current_ok = orca::web::parse_web_project_manifest(current, restored, error);
    INFO(error);
    REQUIRE(current_ok);
    REQUIRE(restored.models.size() == 1);
    REQUIRE(restored.models.front().objects.size() == 1);
    CHECK(restored.models.front().objects.front().brim_ears_resolved);
    CHECK(restored.models.front().objects.front().brim_ears.size() == 1);
    REQUIRE(restored.models.front().objects.front().instances.size() == 1);
    CHECK_THAT(restored.models.front().objects.front().instances.front().arrange_offset_x_mm,
               Catch::Matchers::WithinAbs(1.5, 1e-9));
    CHECK_THAT(restored.models.front().objects.front().instances.front().arrange_offset_y_mm,
               Catch::Matchers::WithinAbs(-2.5, 1e-9));
    CHECK_THAT(restored.models.front().objects.front().instances.front().arrange_rotation_z_degrees,
               Catch::Matchers::WithinAbs(30.0, 1e-9));

    const std::string previous_v10 = single_object_manifest("OWM10", true, profile);
    const bool previous_v10_ok = orca::web::parse_web_project_manifest(previous_v10, restored, error);
    INFO(error);
    REQUIRE(previous_v10_ok);
    REQUIRE(restored.models.size() == 1);
    REQUIRE(restored.models.front().objects.size() == 1);
    CHECK(restored.models.front().objects.front().layer_profile_resolved);
    CHECK(restored.models.front().objects.front().layer_height_profile == profile);
    CHECK_FALSE(restored.models.front().objects.front().brim_ears_resolved);

    CHECK_FALSE(orca::web::parse_web_project_manifest(
        single_object_manifest("OWM10", true, {0.0, 0.2}), restored, error));
    CHECK_FALSE(orca::web::parse_web_project_manifest(
        single_object_manifest("OWM10", true, {0.0, 0.2, 4.0, 0.3, 3.0, 0.2}), restored, error));
    CHECK_FALSE(orca::web::parse_web_project_manifest(
        single_object_manifest("OWM10", true, {1.0, 0.2, 4.0, 0.3}), restored, error));
    CHECK_FALSE(orca::web::parse_web_project_manifest(
        single_object_manifest("OWM10", false, profile), restored, error));
}

TEST_CASE("A model preview job with no models completes with an error", "[WebGUI]")
{
    std::promise<orca::web::ModelPreviewResult> completed;
    auto future = completed.get_future();

    orca::web::ModelPreviewJob job;
    REQUIRE(job.start({}, [&completed](orca::web::ModelPreviewResult result) {
        completed.set_value(std::move(result));
    }));
    REQUIRE(future.wait_for(std::chrono::seconds(5)) == std::future_status::ready);

    const auto result = future.get();
    CHECK_FALSE(result.success);
    CHECK(result.error.empty() == false);
}

TEST_CASE("A model export job writes a downloadable STL when native support is available", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          input_path = temporary.path / "tetrahedron.stl";
    write_file(input_path,
               "solid tetrahedron\n"
               "facet normal 0 0 -1\nouter loop\nvertex 0 0 0\nvertex 0 1 0\nvertex 1 0 0\nendloop\nendfacet\n"
               "facet normal 0 -1 0\nouter loop\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 0 1\nendloop\nendfacet\n"
               "facet normal -1 0 0\nouter loop\nvertex 0 0 0\nvertex 0 0 1\nvertex 0 1 0\nendloop\nendfacet\n"
               "facet normal 1 1 1\nouter loop\nvertex 1 0 0\nvertex 0 1 0\nvertex 0 0 1\nendloop\nendfacet\n"
               "endsolid tetrahedron\n");
    const std::uint64_t size = std::filesystem::file_size(input_path);
    orca::web::ModelFile input{1, "part.stl", "model/stl", input_path, size, orca::web::ModelTransform{}};
    input.transform.x_mm = 10.0;
    const auto output = temporary.path / "export.stl";

    std::promise<orca::web::ModelExportResult> completed;
    auto future = completed.get_future();
    orca::web::ModelExportJob job;
    REQUIRE(job.start(input, output, [&completed](orca::web::ModelExportResult result) {
        completed.set_value(std::move(result));
    }));
    REQUIRE(future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);

    const auto result = future.get();
    if (orca::web::ModelExportJob::available()) {
        REQUIRE(result.success);
        CHECK(result.path == output);
        CHECK(result.bytes > 84);
        CHECK(std::filesystem::file_size(output) == result.bytes);
    } else {
        CHECK_FALSE(result.success);
        CHECK(result.error.empty() == false);
    }
}

TEST_CASE("An imported G-code job uses the native processor when available", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          gcode_path = temporary.path / "opened.gcode";
    write_file(gcode_path,
               "M83\nG90\n"
               "; CHANGE_LAYER\n; LAYER_HEIGHT: 0.2\nG1 Z0.2 F12000\n"
               "; FEATURE: Outer wall\n"
               "G1 X10 Y10 F12000\nG1 X20 Y10 E1 F3000\nG1 X20 Y20 E1\n");

    std::promise<orca::web::SliceResult> completed;
    auto future = completed.get_future();
    orca::web::GCodeImportJob job;
    REQUIRE(job.start(gcode_path, [&completed](orca::web::SliceResult result) {
        completed.set_value(std::move(result));
    }));
    REQUIRE(future.wait_for(std::chrono::seconds(15)) == std::future_status::ready);

    const auto result = future.get();
    if (orca::web::GCodeImportJob::available()) {
        REQUIRE(result.success);
        REQUIRE(result.toolpaths);
        CHECK(result.toolpaths->extrusion_segments > 0);
        CHECK(result.statistics.imported_gcode);
        CHECK(result.statistics.gcode_bytes == std::filesystem::file_size(gcode_path));
        CHECK_FALSE(result.statistics.estimated_print_time.empty());
    } else {
        CHECK_FALSE(result.success);
        CHECK(result.error.empty() == false);
    }
}

TEST_CASE("Web print overrides accept only bounded process values", "[WebGUI]")
{
    const auto parsed = orca::web::parse_print_overrides({
        "0.24", "0.3", "4", "25%", "true",
    });
    REQUIRE(parsed.ok);
    CHECK(parsed.values.at("layer_height") == "0.24");
    CHECK(parsed.values.at("initial_layer_print_height") == "0.3");
    CHECK(parsed.values.at("wall_loops") == "4");
    CHECK(parsed.values.at("sparse_infill_density") == "25%");
    CHECK(parsed.values.at("enable_support") == "1");

    orca::web::PrintOverrideInput detailed;
    detailed.top_shell_layers = "6";
    detailed.bottom_shell_layers = "4";
    detailed.top_shell_thickness = "0.8";
    detailed.bottom_shell_thickness = "0.6";
    detailed.ensure_vertical_shell_thickness = "ensure_all";
    detailed.top_surface_pattern = "monotonicline";
    detailed.top_surface_density = "90%";
    detailed.bottom_surface_pattern = "monotonic";
    detailed.bottom_surface_density = "100%";
    detailed.support_type = "tree(auto)";
    detailed.support_style = "organic";
    detailed.support_on_build_plate_only = "true";
    detailed.support_critical_regions_only = "false";
    detailed.support_remove_small_overhang = "true";
    detailed.support_object_xy_distance = "0.4";
    detailed.support_top_z_distance = "0.2";
    detailed.support_bottom_z_distance = "0.3";
    detailed.support_interface_loop_pattern = "false";
    detailed.support_interface_top_layers = "3";
    detailed.support_interface_bottom_layers = "2";
    detailed.support_interface_spacing = "0.4";
    detailed.support_bottom_interface_spacing = "0.6";
    detailed.support_base_pattern = "honeycomb";
    detailed.support_interface_pattern = "grid";
    detailed.support_expansion = "0.1";
    detailed.internal_solid_infill_pattern = "rectilinear";
    detailed.bridge_angle = "90";
    detailed.top_layer_direction = "-1";
    detailed.bottom_layer_direction = "175";
    detailed.fill_multiline = "3";
    detailed.sparse_infill_strategy = "non_crossing";
    detailed.sparse_infill_smooth_factor = "50%";
    detailed.infill_combination = "true";
    detailed.infill_shift_step = "0.4";
    detailed.infill_combination_max_layer_height = "90%";
    detailed.infill_anchor = "15%";
    detailed.infill_anchor_max = "4";
    detailed.infill_wall_overlap = "15%";
    detailed.top_bottom_infill_wall_overlap = "25%";
    detailed.support_threshold_angle = "45";
    detailed.line_width = "0.45";
    detailed.initial_layer_line_width = "110%";
    detailed.outer_wall_line_width = "0.42";
    detailed.inner_wall_line_width = "0.48";
    detailed.sparse_infill_line_width = "0.5";
    detailed.internal_solid_infill_line_width = "0.46";
    detailed.top_surface_line_width = "0.4";
    detailed.support_line_width = "0.36";
    detailed.wall_generator = "arachne";
    detailed.wall_distribution_count = "2";
    detailed.resolution = "0.02";
    detailed.slice_closing_radius = "0.05";
    detailed.xy_contour_compensation = "0.1";
    detailed.xy_hole_compensation = "-0.1";
    detailed.hole_to_polyhole = "true";
    detailed.wall_transition_length = "120%";
    detailed.wall_transition_filter_deviation = "30%";
    detailed.wall_transition_angle = "45";
    detailed.enable_arc_fitting = "enabled";
    detailed.wall_sequence = "inner-outer-inner wall";
    detailed.wall_direction = "cw";
    detailed.precise_outer_wall = "true";
    detailed.is_infill_first = "true";
    detailed.first_layer_infill_first = "false";
    detailed.detect_overhang_wall = "true";
    detailed.spiral_mode = "false";
    detailed.spiral_mode_smooth = "true";
    detailed.elefant_foot_compensation = "0.2";
    detailed.elefant_foot_compensation_layers = "3";
    detailed.detect_thin_wall = "true";
    detailed.only_one_wall_first_layer = "true";
    detailed.only_one_wall_top = "true";
    detailed.only_one_wall_bottom = "false";
    detailed.reduce_crossing_wall = "true";
    detailed.max_travel_detour_distance = "120%";
    detailed.infill_direction = "45";
    detailed.solid_infill_direction = "135";
    detailed.sparse_infill_pattern = "gyroid";
    detailed.ironing_type = "topmost";
    detailed.ironing_pattern = "concentric";
    detailed.ironing_flow = "15%";
    detailed.ironing_spacing = "0.12";
    detailed.ironing_inset = "1.5";
    detailed.ironing_speed = "18";
    detailed.ironing_angle = "30";
    detailed.ironing_angle_fixed = "true";
    detailed.ironing_expansion = "0.2";
    detailed.seam_position = "aligned_back";
    detailed.staggered_inner_seams = "true";
    detailed.seam_gap = "12%";
    detailed.seam_slope_type = "all";
    detailed.seam_slope_conditional = "true";
    detailed.scarf_angle_threshold = "155";
    detailed.scarf_overhang_threshold = "40%";
    detailed.scarf_joint_speed = "80%";
    detailed.scarf_joint_flow_ratio = "1.05";
    detailed.seam_slope_start_height = "1.2";
    detailed.role_based_wipe_speed = "true";
    detailed.wipe_on_loops = "true";
    detailed.initial_layer_speed = "25";
    detailed.initial_layer_infill_speed = "50";
    detailed.initial_layer_travel_speed = "80%";
    detailed.outer_wall_speed = "120";
    detailed.inner_wall_speed = "180";
    detailed.small_perimeter_speed = "80%";
    detailed.sparse_infill_speed = "220";
    detailed.internal_solid_infill_speed = "140";
    detailed.top_surface_speed = "90";
    detailed.enable_overhang_speed = "true";
    detailed.slowdown_for_curled_perimeters = "false";
    detailed.allow_overhang_speedup = "true";
    detailed.overhang_0_4_speed = "0";
    detailed.overhang_1_4_speed = "85%";
    detailed.overhang_2_4_speed = "70%";
    detailed.overhang_3_4_speed = "55%";
    detailed.overhang_4_4_speed = "40%";
    detailed.overhang_totally_speed = "30%";
    detailed.internal_bridge_speed = "125%";
    detailed.bridge_speed = "35";
    detailed.wave_bridge_speed = "50%";
    detailed.gap_infill_speed = "40";
    detailed.support_speed = "65";
    detailed.support_interface_speed = "55";
    detailed.small_support_perimeter_speed = "75%";
    detailed.travel_speed = "300";
    detailed.print_sequence = "by object";
    detailed.print_order = "snake";
    detailed.default_acceleration = "6500";
    detailed.travel_acceleration = "12000";
    detailed.initial_layer_travel_acceleration = "80%";
    detailed.bridge_acceleration = "60%";
    detailed.top_surface_acceleration = "800";
    detailed.outer_wall_acceleration = "1000";
    detailed.inner_wall_acceleration = "9000";
    detailed.sparse_infill_acceleration = "90%";
    detailed.internal_solid_infill_acceleration = "85%";
    detailed.initial_layer_acceleration = "300";
    detailed.accel_to_decel_enable = "true";
    detailed.accel_to_decel_factor = "50%";
    detailed.default_jerk = "10";
    detailed.default_junction_deviation = "0.05";
    detailed.outer_wall_jerk = "8";
    detailed.inner_wall_jerk = "9";
    detailed.top_surface_jerk = "7";
    detailed.infill_jerk = "11";
    detailed.initial_layer_jerk = "6";
    detailed.travel_jerk = "15";
    detailed.initial_layer_travel_jerk = "75%";
    detailed.brim_type = "outer_only";
    detailed.brim_width = "4.5";
    detailed.brim_object_gap = "0.2";
    detailed.brim_flow_ratio = "1.1";
    detailed.brim_use_efc_outline = "true";
    detailed.combine_brims = "false";
    detailed.brim_ears = "true";
    detailed.brim_ears_max_angle = "130";
    detailed.brim_ears_detection_length = "1.5";
    detailed.brim_ears_outer_only = "false";
    detailed.skirt_loops = "2";
    detailed.skirt_distance = "3";
    detailed.skirt_height = "2";
    detailed.skirt_speed = "40";
    detailed.min_skirt_length = "10";
    detailed.skirt_type = "perobject";
    detailed.draft_shield = "enabled";
    detailed.single_loop_draft_shield = "true";
    detailed.nozzle_temperature = "220";
    detailed.nozzle_temperature_initial_layer = "225";
    detailed.supertack_plate_temp = "35";
    detailed.supertack_plate_temp_initial_layer = "35";
    detailed.cool_plate_temp = "40";
    detailed.cool_plate_temp_initial_layer = "45";
    detailed.textured_cool_plate_temp = "45";
    detailed.textured_cool_plate_temp_initial_layer = "50";
    detailed.eng_plate_temp = "50";
    detailed.eng_plate_temp_initial_layer = "55";
    detailed.hot_plate_temp = "55";
    detailed.hot_plate_temp_initial_layer = "60";
    detailed.textured_plate_temp = "60";
    detailed.textured_plate_temp_initial_layer = "65";
    detailed.chamber_temperature = "45";
    detailed.chamber_minimal_temperature = "40";
    detailed.filament_flow_ratio = "0.97";
    detailed.enable_pressure_advance = "true";
    detailed.pressure_advance = "0.04";
    detailed.print_flow_ratio = "0.95";
    detailed.set_other_flow_ratios = "true";
    detailed.first_layer_flow_ratio = "1.02";
    detailed.outer_wall_flow_ratio = "0.98";
    detailed.inner_wall_flow_ratio = "1.01";
    detailed.overhang_flow_ratio = "0.9";
    detailed.sparse_infill_flow_ratio = "1.03";
    detailed.internal_solid_infill_flow_ratio = "0.99";
    detailed.top_solid_infill_flow_ratio = "0.95";
    detailed.bottom_solid_infill_flow_ratio = "1.04";
    detailed.gap_fill_flow_ratio = "0.9";
    detailed.support_flow_ratio = "0.92";
    detailed.support_interface_flow_ratio = "0.94";
    detailed.bridge_flow = "0.97";
    detailed.internal_bridge_flow = "0.96";
    detailed.internal_bridge_angle = "45";
    detailed.relative_bridge_angle = "true";
    detailed.bridge_density = "110%";
    detailed.internal_bridge_density = "105%";
    detailed.bridge_line_width = "0.42";
    detailed.thick_bridges = "true";
    detailed.thick_internal_bridges = "false";
    detailed.enable_extra_bridge_layer = "internal_bridge_only";
    detailed.dont_filter_internal_bridges = "limited";
    detailed.bridge_no_support = "true";
    detailed.max_bridge_length = "25";
    detailed.max_volumetric_speed = "12.5";
    detailed.fan_min_speed = "35";
    detailed.fan_max_speed = "100";
    detailed.close_fan_layers = "2";
    detailed.full_fan_speed_layer = "8";
    detailed.slow_down_layer_time = "10";
    detailed.slow_down_for_layer_cooling = "true";
    detailed.fan_cooling_layer_time = "30";
    detailed.slow_down_layers = "2";
    detailed.slow_down_min_speed = "8";
    detailed.reduce_fan_stop_start_freq = "true";
    detailed.dont_slow_down_outer_wall = "false";
    detailed.overhang_fan_speed = "85";
    detailed.initial_layer_fan_speed = "20";
    detailed.support_material_interface_fan_speed = "60";
    detailed.internal_bridge_fan_speed = "50";
    detailed.ironing_fan_speed = "30";
    detailed.auxiliary_fan = "true";
    detailed.additional_cooling_fan_speed = "40";
    detailed.fan_speedup_time = "1.5";
    detailed.fan_speedup_overhangs = "true";
    detailed.fan_kickstart = "2";
    detailed.retraction_length = "1.2";
    detailed.retraction_speed = "45";
    detailed.retract_when_changing_layer = "true";
    detailed.z_hop = "0.6";
    detailed.z_hop_types = "Spiral Lift";
    detailed.retract_lift_above = "0.2";
    detailed.retract_lift_below = "10";
    detailed.wipe = "true";
    detailed.wipe_distance = "2";
    detailed.wipe_speed = "75%";
    detailed.retract_restart_extra = "0.1";
    detailed.nozzle_diameter = "0.4, 0.6";
    detailed.printable_height = "240";
    detailed.z_offset = "-0.05";
    detailed.gcode_flavor = "klipper";
    detailed.use_relative_e_distances = "true";
    detailed.use_firmware_retraction = "false";
    detailed.gcode_skip_config_block = "true";
    detailed.machine_max_speed_x = "500, 300";
    detailed.machine_max_speed_y = "450, 250";
    detailed.machine_max_speed_z = "12, 8";
    detailed.machine_max_speed_e = "100, 70";
    detailed.machine_max_acceleration_x = "10000, 7000";
    detailed.machine_max_acceleration_y = "9000, 6000";
    detailed.machine_max_acceleration_z = "500, 350";
    detailed.machine_max_acceleration_e = "5000, 3000";
    detailed.machine_max_acceleration_extruding = "7000, 5000";
    detailed.machine_max_acceleration_retracting = "2000, 1500";
    detailed.machine_max_acceleration_travel = "8000, 6000";
    detailed.machine_max_jerk_x = "10, 8";
    detailed.machine_max_jerk_y = "9, 7";
    detailed.machine_max_jerk_z = "0.4, 0.3";
    detailed.machine_max_jerk_e = "5, 4";
    detailed.machine_start_gcode = "G90\nG28";
    detailed.machine_end_gcode = "M104 S0\nM84";
    detailed.printing_by_object_gcode = "G4 P100";
    detailed.change_filament_gcode = "G92 E0\nG1 E-1 F300";
    detailed.before_layer_change_gcode = "; before {z}";
    detailed.layer_change_gcode = "; layer {layer_num}";
    detailed.process_change_extrusion_role_gcode = "; role {extrusion_role}";
    detailed.change_extrusion_role_gcode = "; change role";
    const auto detailed_result = orca::web::parse_print_overrides(detailed);
    REQUIRE(detailed_result.ok);
    CHECK(detailed_result.values.at("top_shell_layers") == "6");
    CHECK(detailed_result.values.at("top_shell_thickness") == "0.8");
    CHECK(detailed_result.values.at("ensure_vertical_shell_thickness") == "ensure_all");
    CHECK(detailed_result.values.at("top_surface_pattern") == "monotonicline");
    CHECK(detailed_result.values.at("top_surface_density") == "90");
    CHECK(detailed_result.values.at("support_type") == "tree(auto)");
    CHECK(detailed_result.values.at("support_style") == "organic");
    CHECK(detailed_result.values.at("support_on_build_plate_only") == "1");
    CHECK(detailed_result.values.at("support_top_z_distance") == "0.2");
    CHECK(detailed_result.values.at("support_interface_bottom_layers") == "2");
    CHECK(detailed_result.values.at("support_base_pattern") == "honeycomb");
    CHECK(detailed_result.values.at("support_interface_pattern") == "grid");
    CHECK(detailed_result.values.at("bottom_layer_direction") == "175");
    CHECK(detailed_result.values.at("fill_multiline") == "3");
    CHECK(detailed_result.values.at("sparse_infill_strategy") == "non_crossing");
    CHECK(detailed_result.values.at("sparse_infill_smooth_factor") == "50");
    CHECK(detailed_result.values.at("infill_combination") == "1");
    CHECK(detailed_result.values.at("infill_combination_max_layer_height") == "90%");
    CHECK(detailed_result.values.at("infill_anchor") == "15%");
    CHECK(detailed_result.values.at("infill_wall_overlap") == "15");
    CHECK(detailed_result.values.at("line_width") == "0.45");
    CHECK(detailed_result.values.at("initial_layer_line_width") == "110%");
    CHECK(detailed_result.values.at("wall_generator") == "arachne");
    CHECK(detailed_result.values.at("resolution") == "0.02");
    CHECK(detailed_result.values.at("slice_closing_radius") == "0.05");
    CHECK(detailed_result.values.at("xy_contour_compensation") == "0.1");
    CHECK(detailed_result.values.at("xy_hole_compensation") == "-0.1");
    CHECK(detailed_result.values.at("wall_transition_length") == "120");
    CHECK(detailed_result.values.at("enable_arc_fitting") == "enabled");
    CHECK(detailed_result.values.at("wall_sequence") == "inner-outer-inner wall");
    CHECK(detailed_result.values.at("wall_direction") == "cw");
    CHECK(detailed_result.values.at("precise_outer_wall") == "1");
    CHECK(detailed_result.values.at("is_infill_first") == "1");
    CHECK(detailed_result.values.at("detect_overhang_wall") == "1");
    CHECK(detailed_result.values.at("spiral_mode") == "0");
    CHECK(detailed_result.values.at("elefant_foot_compensation") == "0.2");
    CHECK(detailed_result.values.at("elefant_foot_compensation_layers") == "3");
    CHECK(detailed_result.values.at("detect_thin_wall") == "1");
    CHECK(detailed_result.values.at("only_one_wall_top") == "1");
    CHECK(detailed_result.values.at("reduce_crossing_wall") == "1");
    CHECK(detailed_result.values.at("max_travel_detour_distance") == "120%");
    CHECK(detailed_result.values.at("infill_direction") == "45");
    CHECK(detailed_result.values.at("sparse_infill_pattern") == "gyroid");
    CHECK(detailed_result.values.at("ironing_type") == "topmost");
    CHECK(detailed_result.values.at("ironing_pattern") == "concentric");
    CHECK(detailed_result.values.at("ironing_flow") == "15");
    CHECK(detailed_result.values.at("ironing_spacing") == "0.12");
    CHECK(detailed_result.values.at("ironing_angle_fixed") == "1");
    CHECK(detailed_result.values.at("seam_position") == "aligned_back");
    CHECK(detailed_result.values.at("seam_gap") == "12%");
    CHECK(detailed_result.values.at("seam_slope_type") == "all");
    CHECK(detailed_result.values.at("scarf_overhang_threshold") == "40");
    CHECK(detailed_result.values.at("scarf_joint_speed") == "80%");
    CHECK(detailed_result.values.at("role_based_wipe_speed") == "1");
    CHECK(detailed_result.values.at("initial_layer_speed") == "25");
    CHECK(detailed_result.values.at("initial_layer_travel_speed") == "80%");
    CHECK(detailed_result.values.at("outer_wall_speed") == "120");
    CHECK(detailed_result.values.at("small_perimeter_speed") == "80%");
    CHECK(detailed_result.values.at("internal_solid_infill_speed") == "140");
    CHECK(detailed_result.values.at("top_surface_speed") == "90");
    CHECK(detailed_result.values.at("enable_overhang_speed") == "1");
    CHECK(detailed_result.values.at("slowdown_for_curled_perimeters") == "0");
    CHECK(detailed_result.values.at("allow_overhang_speedup") == "1");
    CHECK(detailed_result.values.at("overhang_0_4_speed") == "0");
    CHECK(detailed_result.values.at("overhang_4_4_speed") == "40%");
    CHECK(detailed_result.values.at("internal_bridge_speed") == "125%");
    CHECK(detailed_result.values.at("bridge_speed") == "35");
    CHECK(detailed_result.values.at("wave_bridge_speed") == "50%");
    CHECK(detailed_result.values.at("gap_infill_speed") == "40");
    CHECK(detailed_result.values.at("support_speed") == "65");
    CHECK(detailed_result.values.at("support_interface_speed") == "55");
    CHECK(detailed_result.values.at("small_support_perimeter_speed") == "75%");
    CHECK(detailed_result.values.at("print_sequence") == "by object");
    CHECK(detailed_result.values.at("print_order") == "snake");
    CHECK(detailed_result.values.at("default_acceleration") == "6500");
    CHECK(detailed_result.values.at("initial_layer_travel_acceleration") == "80%");
    CHECK(detailed_result.values.at("bridge_acceleration") == "60%");
    CHECK(detailed_result.values.at("accel_to_decel_enable") == "1");
    CHECK(detailed_result.values.at("accel_to_decel_factor") == "50");
    CHECK(detailed_result.values.at("default_junction_deviation") == "0.05");
    CHECK(detailed_result.values.at("initial_layer_travel_jerk") == "75%");
    CHECK(detailed_result.values.at("brim_type") == "outer_only");
    CHECK(detailed_result.values.at("brim_width") == "4.5");
    CHECK(detailed_result.values.at("brim_object_gap") == "0.2");
    CHECK(detailed_result.values.at("brim_flow_ratio") == "1.1");
    CHECK(detailed_result.values.at("brim_ears") == "1");
    CHECK(detailed_result.values.at("skirt_loops") == "2");
    CHECK(detailed_result.values.at("skirt_type") == "perobject");
    CHECK(detailed_result.values.at("draft_shield") == "enabled");
    CHECK(detailed_result.values.at("nozzle_temperature") == "220");
    CHECK(detailed_result.values.at("supertack_plate_temp") == "35");
    CHECK(detailed_result.values.at("cool_plate_temp") == "40");
    CHECK(detailed_result.values.at("textured_cool_plate_temp") == "45");
    CHECK(detailed_result.values.at("eng_plate_temp") == "50");
    CHECK(detailed_result.values.at("hot_plate_temp") == "55");
    CHECK(detailed_result.values.at("textured_plate_temp") == "60");
    CHECK(detailed_result.values.at("chamber_temperature") == "45");
    CHECK(detailed_result.values.at("chamber_minimal_temperature") == "40");
    CHECK(detailed_result.values.at("filament_flow_ratio") == "0.97");
    CHECK(detailed_result.values.at("enable_pressure_advance") == "1");
    CHECK(detailed_result.values.at("pressure_advance") == "0.04");
    CHECK(detailed_result.values.at("print_flow_ratio") == "0.95");
    CHECK(detailed_result.values.at("set_other_flow_ratios") == "1");
    CHECK(detailed_result.values.at("first_layer_flow_ratio") == "1.02");
    CHECK(detailed_result.values.at("top_solid_infill_flow_ratio") == "0.95");
    CHECK(detailed_result.values.at("bridge_flow") == "0.97");
    CHECK(detailed_result.values.at("internal_bridge_angle") == "45");
    CHECK(detailed_result.values.at("bridge_density") == "110");
    CHECK(detailed_result.values.at("bridge_line_width") == "0.42");
    CHECK(detailed_result.values.at("enable_extra_bridge_layer") == "internal_bridge_only");
    CHECK(detailed_result.values.at("bridge_no_support") == "1");
    CHECK(detailed_result.values.at("filament_max_volumetric_speed") == "12.5");
    CHECK(detailed_result.values.at("fan_min_speed") == "35");
    CHECK(detailed_result.values.at("close_fan_the_first_x_layers") == "2");
    CHECK(detailed_result.values.at("slow_down_for_layer_cooling") == "1");
    CHECK(detailed_result.values.at("fan_cooling_layer_time") == "30");
    CHECK(detailed_result.values.at("slow_down_layers") == "2");
    CHECK(detailed_result.values.at("overhang_fan_speed") == "85");
    CHECK(detailed_result.values.at("initial_layer_fan_speed") == "20");
    CHECK(detailed_result.values.at("auxiliary_fan") == "1");
    CHECK(detailed_result.values.at("fan_speedup_time") == "1.5");
    CHECK(detailed_result.values.at("fan_kickstart") == "2");
    CHECK(detailed_result.values.at("retraction_length") == "1.2");
    CHECK(detailed_result.values.at("retract_when_changing_layer") == "1");
    CHECK(detailed_result.values.at("z_hop") == "0.6");
    CHECK(detailed_result.values.at("z_hop_types") == "Spiral Lift");
    CHECK(detailed_result.values.at("retract_lift_below") == "10");
    CHECK(detailed_result.values.at("wipe") == "1");
    CHECK(detailed_result.values.at("wipe_speed") == "75%");
    CHECK(detailed_result.values.at("nozzle_diameter") == "0.4,0.6");
    CHECK(detailed_result.values.at("printable_height") == "240");
    CHECK(detailed_result.values.at("z_offset") == "-0.05");
    CHECK(detailed_result.values.at("gcode_flavor") == "klipper");
    CHECK(detailed_result.values.at("use_relative_e_distances") == "1");
    CHECK(detailed_result.values.at("use_firmware_retraction") == "0");
    CHECK(detailed_result.values.at("gcode_skip_config_block") == "1");
    CHECK(detailed_result.values.at("machine_max_speed_x") == "500,300");
    CHECK(detailed_result.values.at("machine_max_acceleration_extruding") == "7000,5000");
    CHECK(detailed_result.values.at("machine_max_jerk_z") == "0.4,0.3");
    CHECK(detailed_result.values.at("machine_start_gcode") == "G90\nG28");
    CHECK(detailed_result.values.at("machine_end_gcode") == "M104 S0\nM84");
    CHECK(detailed_result.values.at("printing_by_object_gcode") == "G4 P100");
    CHECK(detailed_result.values.at("change_filament_gcode") == "G92 E0\nG1 E-1 F300");
    CHECK(detailed_result.values.at("before_layer_change_gcode") == "; before {z}");
    CHECK(detailed_result.values.at("layer_change_gcode") == "; layer {layer_num}");
    CHECK(detailed_result.values.at("process_change_extrusion_role_gcode") == "; role {extrusion_role}");
    CHECK(detailed_result.values.at("change_extrusion_role_gcode") == "; change role");

    const auto invalid = orca::web::parse_print_overrides({
        "0.2", "0.2", "many", "", "",
    });
    CHECK_FALSE(invalid.ok);
    CHECK(invalid.error.empty() == false);
    orca::web::PrintOverrideInput invalid_brim;
    invalid_brim.brim_type = "bogus";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_brim).ok);
    orca::web::PrintOverrideInput invalid_percentage;
    invalid_percentage.small_perimeter_speed = "80 percent";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_percentage).ok);
    orca::web::PrintOverrideInput invalid_overhang;
    invalid_overhang.overhang_2_4_speed = "-5%";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_overhang).ok);
    orca::web::PrintOverrideInput invalid_acceleration;
    invalid_acceleration.bridge_acceleration = "-1";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_acceleration).ok);
    orca::web::PrintOverrideInput invalid_factor;
    invalid_factor.accel_to_decel_factor = "101%";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_factor).ok);
    orca::web::PrintOverrideInput invalid_line_width;
    invalid_line_width.line_width = "-0.1";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_line_width).ok);
    orca::web::PrintOverrideInput invalid_pattern;
    invalid_pattern.sparse_infill_pattern = "not-a-pattern";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_pattern).ok);
    orca::web::PrintOverrideInput invalid_bottom_density;
    invalid_bottom_density.bottom_surface_density = "5";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_bottom_density).ok);
    orca::web::PrintOverrideInput invalid_bridge_angle;
    invalid_bridge_angle.bridge_angle = "181";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_bridge_angle).ok);
    orca::web::PrintOverrideInput invalid_support_type;
    invalid_support_type.support_type = "unknown";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_support_type).ok);
    orca::web::PrintOverrideInput invalid_support_layers;
    invalid_support_layers.support_interface_bottom_layers = "-2";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_support_layers).ok);
    orca::web::PrintOverrideInput invalid_fan_speed;
    invalid_fan_speed.initial_layer_fan_speed = "-2";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_fan_speed).ok);
    orca::web::PrintOverrideInput invalid_fan_time;
    invalid_fan_time.fan_cooling_layer_time = "1001";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_fan_time).ok);
    orca::web::PrintOverrideInput invalid_bed_temperature;
    invalid_bed_temperature.supertack_plate_temp = "121";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_bed_temperature).ok);
    orca::web::PrintOverrideInput invalid_z_hop;
    invalid_z_hop.z_hop = "6";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_z_hop).ok);
    orca::web::PrintOverrideInput invalid_ironing_spacing;
    invalid_ironing_spacing.ironing_spacing = "1.1";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_ironing_spacing).ok);
    orca::web::PrintOverrideInput invalid_brim_gap;
    invalid_brim_gap.brim_object_gap = "2.1";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_brim_gap).ok);
    orca::web::PrintOverrideInput invalid_skirt_loops;
    invalid_skirt_loops.skirt_loops = "11";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_skirt_loops).ok);
    orca::web::PrintOverrideInput invalid_scarf_angle;
    invalid_scarf_angle.scarf_angle_threshold = "181";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_scarf_angle).ok);
    orca::web::PrintOverrideInput invalid_elephant_layers;
    invalid_elephant_layers.elefant_foot_compensation_layers = "0";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_elephant_layers).ok);
    orca::web::PrintOverrideInput invalid_flow_ratio;
    invalid_flow_ratio.print_flow_ratio = "0.001";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_flow_ratio).ok);
    orca::web::PrintOverrideInput invalid_pressure_advance;
    invalid_pressure_advance.pressure_advance = "3";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_pressure_advance).ok);
    orca::web::PrintOverrideInput invalid_bridge_density;
    invalid_bridge_density.bridge_density = "5";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_bridge_density).ok);
    orca::web::PrintOverrideInput invalid_wall_sequence;
    invalid_wall_sequence.wall_sequence = "outside-in";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_wall_sequence).ok);
    orca::web::PrintOverrideInput invalid_infill_smoothing;
    invalid_infill_smoothing.sparse_infill_smooth_factor = "101%";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_infill_smoothing).ok);
    orca::web::PrintOverrideInput invalid_resolution;
    invalid_resolution.resolution = "-1";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_resolution).ok);
    orca::web::PrintOverrideInput invalid_print_order;
    invalid_print_order.print_order = "arbitrary";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_print_order).ok);
    orca::web::PrintOverrideInput oversized_gcode;
    oversized_gcode.machine_start_gcode = std::string(16 * 1024 + 1, 'G');
    CHECK_FALSE(orca::web::parse_print_overrides(oversized_gcode).ok);
    orca::web::PrintOverrideInput invalid_nozzle;
    invalid_nozzle.nozzle_diameter = "0.4,wide";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_nozzle).ok);
    orca::web::PrintOverrideInput invalid_printable_height;
    invalid_printable_height.printable_height = "0";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_printable_height).ok);
    orca::web::PrintOverrideInput invalid_z_offset;
    invalid_z_offset.z_offset = "1001";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_z_offset).ok);
    orca::web::PrintOverrideInput invalid_gcode_flavor;
    invalid_gcode_flavor.gcode_flavor = "unknown";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_gcode_flavor).ok);
    orca::web::PrintOverrideInput too_many_machine_limits;
    too_many_machine_limits.machine_max_speed_x = "500,300,100";
    CHECK_FALSE(orca::web::parse_print_overrides(too_many_machine_limits).ok);
    orca::web::PrintOverrideInput invalid_machine_acceleration;
    invalid_machine_acceleration.machine_max_acceleration_y = "-1";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_machine_acceleration).ok);
}

TEST_CASE("Override set files round-trip validated settings and profile context", "[WebGUI]")
{
    orca::web::ProfileSelection selection;
    selection.vendor = "Custom";
    selection.printer = "Fixture Printer";
    selection.process = "Fine process";
    selection.filament = "Fixture filament";
    selection.overrides["wall_loops"] = "4";
    selection.overrides["enable_overhang_speed"] = "true";
    selection.overrides["small_perimeter_speed"] = "80%";
    selection.overrides["accel_to_decel_factor"] = "50%";
    selection.overrides["gcode_flavor"] = "klipper";
    selection.overrides["machine_max_speed_x"] = "500,300";
    selection.overrides["machine_start_gcode"] = "G90\nG28";

    const std::string original_name = "Draft = 1\nnight";
    const std::string serialized    = orca::web::serialize_override_set(original_name, selection);
    REQUIRE_FALSE(serialized.empty());
    CHECK(serialized.find("Draft = 1\\nnight") != std::string::npos);
    CHECK(serialized.find("wall_loops=4") != std::string::npos);
    CHECK(serialized.find("enable_overhang_speed=1") != std::string::npos);
    CHECK(serialized.find("gcode_flavor=klipper") != std::string::npos);
    CHECK(serialized.find("machine_max_speed_x=500,300") != std::string::npos);

    const auto parsed = orca::web::parse_override_set_file(serialized);
    INFO(parsed.error);
    REQUIRE(parsed.ok);
    CHECK(parsed.value.name == original_name);
    CHECK(parsed.value.printer == "Fixture Printer");
    CHECK(parsed.value.process == "Fine process");
    CHECK(parsed.value.filament == "Fixture filament");
    CHECK(parsed.value.overrides.at("wall_loops") == "4");
    CHECK(parsed.value.overrides.at("enable_overhang_speed") == "1");
    CHECK(parsed.value.overrides.at("small_perimeter_speed") == "80%");
    CHECK(parsed.value.overrides.at("accel_to_decel_factor") == "50");
    CHECK(parsed.value.overrides.at("gcode_flavor") == "klipper");
    CHECK(parsed.value.overrides.at("machine_max_speed_x") == "500,300");
    CHECK(parsed.value.overrides.at("machine_start_gcode") == "G90\nG28");

    const std::string header = "# OrcaSlicer Web override set v1\n";
    const auto spaced = orca::web::parse_override_set_file(header + "wall_loops = 3\n");
    REQUIRE(spaced.ok);
    const auto spaced_loops = spaced.value.overrides.find("wall_loops");
    REQUIRE(spaced_loops != spaced.value.overrides.end());
    CHECK(spaced_loops->second == "3");
    CHECK_FALSE(orca::web::parse_override_set_file(header + "unknown_setting=1\n").ok);
    CHECK_FALSE(orca::web::parse_override_set_file(header + "wall_loops=2\nwall_loops=3\n").ok);
    CHECK_FALSE(orca::web::parse_override_set_file(header + "wall_loops=many\n").ok);

    std::vector<std::string> unrecognized_keys;
    for (const char* key : orca::web::supported_print_override_keys) {
        const std::string probe = std::string(key).find("gcode") != std::string::npos
                                      ? std::string(16 * 1024 + 1, 'G')
                                      : "invalid";
        const auto validated = orca::web::parse_print_overrides(orca::web::PrintOverrides{{key, probe}});
        if (validated.ok || validated.error.find("Unknown print override:") == 0)
            unrecognized_keys.emplace_back(key);
    }
    CHECK(unrecognized_keys.empty());

    for (const char* key : orca::web::supported_filament_override_keys) {
        CHECK(orca::web::is_filament_slot_override_key(key));
        CHECK(std::find(std::begin(orca::web::supported_print_override_keys),
                        std::end(orca::web::supported_print_override_keys), key) !=
              std::end(orca::web::supported_print_override_keys));
        const auto validated = orca::web::parse_print_overrides(orca::web::PrintOverrides{{key, "1"}});
        INFO(key << ": " << validated.error);
        CHECK(validated.ok);
    }
}

TEST_CASE("Browser profile state persists overrides and named setting sets", "[WebGUI]")
{
    orca::web::ProfileSelection selection;
    selection.vendor = "Custom";
    selection.printer = "Fixture Printer";
    selection.process = "Fine process";
    selection.filament = "Fixture filament";
    selection.additional_filaments = {"Second filament"};
    selection.filament_map = {1, 2};
    selection.overrides["wall_loops"] = "4";
    selection.overrides["enable_support"] = "1";
    selection.overrides["machine_max_speed_x"] = "500,300";
    selection.native_overrides["fuzzy_skin_thickness"] = "0.35";
    selection.native_overrides["tree_support_wall_count"] = "2";
    selection.filament_overrides.resize(2);
    selection.filament_overrides[0]["nozzle_temperature"] = "210";
    selection.filament_overrides[1]["filament_flow_ratio"] = "1.05";

    orca::web::SavedOverrideSet draft{"Draft\nset", {{"layer_height", "0.24"}},
                                      {{"top_surface_expansion", "0.15"}}};
    orca::web::SavedOverrideSet empty{"Empty", {}, {}};
    const std::vector<orca::web::SavedOverrideSet> sets{draft, empty};
    const std::string serialized = orca::web::serialize_profile_state(selection, sets);
    REQUIRE_FALSE(serialized.empty());
    CHECK(serialized.substr(0, 4) == "OWP3");
    CHECK(serialized.size() <= orca::web::max_profile_state_bytes);

    orca::web::ProfileSelection restored;
    std::vector<orca::web::SavedOverrideSet> restored_sets;
    std::string error;
    const bool parsed_state = orca::web::parse_profile_state(serialized, restored, restored_sets, error);
    INFO(error);
    REQUIRE(parsed_state);
    CHECK(restored.overrides == selection.overrides);
    CHECK(restored.native_overrides == selection.native_overrides);
    CHECK(restored.filament_overrides == selection.filament_overrides);
    REQUIRE(restored_sets.size() == 2);
    CHECK(restored_sets[0].name == "Draft\nset");
    CHECK(restored_sets[0].overrides.at("layer_height") == "0.24");
    CHECK(restored_sets[0].native_overrides.at("top_surface_expansion") == "0.15");
    CHECK(restored_sets[1].name == "Empty");
    CHECK(restored_sets[1].overrides.empty());
    CHECK(restored_sets[1].native_overrides.empty());

    const std::vector<std::string> cookie_chunks = orca::web::serialize_profile_state_cookies(selection, sets);
    REQUIRE(cookie_chunks.size() == 1);
    orca::web::ProfileSelection cookie_restored;
    std::vector<orca::web::SavedOverrideSet> cookie_sets;
    REQUIRE(orca::web::parse_profile_state_cookies(cookie_chunks, cookie_restored, cookie_sets, error));
    CHECK(cookie_restored.overrides == selection.overrides);
    CHECK(cookie_restored.native_overrides == selection.native_overrides);
    CHECK(cookie_restored.filament_overrides == selection.filament_overrides);
    CHECK(cookie_sets.size() == 2);
    CHECK(cookie_sets[0].native_overrides == draft.native_overrides);

    orca::web::ProfileSelection chunked_selection = selection;
    chunked_selection.overrides["machine_start_gcode"] = std::string(4000, 'G');
    chunked_selection.native_overrides["filename_format"] = std::string(4000, 'F');
    const std::vector<std::string> split_chunks =
        orca::web::serialize_profile_state_cookies(chunked_selection, {});
    REQUIRE(split_chunks.size() >= 2);
    REQUIRE(orca::web::parse_profile_state_cookies(split_chunks, cookie_restored, cookie_sets, error));
    CHECK(cookie_restored.overrides == chunked_selection.overrides);
    CHECK(cookie_restored.native_overrides == chunked_selection.native_overrides);
    CHECK(cookie_restored.filament_overrides == chunked_selection.filament_overrides);
    CHECK(cookie_sets.empty());
    std::vector<std::string> bad_chunks{"bad%"};
    CHECK_FALSE(orca::web::parse_profile_state_cookies(bad_chunks, cookie_restored, cookie_sets, error));

    CHECK_FALSE(orca::web::parse_profile_state("", restored, restored_sets, error));
    CHECK_FALSE(error.empty());
    std::string trailing = serialized;
    trailing.push_back('x');
    CHECK_FALSE(orca::web::parse_profile_state(trailing, restored, restored_sets, error));
    const std::string oversized(orca::web::max_profile_state_bytes + 1, 'x');
    CHECK_FALSE(orca::web::parse_profile_state(oversized, restored, restored_sets, error));
    CHECK_FALSE(orca::web::parse_profile_state(serialized.substr(0, serialized.size() - 1), restored,
                                               restored_sets, error));

    const std::string empty_state = orca::web::serialize_profile_state({}, {});
    REQUIRE_FALSE(empty_state.empty());
    REQUIRE(orca::web::parse_profile_state(empty_state, restored, restored_sets, error));
    CHECK(restored.overrides.empty());
    CHECK(restored.native_overrides.empty());
    CHECK(restored.filament_overrides.empty());
    CHECK(restored_sets.empty());

    orca::web::ProfileSelection mismatched = selection;
    mismatched.filament_overrides.resize(1);
    CHECK(orca::web::serialize_profile_state(mismatched, {}).empty());

    std::string invalid_slot_key("OWP3");
    append_u32_le(invalid_slot_key, 0);
    append_u32_le(invalid_slot_key, 0);
    append_u32_le(invalid_slot_key, 0);
    append_u32_le(invalid_slot_key, 1);
    append_u32_le(invalid_slot_key, 1);
    append_block_le(invalid_slot_key, "layer_height");
    append_block_le(invalid_slot_key, "0.2");
    CHECK_FALSE(orca::web::parse_profile_state(invalid_slot_key, restored, restored_sets, error));
}

TEST_CASE("Legacy profile state remains readable without native overrides", "[WebGUI]")
{
    std::string state("OWP1");
    append_u32_le(state, 1);
    append_block_le(state, "layer_height");
    append_block_le(state, "0.24");
    append_u32_le(state, 0);
    REQUIRE(state.size() < orca::web::max_profile_state_bytes);

    orca::web::ProfileSelection restored;
    restored.native_overrides["stale_native_setting"] = "1";
    std::vector<orca::web::SavedOverrideSet> sets;
    std::string error;
    REQUIRE(orca::web::parse_profile_state(state, restored, sets, error));
    CHECK(restored.overrides.at("layer_height") == "0.24");
    CHECK(restored.native_overrides.empty());
    CHECK(restored.filament_overrides.empty());
    CHECK(sets.empty());

    orca::web::ProfileSelection selection;
    selection.native_overrides["fuzzy_skin_thickness"] = "0.25";
    const std::string current = orca::web::serialize_profile_state(selection, {});
    REQUIRE(current.substr(0, 4) == "OWP3");
    REQUIRE(orca::web::parse_profile_state(current, restored, sets, error));
    CHECK(restored.native_overrides == selection.native_overrides);

    std::string legacy_v2("OWP2");
    append_u32_le(legacy_v2, 0);
    append_u32_le(legacy_v2, 0);
    append_u32_le(legacy_v2, 1);
    append_block_le(legacy_v2, "fuzzy_skin_thickness");
    append_block_le(legacy_v2, "0.3");
    REQUIRE(orca::web::parse_profile_state(legacy_v2, restored, sets, error));
    CHECK(restored.native_overrides.at("fuzzy_skin_thickness") == "0.3");
    CHECK(restored.filament_overrides.empty());
}

TEST_CASE("Profile state rejects malformed native override maps", "[WebGUI]")
{
    auto state_with_map = [](const std::string& entries) {
        std::string state("OWP2");
        append_u32_le(state, 0);
        append_u32_le(state, 0);
        state += entries;
        return state;
    };

    std::string invalid_key;
    append_u32_le(invalid_key, 1);
    append_block_le(invalid_key, "Bad-Key");
    append_block_le(invalid_key, "1");

    std::string repeated;
    append_u32_le(repeated, 2);
    append_block_le(repeated, "fuzzy_skin_thickness");
    append_block_le(repeated, "0.2");
    append_block_le(repeated, "fuzzy_skin_thickness");
    append_block_le(repeated, "0.3");

    std::string embedded_nul;
    append_u32_le(embedded_nul, 1);
    append_block_le(embedded_nul, "fuzzy_skin_thickness");
    append_block_le(embedded_nul, std::string("0.2\0x", 5));

    orca::web::ProfileSelection restored;
    std::vector<orca::web::SavedOverrideSet> sets;
    std::string error;
    CHECK_FALSE(orca::web::parse_profile_state(state_with_map(invalid_key), restored, sets, error));
    CHECK_FALSE(orca::web::parse_profile_state(state_with_map(repeated), restored, sets, error));
    CHECK_FALSE(orca::web::parse_profile_state(state_with_map(embedded_nul), restored, sets, error));

    std::string truncated;
    append_u32_le(truncated, 1);
    append_block_le(truncated, "fuzzy_skin_thickness");
    append_u32_le(truncated, 5);
    truncated += "0.2";
    CHECK_FALSE(orca::web::parse_profile_state(state_with_map(truncated), restored, sets, error));
}

TEST_CASE("Moonraker endpoints are restricted to normalized HTTP addresses", "[WebGUI]")
{
    const auto valid = orca::web::normalize_moonraker_endpoint(" http://printer.local:7125/// ");
    REQUIRE(valid.valid);
    CHECK(valid.endpoint == "http://printer.local:7125");

    const auto secure = orca::web::normalize_moonraker_endpoint("https://prints.example/api/");
    REQUIRE(secure.valid);
    CHECK(secure.endpoint == "https://prints.example/api");

    CHECK_FALSE(orca::web::normalize_moonraker_endpoint("printer.local:7125").valid);
    CHECK_FALSE(orca::web::normalize_moonraker_endpoint("javascript:alert(1)").valid);
    CHECK_FALSE(orca::web::normalize_moonraker_endpoint("http://user:pass@printer").valid);
    const auto octoprint = orca::web::normalize_octoprint_endpoint(" https://octoprint.local/// ");
    REQUIRE(octoprint.valid);
    CHECK(octoprint.endpoint == "https://octoprint.local");
    const auto invalid_octoprint = orca::web::normalize_octoprint_endpoint("octoprint.local");
    CHECK_FALSE(invalid_octoprint.valid);
    CHECK(invalid_octoprint.error.find("OctoPrint") != std::string::npos);
    CHECK(std::string(orca::web::printer_host_name(orca::web::PrinterHostType::prusalink)) == "PrusaLink");
    CHECK(std::string(orca::web::printer_host_name(orca::web::PrinterHostType::duet)) == "Duet");
    CHECK(std::string(orca::web::printer_host_name(orca::web::PrinterHostType::astrobox)) == "AstroBox");
    CHECK(std::string(orca::web::printer_host_name(orca::web::PrinterHostType::esp3d)) == "ESP3D");
    CHECK(std::string(orca::web::printer_host_name(orca::web::PrinterHostType::flashair)) == "FlashAir");
    CHECK(std::string(orca::web::printer_host_name(orca::web::PrinterHostType::flashforge)) == "Flashforge");
    const auto prusa = orca::web::normalize_printer_endpoint("https://prusa.example/api/",
                                                             orca::web::PrinterHostType::prusaconnect);
    REQUIRE(prusa.valid);
    CHECK(prusa.endpoint == "https://prusa.example/api");
    const auto esp3d = orca::web::normalize_printer_endpoint("http://esp3d.local:80/",
                                                             orca::web::PrinterHostType::esp3d);
    REQUIRE(esp3d.valid);
    CHECK(esp3d.endpoint == "http://esp3d.local:80");
    CHECK_FALSE(orca::web::normalize_printer_endpoint("https://esp3d.local",
                                                      orca::web::PrinterHostType::esp3d)
                    .valid);
    const auto flashforge = orca::web::normalize_printer_endpoint(
        "http://flashforge.local/", orca::web::PrinterHostType::flashforge);
    REQUIRE(flashforge.valid);
    CHECK(flashforge.endpoint == "http://flashforge.local");
    CHECK_FALSE(orca::web::normalize_printer_endpoint(
                    "https://flashforge.local", orca::web::PrinterHostType::flashforge)
                    .valid);
    CHECK_FALSE(orca::web::printer_host_starts_print(orca::web::PrinterHostType::flashair));
    CHECK(orca::web::printer_host_starts_print(orca::web::PrinterHostType::duet));
    CHECK(orca::web::printer_host_starts_print(orca::web::PrinterHostType::astrobox));
    CHECK(orca::web::printer_host_starts_print(orca::web::PrinterHostType::esp3d));
    CHECK(orca::web::printer_host_starts_print(orca::web::PrinterHostType::flashforge));
    for (orca::web::PrinterHostType host : {orca::web::PrinterHostType::moonraker,
                                            orca::web::PrinterHostType::octoprint,
                                            orca::web::PrinterHostType::prusalink,
                                            orca::web::PrinterHostType::prusaconnect,
                                            orca::web::PrinterHostType::duet,
                                            orca::web::PrinterHostType::astrobox,
                                            orca::web::PrinterHostType::esp3d,
                                            orca::web::PrinterHostType::flashair,
                                            orca::web::PrinterHostType::flashforge}) {
        orca::web::PrinterHostType restored = orca::web::PrinterHostType::moonraker;
        CHECK(orca::web::parse_printer_host_cookie(orca::web::printer_host_cookie_value(host), restored));
        CHECK(restored == host);
    }
    orca::web::PrinterHostType rejected = orca::web::PrinterHostType::moonraker;
    CHECK_FALSE(orca::web::parse_printer_host_cookie("unknown", rejected));
    CHECK(orca::web::resolve_endpoint_url("http://printer:7125", "/webcam/?action=snapshot") ==
          "http://printer:7125/webcam/?action=snapshot");
    CHECK(orca::web::resolve_endpoint_url("https://prints.example/api", "/camera/snapshot") ==
          "https://prints.example/camera/snapshot");
    CHECK(orca::web::resolve_endpoint_url("http://printer:7125", "webcam/snapshot") ==
          "http://printer:7125/webcam/snapshot");

    orca::web::PrinterConnectionSettings settings;
    orca::web::PrinterConnection connection;
    connection.status_auto_refresh = false;
    connection.status_refresh_seconds = 12;
    connection.webcam_auto_refresh = true;
    connection.webcam_refresh_seconds = 7;
    settings.set(connection);
    CHECK_FALSE(settings.snapshot().status_auto_refresh);
    CHECK(settings.snapshot().status_refresh_seconds == 12);
    CHECK(settings.snapshot().webcam_auto_refresh);
    CHECK(settings.snapshot().webcam_refresh_seconds == 7);
}

TEST_CASE("Web preferences retain the selected color theme", "[WebGUI]")
{
    orca::web::WebPreferenceSettings preferences;
    CHECK(preferences.snapshot().color_theme == orca::web::ColorTheme::system);
    CHECK_FALSE(preferences.snapshot().reduce_motion);
    CHECK(preferences.snapshot().show_viewport_help);
    preferences.set({orca::web::ColorTheme::light, true, false});
    CHECK(preferences.snapshot().color_theme == orca::web::ColorTheme::light);
    CHECK(preferences.snapshot().reduce_motion);
    CHECK_FALSE(preferences.snapshot().show_viewport_help);
    preferences.set({orca::web::ColorTheme::dark, false, true});
    CHECK(preferences.snapshot().color_theme == orca::web::ColorTheme::dark);
}

TEST_CASE("Web shortcuts map native frame and model commands without conflicts", "[WebGUI]")
{
    using orca::web::ShortcutAction;

    CHECK(orca::web::match_web_shortcut("Ctrl+N") == ShortcutAction::new_project);
    CHECK(orca::web::match_web_shortcut("Ctrl+O") == ShortcutAction::open_project);
    CHECK(orca::web::match_web_shortcut("Ctrl+I") == ShortcutAction::import_model);
    CHECK(orca::web::match_web_shortcut("Ctrl+S") == ShortcutAction::save_project);
    CHECK(orca::web::match_web_shortcut("Ctrl+Shift+S") == ShortcutAction::save_project_as);
    CHECK(orca::web::match_web_shortcut("Ctrl+R") == ShortcutAction::slice_plate);
    CHECK(orca::web::match_web_shortcut("Ctrl+Tab") == ShortcutAction::next_workspace);
    CHECK(orca::web::match_web_shortcut("Ctrl+Shift+Tab") == ShortcutAction::previous_workspace);
    CHECK(orca::web::match_web_shortcut("Ctrl+0") == ShortcutAction::camera_default);
    CHECK(orca::web::match_web_shortcut("Ctrl+1") == ShortcutAction::camera_top);
    CHECK(orca::web::match_web_shortcut("Ctrl+2") == ShortcutAction::camera_bottom);
    CHECK(orca::web::match_web_shortcut("Ctrl+3") == ShortcutAction::camera_front);
    CHECK(orca::web::match_web_shortcut("Ctrl+4") == ShortcutAction::camera_rear);
    CHECK(orca::web::match_web_shortcut("Ctrl+5") == ShortcutAction::camera_left);
    CHECK(orca::web::match_web_shortcut("Ctrl+6") == ShortcutAction::camera_right);
    CHECK(orca::web::match_web_shortcut("Ctrl+7") == ShortcutAction::camera_plate);
    CHECK(orca::web::match_web_shortcut("Ctrl+A") == ShortcutAction::select_all_models);
    CHECK(orca::web::match_web_shortcut("Ctrl+Z") == ShortcutAction::undo_models);
    CHECK(orca::web::match_web_shortcut("Ctrl+K") == ShortcutAction::duplicate_selected_models);
    CHECK(orca::web::match_web_shortcut("Ctrl+X") == ShortcutAction::cut_selected_models);
    CHECK(orca::web::match_web_shortcut("Ctrl+C") == ShortcutAction::copy_selected_models);
    CHECK(orca::web::match_web_shortcut("Ctrl+V") == ShortcutAction::paste_models);
    CHECK(orca::web::match_web_shortcut("ArrowLeft") == ShortcutAction::move_selection_left);
    CHECK(orca::web::match_web_shortcut("ArrowRight") == ShortcutAction::move_selection_right);
    CHECK(orca::web::match_web_shortcut("ArrowUp") == ShortcutAction::move_selection_up);
    CHECK(orca::web::match_web_shortcut("ArrowDown") == ShortcutAction::move_selection_down);
    CHECK(orca::web::match_web_shortcut("PageUp") == ShortcutAction::rotate_selection_left);
    CHECK(orca::web::match_web_shortcut("PageDown") == ShortcutAction::rotate_selection_right);
    CHECK(orca::web::match_web_shortcut("Delete") == ShortcutAction::delete_selected_models);
    CHECK(orca::web::match_web_shortcut("Shift+?") == ShortcutAction::show_shortcuts);
#ifdef __APPLE__
    CHECK(orca::web::match_web_shortcut("Ctrl+,") == ShortcutAction::preferences);
#else
    CHECK(orca::web::match_web_shortcut("Ctrl+P") == ShortcutAction::preferences);
#endif
    CHECK_FALSE(orca::web::match_web_shortcut("Ctrl+Alt+Unknown").has_value());

    const auto& shortcuts = orca::web::web_shortcuts();
    for (std::size_t left = 0; left < shortcuts.size(); ++left) {
        CHECK_FALSE(shortcuts[left].label.empty());
        CHECK_FALSE(shortcuts[left].chord.empty());
        for (std::size_t right = left + 1; right < shortcuts.size(); ++right)
            CHECK(shortcuts[left].chord != shortcuts[right].chord);
    }

    const auto repeatable = orca::web::repeatable_shortcut_chords();
    CHECK(std::find(repeatable.begin(), repeatable.end(), "Ctrl+Z") != repeatable.end());
    CHECK(std::find(repeatable.begin(), repeatable.end(), "Ctrl+Y") != repeatable.end());
    CHECK(std::find(repeatable.begin(), repeatable.end(), "ArrowRight") != repeatable.end());
    CHECK(std::find(repeatable.begin(), repeatable.end(), "PageUp") != repeatable.end());
    CHECK(std::find(repeatable.begin(), repeatable.end(), "A") == repeatable.end());
    const std::string help = orca::web::shortcut_help_html();
    CHECK(help.find("Ctrl+N") != std::string::npos);
    CHECK(help.find("Delete selected models") != std::string::npos);
}

TEST_CASE("Localization catalogs normalize browser language codes", "[WebGUI]")
{
    const auto languages = orca::web::available_ui_languages();
    REQUIRE_FALSE(languages.empty());
    CHECK(languages.front().code == "en");
    CHECK(orca::web::normalize_ui_language("EN-us") == "en");
    CHECK(orca::web::normalize_ui_language("not-a-language") == "en");
    if (std::none_of(languages.begin(), languages.end(), [](const orca::web::UiLanguage& language) {
            return language.code == "fr";
        }))
        return;
    CHECK(orca::web::normalize_ui_language("fr-FR") == "fr");
    CHECK(orca::web::normalize_ui_language("pt-br") == "pt_BR");
    CHECK(orca::web::normalize_ui_language("zh-HK") == "zh_CN");
    CHECK(orca::web::ui_language_label("fr") == "Français");
    CHECK(std::filesystem::is_regular_file(orca::web::ui_language_po_path("fr")));
    CHECK(orca::web::ui_language_po_path("en").empty());
}

TEST_CASE("Cookie components preserve preset names and reject malformed escapes", "[WebGUI]")
{
    const std::string original = "Custom / Printer: PLA (\xE6\xA0\x87\xE5\x87\x86)";
    const std::string encoded = orca::web::encode_cookie_component(original);
    CHECK(encoded.find('/') == std::string::npos);
    CHECK(encoded.find(' ') == std::string::npos);
    std::string decoded;
    REQUIRE(orca::web::decode_cookie_component(encoded, decoded));
    CHECK(decoded == original);
    CHECK_FALSE(orca::web::decode_cookie_component("bad%", decoded));
    CHECK_FALSE(orca::web::decode_cookie_component("bad%2G", decoded));
}

TEST_CASE("Named model camera views orbit around the model and build plate", "[WebGUI]")
{
    const double center[3]{0.0, 0.0, 0.0};
    const double bed_center[2]{100.0, 50.0};
    auto pose = orca::web::model_camera_pose(orca::web::ModelCameraView::default_view, center, 2.0,
                                              bed_center, true);
    CHECK_THAT(pose.eye.x, Catch::Matchers::WithinAbs(4.0, 1e-9));
    CHECK_THAT(pose.eye.y, Catch::Matchers::WithinAbs(-5.2, 1e-9));
    CHECK_THAT(pose.eye.z, Catch::Matchers::WithinAbs(3.5, 1e-9));
    CHECK_THAT(pose.up.z, Catch::Matchers::WithinAbs(1.0, 1e-9));

    pose = orca::web::model_camera_pose(orca::web::ModelCameraView::top, center, 2.0, bed_center, true);
    CHECK_THAT(pose.eye.z, Catch::Matchers::WithinAbs(6.0, 1e-9));
    CHECK_THAT(pose.up.y, Catch::Matchers::WithinAbs(1.0, 1e-9));
    CHECK_THAT(pose.up.z, Catch::Matchers::WithinAbs(0.0, 1e-9));
    pose = orca::web::model_camera_pose(orca::web::ModelCameraView::bottom, center, 2.0, bed_center, true);
    CHECK_THAT(pose.eye.z, Catch::Matchers::WithinAbs(-6.0, 1e-9));
    pose = orca::web::model_camera_pose(orca::web::ModelCameraView::front, center, 2.0, bed_center, true);
    CHECK_THAT(pose.eye.y, Catch::Matchers::WithinAbs(-6.0, 1e-9));
    pose = orca::web::model_camera_pose(orca::web::ModelCameraView::rear, center, 2.0, bed_center, true);
    CHECK_THAT(pose.eye.y, Catch::Matchers::WithinAbs(6.0, 1e-9));
    pose = orca::web::model_camera_pose(orca::web::ModelCameraView::left, center, 2.0, bed_center, true);
    CHECK_THAT(pose.eye.x, Catch::Matchers::WithinAbs(-6.0, 1e-9));
    pose = orca::web::model_camera_pose(orca::web::ModelCameraView::right, center, 2.0, bed_center, true);
    CHECK_THAT(pose.eye.x, Catch::Matchers::WithinAbs(6.0, 1e-9));

    pose = orca::web::model_camera_pose(orca::web::ModelCameraView::plate, center, 2.0, bed_center, true);
    CHECK_THAT(pose.target.x, Catch::Matchers::WithinAbs(100.0, 1e-9));
    CHECK_THAT(pose.target.y, Catch::Matchers::WithinAbs(50.0, 1e-9));
    CHECK_THAT(pose.target.z, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(pose.eye.x, Catch::Matchers::WithinAbs(104.0, 1e-9));
    CHECK_THAT(pose.eye.y, Catch::Matchers::WithinAbs(44.8, 1e-9));
}

TEST_CASE("Model picking casts a camera ray through preview triangles", "[WebGUI]")
{
    orca::web::ModelPreviewData data;
    append_pick_square(data, 0.0f);
    data.model_ranges.push_back({41, 0, 6});
    data.triangle_sources.push_back({41, 2, 3, 1, 7});
    data.triangle_sources.push_back({41, 2, 3, 1, 8});

    const PickMatrix projection = pick_perspective(60.0, 1.0, 0.1, 100.0);
    const PickMatrix top = pick_look_at({0.0, 0.0, 5.0}, {0.0, 0.0, 0.0}, {0.0, 1.0, 0.0});
    const auto front_hit = orca::web::pick_model(data, top, projection, 101.0, 101.0, 50.0, 50.0);
    REQUIRE(front_hit.has_value());
    CHECK(front_hit->model_id == 41);
    CHECK(front_hit->distance > 0.0);
    CHECK_THAT(front_hit->position[2], Catch::Matchers::WithinAbs(0.0, 1e-6));
    CHECK_THAT(front_hit->normal[2], Catch::Matchers::WithinAbs(1.0, 1e-6));
    CHECK(front_hit->object_index == 2);
    CHECK(front_hit->part_index == 3);
    CHECK(front_hit->instance_index == 1);
    CHECK((front_hit->triangle_index == 7 || front_hit->triangle_index == 8));
    CHECK_FALSE(orca::web::pick_model(data, top, projection, 101.0, 101.0, 0.0, 0.0).has_value());

    const PickMatrix side = pick_look_at({5.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 1.0, 0.0});
    CHECK_FALSE(orca::web::pick_model(data, side, projection, 101.0, 101.0, 50.0, 50.0).has_value());
    CHECK_FALSE(orca::web::pick_model(data, top, projection, 101.0, 101.0, -1.0, 50.0).has_value());
}

TEST_CASE("Model picking chooses the nearest model and prioritizes modifier overlays", "[WebGUI]")
{
    orca::web::ModelPreviewData data;
    append_pick_square(data, 0.0f);
    append_pick_square(data, 1.0f);
    data.model_ranges.push_back({10, 0, 6, {-1.0f, -1.0f, 0.0f}, {1.0f, 1.0f, 0.0f}});
    data.model_ranges.push_back({20, 6, 6, {-1.0f, -1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}});

    const PickMatrix projection = pick_perspective(60.0, 1.0, 0.1, 100.0);
    const PickMatrix camera = pick_look_at({0.0, 0.0, 5.0}, {0.0, 0.0, 0.0}, {0.0, 1.0, 0.0});
    const auto nearest = orca::web::pick_model(data, camera, projection, 101.0, 101.0, 50.0, 50.0);
    REQUIRE(nearest.has_value());
    CHECK(nearest->model_id == 20);
    CHECK(nearest->modifier_kind == 0);

    append_pick_square(data, -1.0f);
    data.modifier_ranges.push_back({12, 6, 3, 20, 4, 2, 1});
    const auto modifier = orca::web::pick_model(data, camera, projection, 101.0, 101.0, 50.0, 50.0);
    REQUIRE(modifier.has_value());
    CHECK(modifier->model_id == 20);
    CHECK(modifier->object_index == 4);
    CHECK(modifier->part_index == 2);
    CHECK(modifier->instance_index == 1);
    CHECK(modifier->modifier_kind == 3);

    const auto first_center = orca::web::model_selection_center(data, {10});
    REQUIRE(first_center.has_value());
    CHECK_THAT((*first_center)[0], Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT((*first_center)[1], Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT((*first_center)[2], Catch::Matchers::WithinAbs(0.0, 1e-9));
    const auto pair_center = orca::web::model_selection_center(data, {10, 20});
    REQUIRE(pair_center.has_value());
    CHECK_THAT((*pair_center)[2], Catch::Matchers::WithinAbs(0.5, 1e-9));
    CHECK_FALSE(orca::web::model_selection_center(data, {999}).has_value());
}

TEST_CASE("Model transforms are validated and retained by the session", "[WebGUI]")
{
    const auto parsed = orca::web::parse_model_transform({"20", "-5", "0.2", "90", "1.5", "30", "-15"});
    REQUIRE(parsed.ok);
    CHECK(parsed.transform.x_mm == 20.0);
    CHECK(parsed.transform.rotation_z_degrees == 90.0);
    CHECK(parsed.transform.rotation_x_degrees == 30.0);
    CHECK(parsed.transform.rotation_y_degrees == -15.0);
    CHECK(parsed.transform.scale == 1.5);
    const auto on_bed = orca::web::with_model_bottom_on_bed(parsed.transform, -3.0);
    CHECK(on_bed.z_mm == 3.2);
    const auto centered = orca::web::with_model_centered_on_bed(parsed.transform, 10.0, 20.0, 0.0, 4.0,
                                                                100.0, 50.0);
    CHECK(centered.x_mm == 105.0);
    CHECK(centered.y_mm == 43.0);
    const auto fitted = orca::web::with_model_fitted_on_bed(parsed.transform, 10.0, 20.0, 0.0, 4.0, 1.0, 0.0,
                                                             100.0, 0.0, 100.0);
    REQUIRE(fitted.has_value());
    CHECK(std::abs(fitted->scale - 15.0) < 1e-9);
    CHECK(std::abs(fitted->x_mm - 100.0) < 1e-9);
    CHECK(std::abs(fitted->y_mm + 20.0) < 1e-9);
    CHECK(std::abs(fitted->z_mm + 8.0) < 1e-9);
    const auto rotated = orca::web::with_model_rotated_z(parsed.transform, 90.0);
    CHECK(std::abs(rotated.rotation_z_degrees - 180.0) < 1e-9);
    const auto wrapped = orca::web::with_model_rotated_z(parsed.transform, 300.0);
    CHECK(std::abs(wrapped.rotation_z_degrees - 30.0) < 1e-9);
    orca::web::ModelTransform left;
    left.x_mm = -2.0;
    const auto group_rotated = orca::web::with_model_rotated_about_z(left, 90.0, {0.0, 0.0, 1.0});
    CHECK_THAT(group_rotated.x_mm, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(group_rotated.y_mm, Catch::Matchers::WithinAbs(-2.0, 1e-9));
    CHECK_THAT(group_rotated.rotation_z_degrees, Catch::Matchers::WithinAbs(90.0, 1e-9));
    const auto group_scaled = orca::web::with_model_scaled_about(left, 2.0, {0.0, 0.0, 1.0});
    CHECK_THAT(group_scaled.x_mm, Catch::Matchers::WithinAbs(-4.0, 1e-9));
    CHECK_THAT(group_scaled.z_mm, Catch::Matchers::WithinAbs(-1.0, 1e-9));
    CHECK_THAT(group_scaled.scale, Catch::Matchers::WithinAbs(2.0, 1e-9));
    const auto mirrored = orca::web::parse_model_transform(
        {"0", "0", "0", "0", "1", "0", "0", "true", "false", "true"});
    REQUIRE(mirrored.ok);
    CHECK(mirrored.transform.mirror_x);
    CHECK_FALSE(mirrored.transform.mirror_y);
    CHECK(mirrored.transform.mirror_z);

    const auto parsed_delta = orca::web::parse_model_transform_delta(
        {"10", "-2", "1", "30", "-15", "90", "1.5", "true", "false", "true"});
    REQUIRE(parsed_delta.ok);
    const auto transformed = orca::web::with_model_transform_delta(parsed.transform, parsed_delta.delta);
    REQUIRE(transformed.has_value());
    CHECK(std::abs(transformed->x_mm - 30.0) < 1e-9);
    CHECK(std::abs(transformed->y_mm + 7.0) < 1e-9);
    CHECK(std::abs(transformed->z_mm - 1.2) < 1e-9);
    CHECK(std::abs(transformed->rotation_x_degrees - 60.0) < 1e-9);
    CHECK(std::abs(transformed->rotation_y_degrees - 330.0) < 1e-9);
    CHECK(std::abs(transformed->rotation_z_degrees - 180.0) < 1e-9);
    CHECK(std::abs(transformed->scale - 2.25) < 1e-9);
    CHECK(transformed->mirror_x);
    CHECK_FALSE(transformed->mirror_y);
    CHECK(transformed->mirror_z);
    auto too_far = parsed.transform;
    too_far.x_mm = 9999.0;
    CHECK_FALSE(orca::web::with_model_transform_delta(too_far, parsed_delta.delta).has_value());
    CHECK_FALSE(orca::web::parse_model_transform_delta(
        {"0", "0", "0", "0", "0", "0", "0", "false", "false", "false"}).ok);
    CHECK_FALSE(orca::web::parse_model_transform_delta(
        {"0", "0", "0", "0", "0", "0", "1", "maybe", "false", "false"}).ok);

    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "part.stl");
    REQUIRE(imported.ok());
    REQUIRE(store.update_transform(imported.model->id, parsed.transform));
    CHECK(store.models().front().transform.x_mm == 20.0);
    const auto duplicate = store.duplicate_model(imported.model->id);
    REQUIRE(duplicate.has_value());
    CHECK(duplicate->transform.x_mm == 20.0);
    CHECK(std::filesystem::exists(duplicate->stored_path));
    auto offset_transform = parsed.transform;
    offset_transform.x_mm += 15.0;
    const auto offset_duplicate = store.duplicate_model(imported.model->id, offset_transform);
    REQUIRE(offset_duplicate.has_value());
    CHECK(offset_duplicate->transform.x_mm == 35.0);
    store.reset_transforms();
    CHECK(store.models().front().transform.is_identity());
    CHECK(store.remove_model(imported.model->id));
    CHECK(std::filesystem::exists(imported.model->stored_path));
    CHECK(store.remove_model(duplicate->id));
    CHECK(store.remove_model(offset_duplicate->id));
    CHECK(store.models().empty());
    store.clear();
    CHECK_FALSE(std::filesystem::exists(imported.model->stored_path));

    CHECK_FALSE(orca::web::parse_model_transform({"", "0", "0", "0", "1"}).ok);
    CHECK_FALSE(orca::web::parse_model_transform({"0", "0", "0", "0", "0"}).ok);
}

TEST_CASE("Face-down orientation maps surface normals to the build plate", "[WebGUI]")
{
    for (const std::array<double, 3>& normal : {std::array<double, 3>{0.0, 0.0, 1.0},
                                                std::array<double, 3>{1.0, 0.0, 0.0},
                                                std::array<double, 3>{0.0, 1.0, 0.0},
                                                std::array<double, 3>{1.0, 2.0, 3.0}}) {
        const auto rotation = orca::web::model_face_down_rotation(normal);
        REQUIRE(rotation.has_value());
        const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
        const auto rotated = orca::web::model_rotated_vector(
            *rotation, {normal[0] / length, normal[1] / length, normal[2] / length});
        CHECK_THAT(rotated[0], Catch::Matchers::WithinAbs(0.0, 1e-9));
        CHECK_THAT(rotated[1], Catch::Matchers::WithinAbs(0.0, 1e-9));
        CHECK_THAT(rotated[2], Catch::Matchers::WithinAbs(-1.0, 1e-9));
    }

    orca::web::ModelTransform oriented;
    oriented.rotation_x_degrees = 25.0;
    oriented.rotation_y_degrees = -40.0;
    oriented.rotation_z_degrees = 70.0;
    const auto original_matrix = orca::web::model_orientation_matrix(oriented);
    const auto angles = orca::web::model_extract_euler_angles(original_matrix);
    REQUIRE(angles.has_value());
    oriented.rotation_x_degrees = (*angles)[0];
    oriented.rotation_y_degrees = (*angles)[1];
    oriented.rotation_z_degrees = (*angles)[2];
    const auto round_trip = orca::web::model_orientation_matrix(oriented);
    for (std::size_t index = 0; index < round_trip.size(); ++index)
        CHECK_THAT(round_trip[index], Catch::Matchers::WithinAbs(original_matrix[index], 1e-9));

    orca::web::ModelTransform identity;
    const auto face_rotation = orca::web::model_face_down_rotation({0.0, 1.0, 0.0});
    REQUIRE(face_rotation.has_value());
    const auto placed = orca::web::with_model_world_rotation(identity, *face_rotation, {0.0, 0.0, 0.0});
    REQUIRE(placed.has_value());
    const auto placed_normal = orca::web::model_rotated_vector(
        orca::web::model_orientation_matrix(*placed), {0.0, 1.0, 0.0});
    CHECK_THAT(placed_normal[0], Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(placed_normal[1], Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(placed_normal[2], Catch::Matchers::WithinAbs(-1.0, 1e-9));
}

TEST_CASE("Auto orientation chooses the shortest model height", "[WebGUI]")
{
    std::vector<float> triangles;
    const auto quad = [&](std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c,
                          std::array<float, 3> d) {
        for (const auto& point : {a, b, c, a, c, d})
            triangles.insert(triangles.end(), {point[0], point[1], point[2]});
    };
    quad({-2, -0.5f, 0}, {2, -0.5f, 0}, {2, -0.5f, 2}, {-2, -0.5f, 2});
    quad({2, 0.5f, 0}, {-2, 0.5f, 0}, {-2, 0.5f, 2}, {2, 0.5f, 2});
    quad({2, -0.5f, 0}, {2, 0.5f, 0}, {2, 0.5f, 2}, {2, -0.5f, 2});
    quad({-2, 0.5f, 0}, {-2, -0.5f, 0}, {-2, -0.5f, 2}, {-2, 0.5f, 2});
    quad({-2, -0.5f, 2}, {2, -0.5f, 2}, {2, 0.5f, 2}, {-2, 0.5f, 2});
    quad({-2, 0.5f, 0}, {2, 0.5f, 0}, {2, -0.5f, 0}, {-2, -0.5f, 0});

    const auto oriented = orca::web::detail::orient_models({orca::web::AutoOrientMesh{77, triangles}});
    REQUIRE(oriented.success);
    REQUIRE(oriented.updates.size() == 1);
    double minimum_z = std::numeric_limits<double>::infinity();
    double maximum_z = std::numeric_limits<double>::lowest();
    for (std::size_t index = 0; index < triangles.size(); index += 3) {
        const auto rotated = orca::web::model_rotated_vector(
            oriented.updates.front().world_rotation,
            {triangles[index], triangles[index + 1], triangles[index + 2]});
        minimum_z = std::min(minimum_z, rotated[2]);
        maximum_z = std::max(maximum_z, rotated[2]);
    }
    CHECK_THAT(maximum_z - minimum_z, Catch::Matchers::WithinAbs(1.0, 1e-3));

    std::vector<float> preview_vertices;
    preview_vertices.reserve(triangles.size() * 2);
    for (std::size_t index = 0; index < triangles.size(); index += 3) {
        preview_vertices.insert(preview_vertices.end(), {triangles[index], triangles[index + 1], triangles[index + 2],
                                                         0.0f, 0.0f, 1.0f});
    }
    const auto face_rotation = orca::web::model_face_down_rotation({0.0, -1.0, 0.0});
    REQUIRE(face_rotation.has_value());
    const auto on_bed = orca::web::with_model_rotation_on_bed(
        orca::web::ModelTransform{}, *face_rotation, {0.0, 0.0, 0.0}, preview_vertices, 0,
        preview_vertices.size() / 6);
    REQUIRE(on_bed.has_value());
    minimum_z = std::numeric_limits<double>::infinity();
    maximum_z = std::numeric_limits<double>::lowest();
    for (std::size_t index = 0; index < triangles.size(); index += 3) {
        const auto rotated = orca::web::model_rotated_vector(
            *face_rotation, {triangles[index], triangles[index + 1], triangles[index + 2]});
        const double z = on_bed->z_mm + rotated[2];
        minimum_z = std::min(minimum_z, z);
        maximum_z = std::max(maximum_z, z);
    }
    CHECK_THAT(minimum_z, Catch::Matchers::WithinAbs(0.0, 1e-9));
    CHECK_THAT(maximum_z - minimum_z, Catch::Matchers::WithinAbs(1.0, 1e-3));
}

TEST_CASE("Uploaded model names can be edited and undone", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "original.stl");
    REQUIRE(imported.ok());
    const auto id = imported.model->id;

    CHECK_FALSE(store.rename_model(id, "   "));
    REQUIRE(store.rename_model(id, "  Front Bracket.STL  "));
    CHECK(store.models().front().client_name == "Front Bracket.STL");
    REQUIRE(store.undo());
    CHECK(store.models().front().client_name == "original.stl");
    REQUIRE(store.redo());
    CHECK(store.models().front().client_name == "Front Bracket.STL");
}

TEST_CASE("Automatic session backups use validated isolated tokens", "[WebGUI]")
{
    TemporaryDirectory temporary;
    orca::web::SessionBackup backups(temporary.path / "backups");
    const std::string first = orca::web::SessionBackup::new_token();
    const std::string second = orca::web::SessionBackup::new_token();
    REQUIRE(orca::web::SessionBackup::valid_token(first));
    REQUIRE(orca::web::SessionBackup::valid_token(second));
    CHECK(first != second);
    CHECK_FALSE(orca::web::SessionBackup::valid_token(""));
    CHECK_FALSE(orca::web::SessionBackup::valid_token("../../outside"));
    CHECK_FALSE(orca::web::SessionBackup::valid_token("0123456789ABCDEF0123456789ABCDEF"));
    CHECK(orca::web::SessionBackup::valid_token(std::string(32, 'a')));

    CHECK(backups.directory(first) == temporary.path / "backups" / first);
    CHECK(backups.archive_path(first) == temporary.path / "backups" / first / "backup.3mf");
    CHECK(backups.working_path(first, 42).filename() == "backup-42.3mf");
    std::filesystem::create_directories(backups.root() / "operator-notes");
    std::string error;
    REQUIRE(backups.prepare(first, error));
    CHECK(std::filesystem::is_directory(backups.directory(first)));
    CHECK(std::filesystem::is_directory(backups.root() / "operator-notes"));
    CHECK_FALSE(backups.exists(first));

    write_file(backups.archive_path(first), "backup archive");
    CHECK(backups.exists(first));
    CHECK(backups.discard(first));
    CHECK_FALSE(std::filesystem::exists(backups.directory(first)));
    CHECK_FALSE(backups.discard("invalid"));
    CHECK_FALSE(backups.prepare("invalid", error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Model objects and parts retain editable native state", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "housing.stl");
    REQUIRE(imported.ok());
    const std::uint64_t id = imported.model->id;

    auto initial = store.models();
    REQUIRE(initial.size() == 1);
    REQUIRE(initial.front().objects.size() == 1);
    CHECK(initial.front().objects.front().name == "housing");
    CHECK_FALSE(initial.front().structure_resolved);

    const std::vector<orca::web::ModelObjectState> detected{
        {"Detected body", 2, true, true,
         {{"Shell", "normal_part", true}, {"Hole", "negative_part", true}}},
        {"Detected insert", 1, true, false, {{"Insert", "normal_part", true}}},
    };
    REQUIRE(store.adopt_model_structure(id, detected));
    initial = store.models();
    REQUIRE(initial.front().objects.size() == 2);
    CHECK(initial.front().structure_resolved);
    CHECK(initial.front().objects[0].name == "housing");
    CHECK(initial.front().objects[0].instance_count == 2);
    CHECK(initial.front().objects[1].printable == false);

    REQUIRE(store.set_model_instance_visible(id, 0, 0, false));
    REQUIRE(store.set_model_instance_printable(id, 0, 1, false));
    auto instance_models = store.models();
    REQUIRE(instance_models.front().objects[0].instances.size() == 2);
    CHECK_FALSE(instance_models.front().objects[0].instances[0].visible);
    CHECK(instance_models.front().objects[0].instances[0].printable);
    CHECK(instance_models.front().objects[0].instances[1].visible);
    CHECK_FALSE(instance_models.front().objects[0].instances[1].printable);
    CHECK(instance_models.front().objects[0].printable);

    REQUIRE(store.rename_model_object(id, 0, "  Main housing  "));
    REQUIRE(store.rename_model_part(id, 0, 0, "Outer shell"));
    REQUIRE(store.set_model_object_visible(id, 0, false));
    REQUIRE(store.set_model_object_printable(id, 1, true));
    REQUIRE(store.set_model_part_visible(id, 0, 1, false));

    auto updated_detected = detected;
    updated_detected[0].name = "Source body";
    updated_detected[0].instance_count = 3;
    updated_detected[0].parts[0].name = "Source shell";
    updated_detected[0].parts[0].kind = "invalid kind";
    REQUIRE(store.adopt_model_structure(id, updated_detected));
    auto models = store.models();
    REQUIRE(models.front().objects.size() == 2);
    CHECK(models.front().objects[0].name == "Main housing");
    CHECK(models.front().objects[0].instance_count == 3);
    CHECK_FALSE(models.front().objects[0].visible);
    CHECK_FALSE(models.front().objects[0].instances[0].visible);
    CHECK_FALSE(models.front().objects[0].instances[1].visible);
    CHECK_FALSE(models.front().objects[0].instances[2].visible);
    CHECK(models.front().objects[0].parts[0].name == "Outer shell");
    CHECK(models.front().objects[0].parts[0].kind == "normal_part");
    CHECK_FALSE(models.front().objects[0].parts[1].visible);
    CHECK(models.front().printable);

    REQUIRE(store.set_model_printable(id, false));
    CHECK_FALSE(store.models().front().objects[0].printable);
    CHECK_FALSE(store.models().front().objects[1].printable);
    REQUIRE(store.undo());
    CHECK(store.models().front().objects[0].printable);
    CHECK(store.models().front().objects[1].printable);

    const auto duplicate = store.duplicate_model(id);
    REQUIRE(duplicate.has_value());
    REQUIRE(duplicate->objects.size() == 2);
    CHECK(duplicate->objects[0].name == "Main housing");
    CHECK_FALSE(duplicate->objects[0].visible);
    CHECK(duplicate->objects[0].instance_count == 3);
    REQUIRE(duplicate->objects[0].instances.size() == 3);
    CHECK_FALSE(duplicate->objects[0].instances[0].visible);
    CHECK_FALSE(duplicate->objects[0].instances[1].printable);

    CHECK_FALSE(store.rename_model_object(id, 0, "   "));
    CHECK_FALSE(store.rename_model_part(id, 99, 0, "Part"));
    CHECK_FALSE(store.set_model_object_visible(id, 99, false));
    CHECK_FALSE(store.set_model_instance_visible(id, 0, 99, false));
    CHECK_FALSE(store.set_model_instance_printable(id, 99, 0, false));
    CHECK_FALSE(store.adopt_model_structure(id, {}));
}

TEST_CASE("Arranged instance offsets are atomic, undoable and stale slice output", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "array.stl");
    REQUIRE(imported.ok());
    const std::uint64_t id = imported.model->id;
    const std::uint64_t plate_id = imported.model->plate_id;
    REQUIRE(store.adopt_model_structure(
        id, {{"Array", 2, true, true, {{"Body", "normal_part", true}}}}));

    const std::uint64_t fingerprint = store.slice_fingerprint(plate_id);
    const std::vector<orca::web::ModelInstanceArrangementUpdate> updates{
        {id, 0, 0, 12.5, -8.0, 15.0},
        {id, 0, 1, -20.0, 30.0, -45.0},
    };
    REQUIRE(store.set_model_instance_arrangements(updates));
    CHECK(store.slice_fingerprint(plate_id) != fingerprint);
    auto arranged = store.models();
    REQUIRE(arranged.front().objects[0].instances.size() == 2);
    CHECK(arranged.front().objects[0].instances[0].arrange_offset_x_mm == 12.5);
    CHECK(arranged.front().objects[0].instances[0].arrange_offset_y_mm == -8.0);
    CHECK(arranged.front().objects[0].instances[0].arrange_rotation_z_degrees == 15.0);
    CHECK(arranged.front().objects[0].instances[1].arrange_offset_x_mm == -20.0);
    CHECK(arranged.front().objects[0].instances[1].arrange_rotation_z_degrees == -45.0);

    CHECK_FALSE(store.set_model_instance_arrangements({}));
    CHECK_FALSE(store.set_model_instance_arrangements({{id, 0, 0, 10001.0, 0.0, 0.0}}));
    CHECK_FALSE(store.set_model_instance_arrangements({updates[0], updates[0]}));
    CHECK_FALSE(store.set_model_instance_arrangements({{id, 0, 99, 1.0, 2.0, 3.0}}));

    REQUIRE(store.undo());
    CHECK(store.models().front().id == id);
    CHECK(store.models().front().objects[0].instances[0].arrange_offset_x_mm == 0.0);
    CHECK(store.slice_fingerprint(plate_id) == fingerprint);
    REQUIRE(store.redo());
    CHECK(store.models().front().objects[0].instances[1].arrange_offset_y_mm == 30.0);

    const auto duplicate = store.duplicate_model(id);
    REQUIRE(duplicate.has_value());
    CHECK(duplicate->objects[0].instances[0].arrange_offset_x_mm == 12.5);
    CHECK(duplicate->objects[0].instances[1].arrange_rotation_z_degrees == -45.0);
}

TEST_CASE("Filled-bed instances are atomic, undoable and stale slice output", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "filled.stl");
    REQUIRE(imported.ok());
    const std::uint64_t id = imported.model->id;
    const std::uint64_t plate_id = imported.model->plate_id;
    REQUIRE(store.adopt_model_structure(
        id, {{"Array", 1, true, true, {{"Body", "normal_part", true}}}}));

    const std::uint64_t fingerprint = store.slice_fingerprint(plate_id);
    const std::vector<orca::web::ModelInstanceState> copies{
        {true, true, 10.0, 20.0, 30.0},
        {true, true, -15.0, 5.0, -45.0},
    };
    REQUIRE(store.add_model_object_instances(id, 0, copies));
    CHECK(store.slice_fingerprint(plate_id) != fingerprint);
    auto expanded = store.models();
    REQUIRE(expanded.front().objects[0].instances.size() == 3);
    CHECK(expanded.front().objects[0].instance_count == 3);
    CHECK(expanded.front().objects[0].instances.back().arrange_offset_x_mm == -15.0);
    CHECK(expanded.front().objects[0].instances.back().arrange_rotation_z_degrees == -45.0);

    CHECK_FALSE(store.add_model_object_instances(id, 0, {}));
    CHECK_FALSE(store.add_model_object_instances(id, 99, copies));
    CHECK_FALSE(store.add_model_object_instances(999, 0, copies));
    CHECK_FALSE(store.add_model_object_instances(id, 0, {{true, true, 10001.0, 0.0, 0.0}}));

    REQUIRE(store.undo());
    CHECK(store.models().front().objects[0].instances.size() == 1);
    CHECK(store.models().front().objects[0].instance_count == 1);
    CHECK(store.slice_fingerprint(plate_id) == fingerprint);
    REQUIRE(store.redo());
    CHECK(store.models().front().objects[0].instances.size() == 3);
}

TEST_CASE("Variable layer profiles are bounded, undoable and stale slice output", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "profile.stl");
    REQUIRE(imported.ok());
    const std::uint64_t id = imported.model->id;
    const std::vector<orca::web::ModelObjectState> detected{
        {"Profile body", 1, true, true, {{"Shell", "normal_part", true}}},
    };
    REQUIRE(store.adopt_model_structure(id, detected));
    const std::uint64_t baseline_fingerprint = store.slice_fingerprint(store.active_plate_id());
    CHECK(store.model_object_layer_profile(id, 0) == std::vector<double>{});

    const std::vector<double> profile{0.0, 0.2, 4.0, 0.3, 10.0, 0.15};
    REQUIRE(store.set_model_object_layer_profile(id, 0, profile));
    CHECK(store.model_object_layer_profile(id, 0) == profile);
    const std::uint64_t profile_fingerprint = store.slice_fingerprint(store.active_plate_id());
    CHECK(profile_fingerprint != baseline_fingerprint);

    CHECK_FALSE(store.set_model_object_layer_profile(id, 0, {0.0, 0.2}));
    CHECK_FALSE(store.set_model_object_layer_profile(id, 0, {0.0, 0.2, 4.0}));
    CHECK_FALSE(store.set_model_object_layer_profile(id, 0, {1.0, 0.2, 4.0, 0.3}));
    CHECK_FALSE(store.set_model_object_layer_profile(id, 0, {0.0, 0.2, -1.0, 0.2}));
    CHECK_FALSE(store.set_model_object_layer_profile(id, 0, {0.0, 0.2, 4.0, 0.3, 3.0, 0.2}));
    CHECK_FALSE(store.set_model_object_layer_profile(id, 0, {0.0, 0.0, 4.0, 0.2}));
    CHECK_FALSE(store.set_model_object_layer_profile(
        id, 0, {0.0, std::numeric_limits<double>::quiet_NaN(), 4.0, 0.2}));
    CHECK_FALSE(store.set_model_object_layer_profile(id, 0, std::vector<double>(4098, 0.2)));
    CHECK(store.model_object_layer_profile(id, 0) == profile);
    CHECK(store.slice_fingerprint(store.active_plate_id()) == profile_fingerprint);

    REQUIRE(store.undo());
    CHECK(store.model_object_layer_profile(id, 0) == std::vector<double>{});
    CHECK(store.slice_fingerprint(store.active_plate_id()) == baseline_fingerprint);
    REQUIRE(store.redo());
    CHECK(store.model_object_layer_profile(id, 0) == profile);
    CHECK(store.slice_fingerprint(store.active_plate_id()) == profile_fingerprint);

    REQUIRE(store.adopt_model_structure(id, detected));
    CHECK(store.model_object_layer_profile(id, 0) == profile);

    REQUIRE(store.set_model_object_layer_profile(id, 0, {}));
    const auto reset = store.models();
    REQUIRE(reset.front().objects.size() == 1);
    CHECK(reset.front().objects[0].layer_profile_resolved);
    CHECK(reset.front().objects[0].layer_height_profile.empty());
    CHECK(store.slice_fingerprint(store.active_plate_id()) != profile_fingerprint);
}

TEST_CASE("Painted brim ears are bounded, undoable and stale slice output", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "ears.stl");
    REQUIRE(imported.ok());
    const std::uint64_t id = imported.model->id;
    const std::uint64_t baseline = store.slice_fingerprint(store.active_plate_id());

    const orca::web::ModelBrimEarState first{{12.5, -4.0, -0.5}, 4.0};
    REQUIRE(store.add_model_brim_ear(id, 0, first));
    const std::uint64_t one_ear = store.slice_fingerprint(store.active_plate_id());
    CHECK(one_ear != baseline);
    CHECK_FALSE(store.add_model_brim_ear(id, 0, first));
    CHECK_FALSE(store.add_model_brim_ear(id, 0, {{0.0, 0.0, 0.0}, 0.05}));
    CHECK_FALSE(store.add_model_brim_ear(id, 1, first));
    auto models = store.models();
    REQUIRE(models.front().objects.front().brim_ears.size() == 1);
    CHECK(models.front().objects.front().brim_ears_resolved);
    CHECK(models.front().objects.front().brim_ears.front() == first);

    REQUIRE(store.undo());
    CHECK(store.models().front().objects.front().brim_ears.empty());
    CHECK(store.slice_fingerprint(store.active_plate_id()) == baseline);
    REQUIRE(store.redo());
    CHECK(store.models().front().objects.front().brim_ears.front() == first);

    const orca::web::ModelBrimEarState second{{-2.0, 8.0, 0.25}, 2.5};
    REQUIRE(store.add_model_brim_ear(id, 0, second));
    REQUIRE(store.remove_model_brim_ear(id, 0, 0));
    models = store.models();
    REQUIRE(models.front().objects.front().brim_ears.size() == 1);
    CHECK(models.front().objects.front().brim_ears.front() == second);
    CHECK_FALSE(store.remove_model_brim_ear(id, 0, 99));

    REQUIRE(store.clear_model_brim_ears(id, 0));
    models = store.models();
    CHECK(models.front().objects.front().brim_ears_resolved);
    CHECK(models.front().objects.front().brim_ears.empty());
    CHECK(store.slice_fingerprint(store.active_plate_id()) != one_ear);
    REQUIRE(store.undo());
    CHECK(store.models().front().objects.front().brim_ears.front() == second);

    orca::web::NativeOverrideMap config;
    config["brim_type"] = "painted";
    REQUIRE(store.set_model_object_config(id, 0, config));
    CHECK(store.model_object_config(id, 0)->at("brim_type") == "painted");
}

TEST_CASE("Primitive volumes are validated, editable and undoable", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "primitive.stl");
    REQUIRE(imported.ok());
    const std::uint64_t id = imported.model->id;
    const std::vector<orca::web::ModelObjectState> detected{
        {"Body", 1, true, true, {{"Shell", "normal_part", true}}},
    };
    REQUIRE(store.adopt_model_structure(id, detected));
    const std::uint64_t baseline = store.slice_fingerprint(store.active_plate_id());

    orca::web::ModelPartState primitive;
    primitive.name = "  Cylinder cut  ";
    primitive.kind = "negative_part";
    primitive.primitive_shape = "cylinder";
    primitive.primitive_size = {4.0, 8.0};
    primitive.primitive_offset = {1.0, -2.0, 3.0};
    primitive.primitive_rotation = {0.0, 15.0, 30.0};
    REQUIRE(store.add_model_primitive(id, 0, primitive));
    auto models = store.models();
    REQUIRE(models.front().objects.front().parts.size() == 2);
    const orca::web::ModelPartState& added = models.front().objects.front().parts[1];
    CHECK(added.name == "Cylinder cut");
    CHECK(added.kind == "negative_part");
    CHECK(added.primitive_shape == "cylinder");
    CHECK(added.primitive_size == std::vector<double>({4.0, 8.0}));
    const std::uint64_t with_primitive = store.slice_fingerprint(store.active_plate_id());
    CHECK(with_primitive != baseline);

    REQUIRE(store.set_model_primitive_geometry(id, 0, 1, {6.0, 10.0}, {3.0, 4.0, 5.0},
                                               {10.0, 20.0, 30.0}));
    models = store.models();
    const orca::web::ModelPartState& updated = models.front().objects.front().parts[1];
    CHECK(updated.primitive_size == std::vector<double>({6.0, 10.0}));
    CHECK(updated.primitive_offset == std::array<double, 3>({3.0, 4.0, 5.0}));
    CHECK(updated.primitive_rotation == std::array<double, 3>({10.0, 20.0, 30.0}));
    const std::uint64_t updated_fingerprint = store.slice_fingerprint(store.active_plate_id());
    CHECK(updated_fingerprint != with_primitive);

    CHECK_FALSE(store.set_model_primitive_geometry(id, 0, 1, {6.0}, {0.0, 0.0, 0.0},
                                                   {0.0, 0.0, 0.0}));
    CHECK_FALSE(store.set_model_primitive_geometry(id, 0, 1, {6.0, 10.0}, {20000.0, 0.0, 0.0},
                                                   {0.0, 0.0, 0.0}));
    CHECK_FALSE(store.set_model_primitive_geometry(id, 0, 0, {6.0}, {0.0, 0.0, 0.0},
                                                   {0.0, 0.0, 0.0}));
    orca::web::ModelPartState invalid = primitive;
    invalid.primitive_shape = "pyramid";
    CHECK_FALSE(store.add_model_primitive(id, 0, invalid));
    invalid = primitive;
    invalid.primitive_size = {4.0};
    CHECK_FALSE(store.add_model_primitive(id, 0, invalid));
    CHECK(store.models().front().objects.front().parts.size() == 2);
    CHECK(store.slice_fingerprint(store.active_plate_id()) == updated_fingerprint);

    REQUIRE(store.remove_model_primitive(id, 0, 1));
    CHECK(store.models().front().objects.front().parts.size() == 1);
    CHECK_FALSE(store.remove_model_primitive(id, 0, 0));
    REQUIRE(store.undo());
    models = store.models();
    REQUIRE(models.front().objects.front().parts.size() == 2);
    CHECK(models.front().objects.front().parts[1].primitive_size == std::vector<double>({6.0, 10.0}));
    REQUIRE(store.redo());
    CHECK(store.models().front().objects.front().parts.size() == 1);
}

TEST_CASE("Object and part settings are bounded, undoable and stale slice output", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "settings.stl");
    REQUIRE(imported.ok());
    const std::uint64_t id = imported.model->id;

    std::vector<orca::web::ModelObjectState> detected{
        {"Body", 1, true, true,
         {{"Shell", "normal_part", true}, {"Modifier", "normal_part", true}},
         {{true, true}}, true, {}},
    };
    detected.front().parts.front().config_resolved = true;
    REQUIRE(store.adopt_model_structure(id, detected));
    const std::uint64_t empty_fingerprint = store.slice_fingerprint(store.active_plate_id());

    const orca::web::NativeOverrideMap object_config{{"layer_height", "0.3"}, {"wall_loops", "4"}};
    REQUIRE(store.set_model_object_config(id, 0, object_config));
    const auto stored_object = store.model_object_config(id, 0);
    REQUIRE(stored_object);
    CHECK(*stored_object == object_config);
    const std::uint64_t object_fingerprint = store.slice_fingerprint(store.active_plate_id());
    CHECK(object_fingerprint != empty_fingerprint);

    const orca::web::NativeOverrideMap part_config{{"sparse_infill_density", "30%"}};
    REQUIRE(store.set_model_part_config(id, 0, 0, part_config));
    const auto stored_part = store.model_part_config(id, 0, 0);
    REQUIRE(stored_part);
    CHECK(*stored_part == part_config);
    const std::uint64_t part_fingerprint = store.slice_fingerprint(store.active_plate_id());
    CHECK(part_fingerprint != object_fingerprint);

    REQUIRE(store.set_model_object_config(id, 0, {}));
    const auto cleared_object = store.model_object_config(id, 0);
    REQUIRE(cleared_object);
    CHECK(cleared_object->empty());
    REQUIRE(store.undo());
    CHECK(store.models().front().objects[0].config == object_config);
    REQUIRE(store.redo());
    CHECK(store.models().front().objects[0].config.empty());

    CHECK_FALSE(store.set_model_object_config(id, 0, {{"Bad-Key", "1"}}));
    CHECK_FALSE(store.set_model_part_config(id, 0, 0, {{"layer_height", std::string("0\0", 2)}}));
    orca::web::NativeOverrideMap too_many;
    for (int index = 0; index < 513; ++index)
        too_many.emplace("setting_" + std::to_string(index), "1");
    CHECK_FALSE(store.set_model_object_config(id, 0, too_many));
    CHECK_FALSE(store.model_object_config(id, 99));
    CHECK_FALSE(store.model_part_config(id, 0, 99));

    REQUIRE(store.set_model_part_kind(id, 0, 0, "modifier_part"));
    CHECK(store.models().front().objects[0].parts[0].kind == "modifier_part");
    CHECK(store.slice_fingerprint(store.active_plate_id()) != empty_fingerprint);
    CHECK_FALSE(store.set_model_part_kind(id, 0, 1, "negative_part"));
    REQUIRE(store.undo());
    CHECK(store.models().front().objects[0].parts[0].kind == "normal_part");
    REQUIRE(store.set_model_part_kind(id, 0, 1, "negative_part"));
    CHECK(store.models().front().objects[0].parts[1].kind == "negative_part");
    CHECK_FALSE(store.set_model_part_kind(id, 0, 0, "support_blocker"));
    CHECK_FALSE(store.set_model_part_kind(id, 0, 0, "painted_modifier"));
}

TEST_CASE("Session model changes support undo and redo", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    const auto root = temporary.path / "session";
    orca::web::SessionStore store(root);
    const auto imported = store.import_file(upload, "part.stl");
    REQUIRE(imported.ok());
    const auto id = imported.model->id;

    REQUIRE(store.undo());
    CHECK(store.models().empty());
    REQUIRE(store.redo());
    CHECK(store.models().size() == 1);

    orca::web::ModelTransform transform;
    transform.x_mm = 12.0;
    REQUIRE(store.update_transform(id, transform));
    REQUIRE(store.undo());
    CHECK(store.models().front().transform.is_identity());
    REQUIRE(store.redo());
    CHECK(store.models().front().transform.x_mm == 12.0);

    REQUIRE(store.duplicate_model(id).has_value());
    CHECK(store.models().size() == 2);
    REQUIRE(store.undo());
    CHECK(store.models().size() == 1);
    REQUIRE(store.remove_model(id));
    CHECK(store.models().empty());
    REQUIRE(store.undo());
    CHECK(store.models().size() == 1);
    REQUIRE(store.redo());
    CHECK(store.models().empty());

    store.clear();
    CHECK_FALSE(std::filesystem::exists(root));
    CHECK_FALSE(store.can_undo());
}

TEST_CASE("Build plates own model membership and undo as one session", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");

    const auto first = store.import_file(upload, "first.stl");
    REQUIRE(first.ok());
    CHECK(store.plates().size() == 1);
    CHECK(store.active_plate_id() == orca::web::SessionStore::default_plate_id);
    CHECK(store.models().front().plate_id == store.active_plate_id());

    CHECK_FALSE(store.add_plate("   ").has_value());
    const auto second_plate = store.add_plate("Second build plate");
    REQUIRE(second_plate.has_value());
    CHECK(second_plate->id != orca::web::SessionStore::default_plate_id);
    CHECK(store.plates().size() == 2);
    REQUIRE(store.set_active_plate(second_plate->id));
    const auto second = store.import_file(upload, "second.stl");
    REQUIRE(second.ok());
    CHECK(second.model->plate_id == second_plate->id);
    CHECK(store.models_for_plate(orca::web::SessionStore::default_plate_id).size() == 1);
    CHECK(store.models_for_plate(second_plate->id).size() == 1);

    const orca::web::PlateSettings second_settings{
        orca::web::PlateBedType::textured_pei,
        orca::web::PlatePrintSequence::by_object,
        orca::web::PlateSpiralMode::on,
        false,
        35.0,
        {2, 1},
        {{2, 3, {1, 2}}},
    };
    REQUIRE(store.set_plate_settings(second_plate->id, second_settings));
    auto plates = store.plates();
    REQUIRE(plates.size() == 2);
    CHECK(plates[1].settings == second_settings);
    REQUIRE(store.undo());
    CHECK(store.plates()[1].settings.bed_type == orca::web::PlateBedType::inherit);
    REQUIRE(store.redo());
    CHECK(store.plates()[1].settings == second_settings);
    orca::web::PlateSettings invalid_settings;
    invalid_settings.spiral_mode = static_cast<orca::web::PlateSpiralMode>(255);
    CHECK_FALSE(store.set_plate_settings(second_plate->id, invalid_settings));
    invalid_settings = second_settings;
    invalid_settings.skirt_start_angle = 181.0;
    CHECK_FALSE(store.set_plate_settings(second_plate->id, invalid_settings));
    invalid_settings = second_settings;
    invalid_settings.first_layer_print_sequence = {1, 1};
    CHECK_FALSE(store.set_plate_settings(second_plate->id, invalid_settings));
    invalid_settings = second_settings;
    invalid_settings.other_layer_print_sequences = {{2, 4, {1}}, {4, 6, {2}}};
    CHECK_FALSE(store.set_plate_settings(second_plate->id, invalid_settings));

    const std::uint64_t second_fingerprint = store.slice_fingerprint(second_plate->id);
    CHECK(second_fingerprint != 0);
    CHECK(second_fingerprint != store.slice_fingerprint(orca::web::SessionStore::default_plate_id));
    REQUIRE(store.set_model_object_visible(second.model->id, 0, false));
    CHECK(store.slice_fingerprint(second_plate->id) == second_fingerprint);
    auto locked_settings = second_settings;
    locked_settings.locked = true;
    REQUIRE(store.set_plate_settings(second_plate->id, locked_settings));
    CHECK(store.slice_fingerprint(second_plate->id) == second_fingerprint);
    CHECK_FALSE(store.remove_plate(second_plate->id));
    REQUIRE(store.undo());
    CHECK_FALSE(store.plates()[1].settings.locked);
    REQUIRE(store.set_model_object_visible(second.model->id, 0, true));
    auto changed_settings = second_settings;
    changed_settings.spiral_mode = orca::web::PlateSpiralMode::off;
    changed_settings.first_layer_print_sequence = {1, 2};
    changed_settings.other_layer_print_sequences = {{2, std::nullopt, {2, 1}}};
    REQUIRE(store.set_plate_settings(second_plate->id, changed_settings));
    CHECK(store.slice_fingerprint(second_plate->id) != second_fingerprint);
    REQUIRE(store.undo());
    CHECK(store.slice_fingerprint(second_plate->id) == second_fingerprint);

    CHECK_FALSE(store.move_models_to_plate({first.model->id, first.model->id}, second_plate->id));
    CHECK_FALSE(store.move_models_to_plate({999}, second_plate->id));
    REQUIRE(store.move_models_to_plate({first.model->id}, second_plate->id));
    CHECK(store.models_for_plate(second_plate->id).size() == 2);
    REQUIRE(store.undo());
    CHECK(store.models_for_plate(orca::web::SessionStore::default_plate_id).size() == 1);
    CHECK(store.models_for_plate(second_plate->id).size() == 1);
    REQUIRE(store.redo());
    CHECK(store.models_for_plate(second_plate->id).size() == 2);

    REQUIRE(store.copy_models({first.model->id}));
    REQUIRE(store.remove_plate(second_plate->id));
    CHECK(store.plates().size() == 1);
    CHECK(store.active_plate_id() == orca::web::SessionStore::default_plate_id);
    CHECK(store.models_for_plate(orca::web::SessionStore::default_plate_id).size() == 2);
    REQUIRE(store.undo());
    CHECK(store.plates().size() == 2);
    CHECK(store.models_for_plate(second_plate->id).size() == 2);
    CHECK(store.active_plate_id() == second_plate->id);
    REQUIRE(store.set_active_plate(orca::web::SessionStore::default_plate_id));

    const auto pasted = store.paste_models({orca::web::ModelTransform{}});
    REQUIRE(pasted.has_value());
    CHECK((*pasted)[0].plate_id == store.active_plate_id());
    CHECK(store.models_for_plate(store.active_plate_id()).size() == 1);
    REQUIRE(store.rename_plate(store.active_plate_id(), "  Primary plate  "));
    CHECK(store.plates().front().name == "Primary plate");
    CHECK_FALSE(store.rename_plate(store.active_plate_id(), std::string(81, 'x')));
    CHECK_FALSE(store.rename_plate(store.active_plate_id(), "\xc0\xaf"));
    REQUIRE(store.undo());
    CHECK(store.plates().front().name == "Plate 1");
}

TEST_CASE("Build plate limits and atomic restored plate metadata are enforced", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "project bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto project_model = store.import_file(upload, "project.3mf");
    REQUIRE(project_model.ok());

    while (store.plates().size() < orca::web::SessionStore::max_plates)
        REQUIRE(store.add_plate().has_value());
    CHECK_FALSE(store.add_plate().has_value());

    const auto first_path = temporary.path / "first-source.stl";
    const auto second_path = temporary.path / "second-source.obj";
    write_file(first_path, "first source bytes");
    write_file(second_path, "second source bytes");
    const std::vector<orca::web::RestoredModelSource> sources{
        {first_path, "first.stl", "model/stl", std::filesystem::file_size(first_path), {}, 0},
        {second_path, "second.obj", "model/obj", std::filesystem::file_size(second_path), {}, 1},
    };
    const std::vector<orca::web::ModelPlate> restored_plates{
        {0, "Front", {orca::web::PlateBedType::cool, orca::web::PlatePrintSequence::by_layer,
                       orca::web::PlateSpiralMode::off, true, 25.0, {1}}},
        {0, "Rear", {orca::web::PlateBedType::supertack, orca::web::PlatePrintSequence::by_object,
                      orca::web::PlateSpiralMode::on, false, std::nullopt, {2, 1}}},
    };
    CHECK_FALSE(store.replace_model_with_restored(project_model.model->id, sources,
                                                  restored_plates, 2)
                    .has_value());
    CHECK(store.models().size() == 1);

    store.clear();
    const auto fresh = store.import_file(upload, "project.3mf");
    REQUIRE(fresh.ok());
    write_file(first_path, "first source bytes");
    write_file(second_path, "second source bytes");
    const std::vector<orca::web::RestoredModelSource> fresh_sources{
        {first_path, "first.stl", "model/stl", std::filesystem::file_size(first_path), {}, 1},
        {second_path, "second.obj", "model/obj", std::filesystem::file_size(second_path), {}, 0},
    };
    const auto restored = store.replace_model_with_restored(fresh.model->id, fresh_sources,
                                                             restored_plates, 1);
    REQUIRE(restored.has_value());
    REQUIRE(store.plates().size() == 2);
    CHECK(store.plates()[0].name == "Front");
    CHECK(store.plates()[1].name == "Rear");
    CHECK(store.plates()[0].settings == restored_plates[0].settings);
    CHECK(store.plates()[1].settings == restored_plates[1].settings);
    CHECK((*restored)[0].plate_id == store.plates()[1].id);
    CHECK((*restored)[1].plate_id == store.plates()[0].id);
    CHECK(store.active_plate_id() == store.plates()[1].id);
}

TEST_CASE("Batch model transforms are atomic and undoable", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto first = store.import_file(upload, "first.stl");
    const auto second = store.import_file(upload, "second.stl");
    REQUIRE(first.ok());
    REQUIRE(second.ok());

    auto first_transform = first.model->transform;
    first_transform.x_mm = 12.5;
    auto second_transform = second.model->transform;
    second_transform.rotation_z_degrees = 90.0;
    REQUIRE(store.update_transforms({
        {first.model->id, first_transform},
        {second.model->id, second_transform},
    }));

    auto models = store.models();
    REQUIRE(models.size() == 2);
    CHECK(models[0].transform.x_mm == 12.5);
    CHECK(models[1].transform.rotation_z_degrees == 90.0);

    REQUIRE(store.undo());
    models = store.models();
    REQUIRE(models.size() == 2);
    CHECK(models[0].transform.is_identity());
    CHECK(models[1].transform.is_identity());
    REQUIRE(store.redo());

    auto invalid = first.model->transform;
    invalid.x_mm = 40.0;
    CHECK_FALSE(store.update_transforms({
        {first.model->id, invalid},
        {999, second_transform},
    }));
    models = store.models();
    CHECK(models[0].transform.x_mm == 12.5);
    CHECK(models[1].transform.rotation_z_degrees == 90.0);
    CHECK_FALSE(store.update_transforms({}));
    CHECK_FALSE(store.update_transforms({
        {first.model->id, invalid},
        {first.model->id, invalid},
    }));
}

TEST_CASE("Several selected models can be cloned as one undoable action", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto first = store.import_file(upload, "first.stl");
    const auto second = store.import_file(upload, "second.stl");
    REQUIRE(first.ok());
    REQUIRE(second.ok());

    auto first_offset = first.model->transform;
    first_offset.x_mm = 10.0;
    auto second_offset = second.model->transform;
    second_offset.x_mm = 20.0;
    const auto clones = store.duplicate_models({
        {first.model->id, first_offset},
        {second.model->id, second_offset},
    });
    REQUIRE(clones.has_value());
    REQUIRE(clones->size() == 2);
    CHECK((*clones)[0].client_name == "copy-of-first.stl");
    CHECK((*clones)[0].transform.x_mm == 10.0);
    CHECK((*clones)[1].client_name == "copy-of-second.stl");
    CHECK((*clones)[1].transform.x_mm == 20.0);
    CHECK(std::filesystem::exists((*clones)[0].stored_path));
    CHECK(std::filesystem::exists((*clones)[1].stored_path));
    CHECK(store.models().size() == 4);

    REQUIRE(store.undo());
    CHECK(store.models().size() == 2);
    REQUIRE(store.redo());
    CHECK(store.models().size() == 4);
    CHECK_FALSE(store.duplicate_models({}).has_value());
    CHECK_FALSE(store.duplicate_models({
        {first.model->id, first_offset},
        {first.model->id, first_offset},
    }).has_value());
    CHECK_FALSE(store.duplicate_models({{999, first_offset}}).has_value());
    CHECK(store.models().size() == 4);
}

TEST_CASE("Derived model outputs replace their source atomically with undo and redo", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto upload = temporary.path / "upload.spool";
    write_file(upload, "solid original\nendsolid original\n");

    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "bracket.stl");
    REQUIRE(imported.ok());
    const std::uint64_t original_id = imported.model->id;
    const auto original_path = imported.model->stored_path;

    orca::web::ModelTransform transform;
    transform.x_mm = 12.5;
    transform.rotation_z_degrees = 30.0;
    transform.scale = 1.25;
    REQUIRE(store.update_transform(original_id, transform));
    REQUIRE(store.set_model_visible(original_id, false));
    REQUIRE(store.set_model_printable(original_id, false));

    orca::web::DerivedModelSource upper;
    upper.path = store.root() / "cut-1-1.3mf";
    upper.client_name = "bracket (upper).3mf";
    upper.media_type = "model/3mf";
    upper.bytes = 7;
    write_file(upper.path, "upper!!");

    orca::web::DerivedModelSource lower;
    lower.path = store.root() / "cut-1-2.3mf";
    lower.client_name = "bracket (lower).3mf";
    lower.media_type = "model/3mf";
    lower.bytes = 7;
    write_file(lower.path, "lower!!");

    const auto replaced = store.replace_model_with_derived_sources(original_id, {upper, lower});
    REQUIRE(replaced.has_value());
    REQUIRE(replaced->size() == 2);
    CHECK(replaced->front().id == original_id);
    CHECK(replaced->back().id != original_id);
    CHECK(replaced->front().stored_path == upper.path);
    CHECK(replaced->back().stored_path == lower.path);
    CHECK(replaced->front().client_name == "bracket (upper).3mf");
    CHECK(replaced->back().client_name == "bracket (lower).3mf");
    CHECK(replaced->front().plate_id == imported.model->plate_id);
    CHECK_FALSE(replaced->front().visible);
    CHECK_FALSE(replaced->front().printable);
    CHECK(replaced->front().transform.is_identity());
    CHECK_FALSE(replaced->front().structure_resolved);
    CHECK(replaced->front().objects.empty());
    CHECK(std::filesystem::exists(original_path));
    CHECK(store.models().size() == 2);

    REQUIRE(store.undo());
    REQUIRE(store.models().size() == 1);
    CHECK(store.models().front().id == original_id);
    CHECK(store.models().front().stored_path == original_path);
    CHECK_THAT(store.models().front().transform.x_mm, Catch::Matchers::WithinAbs(12.5, 1e-9));
    CHECK_THAT(store.models().front().transform.scale, Catch::Matchers::WithinAbs(1.25, 1e-9));

    REQUIRE(store.redo());
    REQUIRE(store.models().size() == 2);
    CHECK(store.models().front().stored_path == upper.path);
    CHECK(store.models().back().stored_path == lower.path);

    const auto models_before_failure = store.models();
    orca::web::DerivedModelSource missing = upper;
    missing.path = store.root() / "missing.3mf";
    CHECK_FALSE(store.replace_model_with_derived_sources(original_id, {missing}).has_value());
    CHECK(store.models().size() == models_before_failure.size());
    CHECK(store.models().front().stored_path == models_before_failure.front().stored_path);
}

TEST_CASE("The plane-cut job reports when the native engine is unavailable", "[WebGUI]")
{
    if (orca::web::ModelCutJob::available())
        return;

    TemporaryDirectory temporary;
    const auto source = temporary.path / "source.stl";
    write_file(source, "model bytes");
    orca::web::ModelFile input;
    input.id = 7;
    input.client_name = "part.stl";
    input.stored_path = source;
    input.size_bytes = 11;

    orca::web::ModelCutRequest request;
    request.model_id = input.id;
    request.axis = orca::web::ModelCutAxis::z;
    request.position = 0.5;

    std::promise<orca::web::ModelCutResult> completion;
    auto completed = completion.get_future();
    orca::web::ModelCutJob job;
    REQUIRE(job.start(input, request, temporary.path, "cut-test",
                      [&completion](orca::web::ModelCutResult result) {
                          completion.set_value(std::move(result));
                      }));
    const orca::web::ModelCutResult result = completed.get();
    CHECK_FALSE(result.success);
    CHECK(result.outputs.empty());
    CHECK(result.error.find("plane-cut") != std::string::npos);
    CHECK_FALSE(job.running());
}

TEST_CASE("The simplify job reports when the native engine is unavailable", "[WebGUI]")
{
    if (orca::web::ModelSimplifyJob::available())
        return;

    TemporaryDirectory temporary;
    const auto source = temporary.path / "source.stl";
    write_file(source, "model bytes");
    orca::web::ModelFile input;
    input.id = 9;
    input.client_name = "part.stl";
    input.stored_path = source;
    input.size_bytes = 11;

    orca::web::ModelSimplifyRequest request;
    request.model_id = input.id;
    request.object_index = 0;
    request.part_index = 0;
    request.decimate_ratio_percent = 50.0;

    std::promise<orca::web::ModelSimplifyResult> completion;
    auto completed = completion.get_future();
    orca::web::ModelSimplifyJob job;
    REQUIRE(job.start(input, request, temporary.path, "simplify-test",
                      [&completion](orca::web::ModelSimplifyResult result) {
                          completion.set_value(std::move(result));
                      }));
    const orca::web::ModelSimplifyResult result = completed.get();
    CHECK_FALSE(result.success);
    CHECK(result.path.empty());
    CHECK(result.error.find("simplification") != std::string::npos);
    CHECK_FALSE(job.running());
}

TEST_CASE("The mesh boolean job reports when the native engine is unavailable", "[WebGUI]")
{
    if (orca::web::ModelBooleanJob::available())
        return;

    TemporaryDirectory temporary;
    const auto source_path = temporary.path / "source.stl";
    const auto tool_path = temporary.path / "tool.stl";
    write_file(source_path, "source bytes");
    write_file(tool_path, "tool bytes");
    orca::web::ModelFile source;
    source.id = 11;
    source.client_name = "source.stl";
    source.stored_path = source_path;
    orca::web::ModelFile tool;
    tool.id = 12;
    tool.client_name = "tool.stl";
    tool.stored_path = tool_path;

    orca::web::ModelBooleanRequest request;
    request.source_id = source.id;
    request.tool_id = tool.id;
    request.operation = orca::web::ModelBooleanOperation::difference;

    std::promise<orca::web::ModelBooleanResult> completion;
    auto completed = completion.get_future();
    orca::web::ModelBooleanJob job;
    REQUIRE(job.start(source, tool, request, temporary.path, "boolean-test",
                      [&completion](orca::web::ModelBooleanResult result) {
                          completion.set_value(std::move(result));
                      }));
    const orca::web::ModelBooleanResult result = completed.get();
    CHECK_FALSE(result.success);
    CHECK(result.path.empty());
    CHECK(result.error.find("boolean") != std::string::npos);
    CHECK_FALSE(job.running());
}

TEST_CASE("The split job reports when the native engine is unavailable", "[WebGUI]")
{
    if (orca::web::ModelSplitJob::available())
        return;

    TemporaryDirectory temporary;
    const auto source_path = temporary.path / "source.stl";
    write_file(source_path, "model bytes");
    orca::web::ModelFile input;
    input.id = 13;
    input.client_name = "source.stl";
    input.stored_path = source_path;

    orca::web::ModelSplitRequest request;
    request.model_id = input.id;
    request.object_index = 0;
    request.mode = orca::web::ModelSplitMode::objects;

    std::promise<orca::web::ModelSplitResult> completion;
    auto completed = completion.get_future();
    orca::web::ModelSplitJob job;
    REQUIRE(job.start(input, request, temporary.path, "split-test",
                      [&completion](orca::web::ModelSplitResult result) {
                          completion.set_value(std::move(result));
                      }));
    const orca::web::ModelSplitResult result = completed.get();
    CHECK_FALSE(result.success);
    CHECK(result.outputs.empty());
    CHECK(result.error.find("splitting") != std::string::npos);
    CHECK_FALSE(job.running());
}

TEST_CASE("The repair job reports when the native engine is unavailable", "[WebGUI]")
{
    if (orca::web::ModelRepairJob::available())
        return;

    TemporaryDirectory temporary;
    const auto source_path = temporary.path / "source.stl";
    write_file(source_path, "model bytes");
    orca::web::ModelFile input;
    input.id = 14;
    input.client_name = "source.stl";
    input.stored_path = source_path;

    orca::web::ModelRepairRequest request;
    request.model_id = input.id;
    request.object_index = 0;
    request.part_index = 0;

    std::promise<orca::web::ModelRepairResult> completion;
    auto completed = completion.get_future();
    orca::web::ModelRepairJob job;
    REQUIRE(job.start(input, request, temporary.path, "repair-test",
                      [&completion](orca::web::ModelRepairResult result) {
                          completion.set_value(std::move(result));
                      }));
    const orca::web::ModelRepairResult result = completed.get();
    CHECK_FALSE(result.success);
    CHECK(result.path.empty());
    CHECK(result.error.find("repair") != std::string::npos);
    CHECK_FALSE(job.running());
}

TEST_CASE("The model replacement job reports when the native engine is unavailable", "[WebGUI]")
{
    if (orca::web::ModelReplaceJob::available())
        return;

    TemporaryDirectory temporary;
    const auto source_path = temporary.path / "source.stl";
    const auto replacement_path = temporary.path / "replacement.stl";
    write_file(source_path, "model bytes");
    write_file(replacement_path, "replacement bytes");
    orca::web::ModelFile input;
    input.id = 15;
    input.client_name = "source.stl";
    input.stored_path = source_path;

    orca::web::ModelReplaceRequest request;
    request.model_id = input.id;
    request.object_index = 0;
    request.part_index = 0;
    request.replacement_path = replacement_path;
    request.replacement_client_name = "replacement.stl";

    std::promise<orca::web::ModelReplaceResult> completion;
    auto completed = completion.get_future();
    orca::web::ModelReplaceJob job;
    REQUIRE(job.start(input, request, temporary.path, "replace-test",
                      [&completion](orca::web::ModelReplaceResult result) {
                          completion.set_value(std::move(result));
                      }));
    const orca::web::ModelReplaceResult result = completed.get();
    CHECK_FALSE(result.success);
    CHECK(result.path.empty());
    CHECK(result.error.find("replacement") != std::string::npos);
    CHECK_FALSE(job.running());
}

TEST_CASE("The arrangement job reports when the native engine is unavailable", "[WebGUI]")
{
    if (orca::web::ModelArrangeJob::available())
        return;

    TemporaryDirectory temporary;
    const auto source_path = temporary.path / "source.stl";
    write_file(source_path, "model bytes");
    orca::web::ModelFile input;
    input.id = 16;
    input.client_name = "source.stl";
    input.stored_path = source_path;
    input.plate_id = 1;

    orca::web::ModelArrangeRequest request;
    request.plate_id = input.plate_id;
    request.model_ids = {input.id};

    std::promise<orca::web::ModelArrangeResult> completion;
    auto completed = completion.get_future();
    orca::web::ModelArrangeJob job;
    REQUIRE(job.start({input}, request, [&completion](orca::web::ModelArrangeResult result) {
        completion.set_value(std::move(result));
    }));
    const orca::web::ModelArrangeResult result = completed.get();
    CHECK_FALSE(result.success);
    CHECK(result.placements.empty());
    CHECK(result.error.find("arrangement") != std::string::npos);
    CHECK_FALSE(job.running());
}

TEST_CASE("A model can be replaced by up to 64 derived split outputs", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto imported = store.import_file(upload, "split.stl");
    REQUIRE(imported.ok());

    std::vector<orca::web::DerivedModelSource> sources;
    for (unsigned index = 0; index < 64; ++index) {
        orca::web::DerivedModelSource source;
        source.path = store.root() / ("split-1-" + std::to_string(index + 1) + ".3mf");
        source.client_name = "piece-" + std::to_string(index + 1) + ".3mf";
        source.media_type = "model/3mf";
        source.bytes = 7;
        write_file(source.path, "piece!!");
        sources.push_back(std::move(source));
    }
    const auto replaced = store.replace_model_with_derived_sources(imported.model->id, sources);
    REQUIRE(replaced.has_value());
    CHECK(replaced->size() == 64);
    CHECK(store.models().size() == 64);
    REQUIRE(store.undo());
    CHECK(store.models().size() == 1);
    REQUIRE(store.redo());
    CHECK(store.models().size() == 64);
    CHECK(store.models().front().id == imported.model->id);
    CHECK(store.models().back().client_name == "piece-64.3mf");
}

TEST_CASE("A derived boolean result replaces two models in one undoable step", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto upload = temporary.path / "upload.spool";
    write_file(upload, "solid original\nendsolid original\n");

    orca::web::SessionStore store(temporary.path / "session");
    const auto first = store.import_file(upload, "first.stl");
    const auto second = store.import_file(upload, "second.stl");
    const auto third = store.import_file(upload, "third.stl");
    REQUIRE(first.ok());
    REQUIRE(second.ok());
    REQUIRE(third.ok());
    REQUIRE(store.update_transform(second.model->id, [] {
        orca::web::ModelTransform transform;
        transform.x_mm = 9.0;
        return transform;
    }()));

    orca::web::DerivedModelSource result;
    result.path = store.root() / "boolean-1-1.3mf";
    result.client_name = "first - union.3mf";
    result.media_type = "model/3mf";
    result.bytes = 7;
    write_file(result.path, "boolean");

    const auto replaced = store.replace_models_with_derived_sources(
        {second.model->id, first.model->id}, {result});
    REQUIRE(replaced.has_value());
    REQUIRE(replaced->size() == 1);
    CHECK(replaced->front().id == second.model->id);
    CHECK(replaced->front().client_name == "first - union.3mf");
    CHECK(replaced->front().transform.is_identity());
    CHECK(store.models().size() == 2);
    CHECK(store.models()[0].id == second.model->id);
    CHECK(store.models()[1].id == third.model->id);
    CHECK(std::filesystem::exists(first.model->stored_path));
    CHECK(std::filesystem::exists(second.model->stored_path));

    REQUIRE(store.undo());
    REQUIRE(store.models().size() == 3);
    CHECK(store.models()[0].id == first.model->id);
    CHECK(store.models()[1].id == second.model->id);
    CHECK(store.models()[1].transform.x_mm == 9.0);
    CHECK(store.models()[2].id == third.model->id);

    REQUIRE(store.redo());
    REQUIRE(store.models().size() == 2);
    CHECK(store.models().front().stored_path == result.path);

    const auto plate = store.add_plate("Second plate");
    REQUIRE(plate.has_value());
    REQUIRE(store.move_models_to_plate({third.model->id}, plate->id));
    CHECK_FALSE(store.replace_models_with_derived_sources(
        {second.model->id, third.model->id}, {result}).has_value());
    CHECK(store.models().size() == 2);
}

TEST_CASE("Copied and cut models can be pasted with atomic history", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto first = store.import_file(upload, "first.stl");
    const auto second = store.import_file(upload, "second.stl");
    REQUIRE(first.ok());
    REQUIRE(second.ok());
    CHECK_FALSE(store.clipboard_available());
    REQUIRE(store.copy_models({first.model->id}));
    REQUIRE(store.clipboard_available());
    REQUIRE(store.clipboard_models().size() == 1);
    CHECK(store.clipboard_models()[0].client_name == "first.stl");

    auto copied_transform = first.model->transform;
    copied_transform.x_mm = 25.0;
    const auto copied = store.paste_models({copied_transform});
    REQUIRE(copied.has_value());
    REQUIRE(copied->size() == 1);
    CHECK((*copied)[0].client_name == "copy-of-first.stl");
    CHECK((*copied)[0].transform.x_mm == 25.0);
    CHECK(store.models().size() == 3);
    REQUIRE(store.undo());
    CHECK(store.models().size() == 2);
    CHECK(store.clipboard_available());

    REQUIRE(store.cut_models({first.model->id}));
    CHECK(store.models().size() == 1);
    CHECK(store.clipboard_models()[0].client_name == "first.stl");
    auto cut_transform = first.model->transform;
    cut_transform.x_mm = 30.0;
    const auto restored = store.paste_models({cut_transform});
    REQUIRE(restored.has_value());
    CHECK((*restored)[0].client_name == "first.stl");
    CHECK((*restored)[0].transform.x_mm == 30.0);
    CHECK(store.models().size() == 2);
    REQUIRE(store.undo());
    CHECK(store.models().size() == 1);
    REQUIRE(store.undo());
    CHECK(store.models().size() == 2);

    CHECK_FALSE(store.copy_models({}));
    CHECK_FALSE(store.paste_models({}).has_value());
    store.clear();
    CHECK_FALSE(store.clipboard_available());
}

TEST_CASE("A web project archive can restore editable source models atomically", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "project bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto project_model = store.import_file(upload, "project.3mf");
    REQUIRE(project_model.ok());

    const auto first_path = temporary.path / "first-source.stl";
    const auto second_path = temporary.path / "second-source.obj";
    write_file(first_path, "first source bytes");
    write_file(second_path, "second source bytes");
    auto first_transform = orca::web::ModelTransform{};
    first_transform.x_mm = 25.0;
    auto second_transform = orca::web::ModelTransform{};
    second_transform.scale = 2.0;

    const std::vector<orca::web::RestoredModelSource> verified_sources{
        {first_path, "first.stl", "model/stl", std::filesystem::file_size(first_path), first_transform, 0,
         {{"First body", 1, true, false, {{"First part", "normal_part", true}}}}},
        {second_path, "second.obj", "model/obj", std::filesystem::file_size(second_path), second_transform},
    };
    std::vector<orca::web::RestoredModelSource> bad_sources{verified_sources};
    bad_sources[0].bytes += 1;
    CHECK_FALSE(store.replace_model_with_restored(project_model.model->id, bad_sources).has_value());
    CHECK(store.models().size() == 1);

    const auto restored = store.replace_model_with_restored(project_model.model->id, verified_sources);
    REQUIRE(restored.has_value());
    REQUIRE(restored->size() == 2);
    CHECK(store.models().size() == 2);
    CHECK((*restored)[0].client_name == "first.stl");
    CHECK((*restored)[0].transform.x_mm == 25.0);
    REQUIRE((*restored)[0].objects.size() == 1);
    CHECK((*restored)[0].objects.front().name == "First body");
    CHECK_FALSE((*restored)[0].objects.front().printable);
    CHECK((*restored)[0].structure_resolved);
    CHECK((*restored)[1].client_name == "second.obj");
    CHECK((*restored)[1].transform.scale == 2.0);
    CHECK_FALSE(std::filesystem::exists(first_path));
    CHECK_FALSE(std::filesystem::exists(second_path));
    CHECK(std::filesystem::exists(project_model.model->stored_path));

    REQUIRE(store.undo());
    REQUIRE(store.models().size() == 1);
    CHECK(store.models().front().id == project_model.model->id);
    REQUIRE(store.redo());
    CHECK(store.models().size() == 2);
}

TEST_CASE("Several models can be removed as one undoable action", "[WebGUI]")
{
    TemporaryDirectory temporary;
    const auto          upload = temporary.path / "upload.spool";
    write_file(upload, "model bytes");
    orca::web::SessionStore store(temporary.path / "session");
    const auto first = store.import_file(upload, "first.stl");
    const auto second = store.import_file(upload, "second.stl");
    const auto third = store.import_file(upload, "third.stl");
    REQUIRE(first.ok());
    REQUIRE(second.ok());
    REQUIRE(third.ok());

    REQUIRE(store.remove_models({first.model->id, third.model->id, third.model->id}));
    auto models = store.models();
    REQUIRE(models.size() == 1);
    CHECK(models.front().id == second.model->id);
    CHECK(std::filesystem::exists(first.model->stored_path));
    CHECK(std::filesystem::exists(third.model->stored_path));

    REQUIRE(store.undo());
    CHECK(store.models().size() == 3);
    REQUIRE(store.redo());
    CHECK(store.models().size() == 1);
    CHECK_FALSE(store.remove_models({999}));
    CHECK_FALSE(store.remove_models({}));
}

TEST_CASE("Profile and override changes support undo and redo", "[WebGUI]")
{
    orca::web::ProjectSettings settings;
    CHECK(settings.revision() == 0);
    orca::web::ProfileSelection initial{"Printer A", "Process A", "PLA", "Vendor", {}, {}, {}, {}};
    settings.set(initial);
    CHECK(settings.revision() == 1);
    settings.set(initial);
    CHECK(settings.revision() == 1);
    auto changed = initial;
    changed.process = "Process B";
    changed.overrides["layer_height"] = "0.24";
    changed.native_overrides["fuzzy_skin_thickness"] = "0.35";
    settings.commit(changed);
    CHECK(settings.revision() == 2);

    REQUIRE(settings.undo());
    CHECK(settings.revision() == 3);
    CHECK(settings.snapshot().process == "Process A");
    CHECK(settings.snapshot().overrides.empty());
    CHECK(settings.snapshot().native_overrides.empty());
    REQUIRE(settings.redo());
    CHECK(settings.revision() == 4);
    CHECK(settings.snapshot().process == "Process B");
    CHECK(settings.snapshot().overrides.at("layer_height") == "0.24");
    CHECK(settings.snapshot().native_overrides.at("fuzzy_skin_thickness") == "0.35");

    settings.clear_history();
    CHECK(settings.revision() == 4);
    CHECK_FALSE(settings.can_undo());
    CHECK_FALSE(settings.can_redo());
}

TEST_CASE("Filament slots preserve order and an explicit extruder map", "[WebGUI]")
{
    orca::web::ProfileSelection selection;
    selection.filament = "PLA";
    selection.additional_filaments = {"PETG", "PLA"};
    const auto filaments = orca::web::selected_filaments(selection);
    CHECK(filaments == std::vector<std::string>({"PLA", "PETG", "PLA"}));
    CHECK(orca::web::normalized_filament_map(selection) == std::vector<std::uint32_t>({1, 1, 1}));

    selection.filament_map = {1, 2, 1};
    CHECK(orca::web::normalized_filament_map(selection) == std::vector<std::uint32_t>({1, 2, 1}));
    selection.additional_filaments.push_back("");
    CHECK(orca::web::selected_filaments(selection) == filaments);
    selection.filament_overrides.resize(3);
    selection.filament_overrides[0]["nozzle_temperature"] = "210";
    selection.filament_overrides[1]["filament_flow_ratio"] = "0.95";
    selection.filament_overrides[2]["fan_max_speed"] = "80";

    orca::web::ProjectSettings settings;
    settings.set(selection);
    CHECK(settings.revision() == 1);
    settings.set(selection);
    CHECK(settings.revision() == 1);
    auto changed = selection;
    changed.additional_filaments = {"PETG"};
    changed.filament_map = {2, 1};
    changed.filament_overrides.resize(2);
    changed.filament_overrides[0]["nozzle_temperature"] = "215";
    settings.commit(changed);
    CHECK(settings.revision() == 2);
    REQUIRE(settings.undo());
    CHECK(settings.snapshot().additional_filaments == selection.additional_filaments);
    CHECK(settings.snapshot().filament_map == selection.filament_map);
    CHECK(settings.snapshot().filament_overrides == selection.filament_overrides);
    REQUIRE(settings.redo());
    CHECK(settings.snapshot().additional_filaments == changed.additional_filaments);
    CHECK(settings.snapshot().filament_map == changed.filament_map);
    CHECK(settings.snapshot().filament_overrides == changed.filament_overrides);
}

TEST_CASE("Named override sets can be saved, applied, replaced, and removed", "[WebGUI]")
{
    orca::web::ProjectSettings settings;
    orca::web::ProfileSelection selection{"Printer", "Process", "PLA", "Vendor", {}, {}, {}, {}};
    selection.overrides["layer_height"] = "0.24";
    selection.overrides["wall_loops"] = "4";
    selection.native_overrides["fuzzy_skin_thickness"] = "0.3";
    settings.set(selection);

    CHECK(settings.save_set("   ").empty());
    CHECK(settings.save_set("  Fine draft  ") == "Fine draft");
    CHECK(settings.saved_sets().size() == 1);
    CHECK(settings.saved_sets().front().name == "Fine draft");

    selection.overrides["layer_height"] = "0.16";
    selection.native_overrides["fuzzy_skin_thickness"] = "0.4";
    settings.set(selection);
    CHECK(settings.save_set("Fine draft") == "Fine draft");
    CHECK(settings.saved_sets().size() == 1);
    auto working = settings.snapshot();
    working.overrides["layer_height"] = "0.12";
    working.native_overrides["fuzzy_skin_thickness"] = "0.1";
    CHECK(settings.apply_set("Fine draft", working));
    CHECK(working.overrides.at("layer_height") == "0.16");
    CHECK(working.native_overrides.at("fuzzy_skin_thickness") == "0.4");
    CHECK(settings.apply_set("Fine draft", working));
    CHECK(settings.remove_set("Fine draft"));
    CHECK(settings.saved_sets().empty());
    CHECK_FALSE(settings.remove_set("Fine draft"));

    std::string controlled = "  Imported\nname";
    controlled.push_back('\0');
    controlled += "suffix  ";
    CHECK(settings.save_set(std::move(controlled)) == "Imported name suffix");
}

TEST_CASE("filament_colour override validates and normalizes hex colors", "[WebGUI]")
{
    orca::web::PrintOverrideInput valid_lower;
    valid_lower.filament_colour = "  #a1b2c3  ";
    const auto parsed_lower = orca::web::parse_print_overrides(valid_lower);
    REQUIRE(parsed_lower.ok);
    CHECK(parsed_lower.values.at("filament_colour") == "#A1B2C3");

    orca::web::PrintOverrideInput valid_bare;
    valid_bare.filament_colour = "00ff88";
    const auto parsed_bare = orca::web::parse_print_overrides(valid_bare);
    REQUIRE(parsed_bare.ok);
    CHECK(parsed_bare.values.at("filament_colour") == "#00FF88");

    orca::web::PrintOverrideInput invalid_short;
    invalid_short.filament_colour = "#FFF";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_short).ok);

    orca::web::PrintOverrideInput invalid_chars;
    invalid_chars.filament_colour = "#GGGGGG";
    CHECK_FALSE(orca::web::parse_print_overrides(invalid_chars).ok);
}

TEST_CASE("Flashforge endpoint normalization accepts bare IP addresses", "[WebGUI]")
{
    const auto bare = orca::web::normalize_printer_endpoint("192.168.1.50", orca::web::PrinterHostType::flashforge);
    REQUIRE(bare.valid);
    CHECK(bare.endpoint == "http://192.168.1.50");

    const auto with_scheme = orca::web::normalize_printer_endpoint("http://192.168.1.50/", orca::web::PrinterHostType::flashforge);
    REQUIRE(with_scheme.valid);
    CHECK(with_scheme.endpoint == "http://192.168.1.50");
}

TEST_CASE("SharedServerConfig persists setup, default profile, and printer connection", "[WebGUI]")
{
    const auto path = std::filesystem::temp_directory_path() / "orcawebui-shared-cfg-test.conf";
    std::error_code ec;
    std::filesystem::remove(path, ec);

    orca::web::ProfileSelection prof;
    prof.vendor = "Flashforge";
    prof.printer = "Flashforge AD5X 0.4 nozzle";
    prof.process = "0.20mm Standard @Flashforge AD5X 0.4 nozzle";
    prof.filament = "Generic PLA @Flashforge";
    prof.additional_filaments = {"Generic PETG @Flashforge"};
    prof.filament_map = {1, 2};
    prof.filament_overrides.resize(2);
    prof.filament_overrides[0]["filament_colour"] = "#FF0000";
    orca::web::save_shared_default_profile(prof, true, path);

    orca::web::PrinterConnection conn;
    conn.host = orca::web::PrinterHostType::flashforge;
    conn.endpoint = "http://192.168.1.50";
    conn.serial_number = "SN12345";
    conn.api_key = "access-code";
    orca::web::save_shared_printer_connection(conn, path);

    const auto loaded = orca::web::load_shared_server_config(path);
    CHECK(loaded.setup_completed);
    REQUIRE(loaded.has_profile);
    CHECK(loaded.default_profile.vendor == "Flashforge");
    CHECK(loaded.default_profile.printer == "Flashforge AD5X 0.4 nozzle");
    CHECK(loaded.default_profile.additional_filaments == std::vector<std::string>{"Generic PETG @Flashforge"});
    REQUIRE(loaded.default_profile.filament_overrides.size() == 2);
    CHECK(loaded.default_profile.filament_overrides[0].at("filament_colour") == "#FF0000");
    REQUIRE(loaded.has_printer_connection);
    CHECK(loaded.printer_connection.host == orca::web::PrinterHostType::flashforge);
    CHECK(loaded.printer_connection.endpoint == "http://192.168.1.50");
    CHECK(loaded.printer_connection.serial_number == "SN12345");
    CHECK(loaded.printer_connection.api_key == "access-code");

    std::filesystem::remove(path, ec);
}
