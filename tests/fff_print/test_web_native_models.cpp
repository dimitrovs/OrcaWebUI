#include "test_helpers.hpp"

#include "engine/ModelArrangeJob.hpp"
#include "engine/ModelBooleanJob.hpp"
#include "engine/ModelCutJob.hpp"
#include "engine/ModelPaintJob.hpp"
#include "engine/ModelPreviewJob.hpp"
#include "engine/ModelRepairJob.hpp"
#include "engine/ModelReplaceJob.hpp"
#include "engine/ModelSimplifyJob.hpp"
#include "engine/ModelSplitJob.hpp"
#include "engine/ModelTransformEngine.hpp"
#include "engine/ProfileCatalog.hpp"
#include "engine/SliceJob.hpp"
#include "engine/TextEmbossJob.hpp"

#include <libslic3r/Format/STL.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/TextureDisplacement.hpp>
#include <libslic3r/TriangleMesh.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <future>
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
               ("orcaslicer-web-model-test-" + std::to_string(next.fetch_add(1)));
        std::filesystem::create_directories(path);
    }

    ~TemporaryDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }

    std::filesystem::path path;
};

template<typename Result, typename Starter>
Result run_job(Starter&& starter)
{
    std::promise<Result> completion;
    auto future = completion.get_future();
    REQUIRE(starter([&completion](Result result) { completion.set_value(std::move(result)); }));
    REQUIRE(future.wait_for(std::chrono::seconds(60)) == std::future_status::ready);
    return future.get();
}

void store_cube(const std::filesystem::path& path, double size, float offset_x = 0.0f,
                float offset_y = 0.0f, float offset_z = 0.0f)
{
    Slic3r::TriangleMesh mesh = Slic3r::Test::cube(size);
    if (offset_x != 0.0f || offset_y != 0.0f || offset_z != 0.0f)
        mesh.translate({offset_x, offset_y, offset_z});
    REQUIRE(Slic3r::store_stl(path.string().c_str(), &mesh, true));
}

orca::web::ModelFile model_file(std::uint64_t id, const char* name, const std::filesystem::path& path,
                                std::uint64_t plate_id = 1)
{
    orca::web::ModelFile file;
    file.id = id;
    file.client_name = name;
    file.media_type = "model/stl";
    file.stored_path = path;
    file.size_bytes = std::filesystem::file_size(path);
    file.plate_id = plate_id;
    return file;
}

Slic3r::Model load_native_model(const std::filesystem::path& path)
{
    return Slic3r::Model::read_from_file(
        path.string(), nullptr, nullptr,
        Slic3r::LoadStrategy::LoadModel | Slic3r::LoadStrategy::AddDefaultInstances);
}

} // namespace

TEST_CASE("Native text emboss creates an editable native text object", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::TextEmbossJob::available());
    const std::vector<orca::web::TextEmbossFont> fonts = orca::web::TextEmbossJob::fonts();
    REQUIRE_FALSE(fonts.empty());
    const auto font = std::find_if(fonts.begin(), fonts.end(), [](const orca::web::TextEmbossFont& option) {
        return option.id == "sarabun-medium";
    });
    REQUIRE(font != fonts.end());

    TemporaryDirectory temporary;
    orca::web::TextEmbossRequest request;
    request.text = "Orca Web";
    request.font_id = font->id;
    request.height_mm = 12.0;
    request.depth_mm = 1.6;
    request.rotation_z_degrees = 15.0;
    request.place_x_mm = 100.0;
    request.place_y_mm = 80.0;

    orca::web::TextEmbossJob job;
    const auto result = run_job<orca::web::TextEmbossResult>([&](auto complete) {
        return job.start(request, temporary.path, "text-test", std::move(complete));
    });
    INFO(result.error);
    REQUIRE(result.success);
    CHECK(result.bytes > 0);
    CHECK(std::filesystem::file_size(result.path) == result.bytes);

    Slic3r::Model native = load_native_model(result.path);
    REQUIRE(native.objects.size() == 1);
    Slic3r::ModelObject* object = native.objects.front();
    REQUIRE(object->volumes.size() == 1);
    REQUIRE(object->instances.size() == 1);
    Slic3r::ModelVolume* volume = object->volumes.front();
    REQUIRE(volume->is_text());
    REQUIRE(volume->text_configuration.has_value());
    CHECK(volume->text_configuration->text == "Orca Web");
    CHECK(volume->text_configuration->style.prop.size_in_mm == 12.0f);
    REQUIRE(volume->emboss_shape.has_value());
    CHECK(std::abs(volume->emboss_shape->projection.depth - 1.6) < 0.01);
    CHECK_FALSE(volume->mesh().its.indices.empty());

    const Slic3r::BoundingBoxf3 bounds = volume->mesh().bounding_box();
    CHECK(bounds.size().x() > 20.0);
    CHECK(std::abs(bounds.size().z() - 1.6) < 0.05);
    const Slic3r::Transform3d world = object->instances.front()->get_matrix() * volume->get_matrix();
    const Slic3r::Vec3d world_center = world * bounds.center();
    CHECK(std::abs(world_center.x() - request.place_x_mm) < 0.25);
    CHECK(std::abs(world_center.y() - request.place_y_mm) < 0.25);
    const Slic3r::BoundingBoxf3 world_bounds = volume->mesh().transformed_bounding_box(world);
    CHECK(std::abs(world_bounds.min.z()) < 0.05);

    orca::web::ModelFile generated = model_file(18, result.client_name.c_str(), result.path);
    orca::web::ModelPreviewJob preview_job;
    const auto preview = run_job<orca::web::ModelPreviewResult>([&](auto complete) {
        return preview_job.start({generated}, std::move(complete));
    });
    INFO(preview.error);
    REQUIRE(preview.success);
    CHECK_FALSE(preview.data.triangle_sources.empty());

    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const orca::web::ProfileSelection profiles = orca::web::default_profile_selection(catalog);
    orca::web::SliceJob slice_job;
    const auto sliced = run_job<orca::web::SliceResult>([&](auto complete) {
        return slice_job.start({generated}, temporary.path / "text.gcode", profiles, {}, std::move(complete));
    });
    INFO(sliced.error);
    REQUIRE(sliced.success);
    CHECK(sliced.statistics.gcode_bytes > 0);
}

TEST_CASE("Native text emboss raises and engraves the selected face", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::TextEmbossJob::available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "surface-text.stl", 20.0);
    const orca::web::ModelFile input =
        model_file(19, "surface-text.stl", temporary.path / "surface-text.stl");

    Slic3r::Model native = load_native_model(input.stored_path);
    REQUIRE(native.objects.size() == 1);
    Slic3r::ModelObject* object = native.objects.front();
    REQUIRE(object->instances.size() == 1);
    REQUIRE(object->volumes.size() == 1);
    Slic3r::ModelVolume* base_volume = object->volumes.front();
    const Slic3r::Transform3d base_world =
        object->instances.front()->get_matrix() * base_volume->get_matrix();
    const Slic3r::BoundingBoxf3 base_bounds =
        base_volume->mesh().transformed_bounding_box(base_world);
    const Slic3r::Vec3d surface_position(base_bounds.center().x(), base_bounds.center().y(),
                                         base_bounds.max.z());

    orca::web::TextEmbossRequest request;
    request.text = "TOP";
    request.font_id = "sarabun-medium";
    request.height_mm = 6.0;
    request.depth_mm = 1.2;
    request.model_id = input.id;
    request.object_index = 0;
    request.instance_index = 0;
    request.surface_position = {surface_position.x(), surface_position.y(), surface_position.z()};
    request.surface_normal = {0.0, 0.0, 1.0};

    request.placement = orca::web::TextEmbossPlacement::raised_surface;
    orca::web::TextEmbossJob raised_job;
    const auto raised = run_job<orca::web::TextEmbossResult>([&](auto complete) {
        return raised_job.start(request, input, temporary.path, "raised-text", std::move(complete));
    });
    INFO(raised.error);
    REQUIRE(raised.success);
    REQUIRE(raised.derived_model);
    CHECK(raised.model_id == input.id);
    Slic3r::Model raised_model = load_native_model(raised.path);
    REQUIRE(raised_model.objects.size() == 1);
    Slic3r::ModelObject* raised_object = raised_model.objects.front();
    REQUIRE(raised_object->volumes.size() == 2);
    const auto raised_text = std::find_if(raised_object->volumes.begin(), raised_object->volumes.end(),
                                          [](const Slic3r::ModelVolume* volume) {
                                              return volume != nullptr && volume->is_text();
                                          });
    REQUIRE(raised_text != raised_object->volumes.end());
    CHECK((*raised_text)->type() == Slic3r::ModelVolumeType::MODEL_PART);
    CHECK((*raised_text)->text_configuration->text == "TOP");
    const Slic3r::Transform3d raised_world =
        raised_object->instances.front()->get_matrix() * (*raised_text)->get_matrix();
    const Slic3r::BoundingBoxf3 raised_bounds =
        (*raised_text)->mesh().transformed_bounding_box(raised_world);
    CHECK(std::abs(raised_bounds.min.z() - base_bounds.max.z()) < 0.05);
    CHECK(raised_bounds.max.z() > base_bounds.max.z() + 1.0);

    request.text = "CUT";
    request.placement = orca::web::TextEmbossPlacement::engraved_surface;
    orca::web::TextEmbossJob engraved_job;
    const auto engraved = run_job<orca::web::TextEmbossResult>([&](auto complete) {
        return engraved_job.start(request, input, temporary.path, "engraved-text", std::move(complete));
    });
    INFO(engraved.error);
    REQUIRE(engraved.success);
    Slic3r::Model engraved_model = load_native_model(engraved.path);
    REQUIRE(engraved_model.objects.size() == 1);
    Slic3r::ModelObject* engraved_object = engraved_model.objects.front();
    REQUIRE(engraved_object->volumes.size() == 2);
    const auto engraved_text = std::find_if(
        engraved_object->volumes.begin(), engraved_object->volumes.end(),
        [](const Slic3r::ModelVolume* volume) { return volume != nullptr && volume->is_text(); });
    REQUIRE(engraved_text != engraved_object->volumes.end());
    CHECK((*engraved_text)->type() == Slic3r::ModelVolumeType::NEGATIVE_VOLUME);
    const Slic3r::Transform3d engraved_world =
        engraved_object->instances.front()->get_matrix() * (*engraved_text)->get_matrix();
    const Slic3r::BoundingBoxf3 engraved_bounds =
        (*engraved_text)->mesh().transformed_bounding_box(engraved_world);
    CHECK(engraved_bounds.max.z() - base_bounds.max.z() < 0.05);
    CHECK(engraved_bounds.min.z() < base_bounds.max.z() - 1.0);
}

TEST_CASE("Native arrangement places two real models on the selected plate", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelArrangeJob::available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "first.stl", 10.0);
    store_cube(temporary.path / "second.stl", 10.0);
    const orca::web::ModelFile first =
        model_file(1, "first.stl", temporary.path / "first.stl");
    const orca::web::ModelFile second =
        model_file(2, "second.stl", temporary.path / "second.stl");

    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    orca::web::ModelArrangeRequest request;
    request.plate_id = 1;
    request.model_ids = {1, 2};
    request.profiles = orca::web::default_profile_selection(catalog);

    orca::web::ModelArrangeJob job;
    const auto result = run_job<orca::web::ModelArrangeResult>(
        [&](auto complete) { return job.start({first, second}, request, std::move(complete)); });
    INFO(result.error);
    REQUIRE(result.success);
    REQUIRE(result.placements.size() == 2);
    CHECK(std::all_of(result.placements.begin(), result.placements.end(), [](const auto& placement) {
        return placement.model_id == 1 || placement.model_id == 2;
    }));
    CHECK(std::any_of(result.placements.begin(), result.placements.end(), [](const auto& placement) {
        return std::isfinite(placement.offset_x_mm) && std::isfinite(placement.offset_y_mm);
    }));
}

TEST_CASE("Native fill bed repeats a real model across the selected plate", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelArrangeJob::available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "fill-copy.stl", 25.0);
    const orca::web::ModelFile input =
        model_file(11, "fill-copy.stl", temporary.path / "fill-copy.stl");

    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    orca::web::ModelFillBedRequest request;
    request.plate_id = 1;
    request.template_model_id = input.id;
    request.profiles = orca::web::default_profile_selection(catalog);

    orca::web::ModelArrangeJob job;
    const auto result = run_job<orca::web::ModelFillBedResult>([&](auto complete) {
        return job.start_fill_bed({input}, request, std::move(complete));
    });
    INFO(result.error);
    REQUIRE(result.success);
    REQUIRE(result.copies.size() >= 4);
    CHECK(result.copies.size() <= 1024);
    CHECK(std::all_of(result.copies.begin(), result.copies.end(), [&](const auto& placement) {
        return placement.model_id == input.id && placement.object_index == 0 &&
               std::isfinite(placement.offset_x_mm) && std::isfinite(placement.offset_y_mm) &&
               std::isfinite(placement.rotation_z_degrees);
    }));
    CHECK(std::any_of(result.copies.begin(), result.copies.end(), [](const auto& placement) {
        return std::abs(placement.offset_x_mm) > 0.1 || std::abs(placement.offset_y_mm) > 0.1;
    }));

    orca::web::ModelFile expanded = input;
    orca::web::ModelObjectState object;
    object.name = "fill-copy";
    object.instances.push_back({true, true});
    for (const auto& placement : result.copies)
        object.instances.push_back({true, true, placement.offset_x_mm, placement.offset_y_mm,
                                    placement.rotation_z_degrees});
    object.instance_count = static_cast<std::uint32_t>(object.instances.size());
    expanded.objects = {object};

    Slic3r::Model native = load_native_model(input.stored_path);
    orca::web::detail::apply_model_structure(native, expanded);
    REQUIRE(native.objects.size() == 1);
    REQUIRE(native.objects.front() != nullptr);
    CHECK(native.objects.front()->instances.size() == result.copies.size() + 1);
    CHECK(std::all_of(native.objects.front()->instances.begin(),
                      native.objects.front()->instances.end(),
                      [](const Slic3r::ModelInstance* instance) {
                          return instance != nullptr && instance->printable;
                      }));

    orca::web::ModelFile sliced = input;
    orca::web::ModelObjectState sliced_object;
    sliced_object.name = "fill-copy";
    sliced_object.instances.push_back({true, true});
    const std::size_t bounded_copies = std::min<std::size_t>(4, result.copies.size());
    for (std::size_t index = 0; index < bounded_copies; ++index) {
        const auto& placement = result.copies[index];
        sliced_object.instances.push_back({true, true, placement.offset_x_mm, placement.offset_y_mm,
                                           placement.rotation_z_degrees});
    }
    sliced_object.instance_count = static_cast<std::uint32_t>(sliced_object.instances.size());
    sliced.objects = {std::move(sliced_object)};
    orca::web::SliceJob slice_job;
    const auto sliced_result = run_job<orca::web::SliceResult>([&](auto complete) {
        return slice_job.start({sliced}, temporary.path / "filled.gcode", request.profiles, {},
                               std::move(complete));
    });
    INFO(sliced_result.error);
    REQUIRE(sliced_result.success);
    CHECK(sliced_result.statistics.gcode_bytes > 0);
}

TEST_CASE("Native plane cutting writes loadable pieces that can be sliced", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelCutJob::available());
    REQUIRE(orca::web::SliceJob::slicing_available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "cube.stl", 10.0);
    const orca::web::ModelFile input = model_file(3, "cube.stl", temporary.path / "cube.stl");

    orca::web::ModelCutRequest request;
    request.model_id = input.id;
    request.axis = orca::web::ModelCutAxis::z;
    request.position = 0.5;
    request.keep_upper = true;
    request.keep_lower = true;

    orca::web::ModelCutJob cut_job;
    const auto cut = run_job<orca::web::ModelCutResult>([&](auto complete) {
        return cut_job.start(input, request, temporary.path / "cut", "native-cut", std::move(complete));
    });
    INFO(cut.error);
    REQUIRE(cut.success);
    REQUIRE(cut.outputs.size() == 2);
    for (const auto& output : cut.outputs) {
        REQUIRE(std::filesystem::file_size(output.path) > 0);
        const Slic3r::Model model = load_native_model(output.path);
        REQUIRE(model.objects.size() == 1);
        CHECK_FALSE(model.objects.front()->volumes.empty());
        const double height = model.objects.front()->raw_mesh_bounding_box().size().z();
        CHECK(std::abs(height - 5.0) < 0.05);
    }

    const orca::web::ProfileCatalog& catalog = orca::web::load_profile_catalog();
    REQUIRE(catalog.available());
    const orca::web::ModelFile cut_model =
        model_file(4, cut.outputs.front().client_name.c_str(), cut.outputs.front().path);
    const auto profiles = orca::web::default_profile_selection(catalog);
    orca::web::SliceJob slice_job;
    const auto sliced = run_job<orca::web::SliceResult>([&](auto complete) {
        return slice_job.start({cut_model}, temporary.path / "cut.gcode", profiles, {}, std::move(complete));
    });
    INFO(sliced.error);
    REQUIRE(sliced.success);
    CHECK(sliced.statistics.gcode_bytes > 0);
    CHECK(std::filesystem::file_size(sliced.gcode_path) > 0);
}

TEST_CASE("Native facet painting persists support paint and preview metadata", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelPaintJob::available());
    REQUIRE(orca::web::ModelPreviewJob::available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "paint.stl", 20.0);
    const orca::web::ModelFile input =
        model_file(12, "paint.stl", temporary.path / "paint.stl");

    Slic3r::Model native = load_native_model(input.stored_path);
    REQUIRE(native.objects.size() == 1);
    REQUIRE(native.objects.front()->volumes.size() == 1);
    REQUIRE(native.objects.front()->instances.size() == 1);
    Slic3r::ModelVolume* volume = native.objects.front()->volumes.front();
    REQUIRE(volume->mesh().its.indices.size() >= 2);
    const auto& triangle = volume->mesh().its.indices.front();
    const Slic3r::Vec3d local_hit =
        (volume->mesh().its.vertices[triangle[0]].cast<double>() +
         volume->mesh().its.vertices[triangle[1]].cast<double>() +
         volume->mesh().its.vertices[triangle[2]].cast<double>()) /
        3.0;
    const Slic3r::Transform3d world_matrix =
        native.objects.front()->instances.front()->get_matrix() * volume->get_matrix();
    const Slic3r::Vec3d world_hit = world_matrix * local_hit;

    orca::web::ModelPaintRequest request;
    request.model_id = input.id;
    request.object_index = 0;
    request.instance_index = 0;
    request.part_index = 0;
    request.triangle_index = 0;
    request.hit_position = {world_hit.x(), world_hit.y(), world_hit.z()};
    request.kind = orca::web::ModelPaintKind::support;
    request.paint_state = 1;
    request.fill_angle_degrees = 30.0f;

    orca::web::ModelPaintJob paint_job;
    const auto painted = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return paint_job.start(input, request, temporary.path, "native-paint", std::move(complete));
    });
    INFO(painted.error);
    REQUIRE(painted.success);
    REQUIRE(painted.modified);
    REQUIRE(painted.bytes > 0);
    REQUIRE(std::filesystem::file_size(painted.path) > 0);

    Slic3r::Model painted_native = load_native_model(painted.path);
    REQUIRE(painted_native.objects.size() == 1);
    REQUIRE(painted_native.objects.front()->volumes.size() == 1);
    Slic3r::ModelVolume* painted_volume = painted_native.objects.front()->volumes.front();
    CHECK_FALSE(painted_volume->supported_facets.empty());
    CHECK(painted_volume->supported_facets.has_facets(*painted_volume,
                                                      Slic3r::EnforcerBlockerType::ENFORCER));
    CHECK_FALSE(painted_volume->supported_facets
                    .get_facets(*painted_volume, Slic3r::EnforcerBlockerType::ENFORCER)
                    .indices.empty());

    const orca::web::ModelFile painted_input =
        model_file(13, painted.client_name.c_str(), painted.path);
    orca::web::ModelPreviewJob preview_job;
    const auto preview = run_job<orca::web::ModelPreviewResult>([&](auto complete) {
        return preview_job.start({painted_input}, std::move(complete));
    });
    INFO(preview.error);
    REQUIRE(preview.success);
    CHECK_FALSE(preview.data.triangle_sources.empty());
    REQUIRE_FALSE(preview.data.paint_ranges.empty());
    CHECK(std::any_of(preview.data.paint_ranges.begin(), preview.data.paint_ranges.end(),
                      [](const orca::web::ModelPreviewPaintRange& range) {
                          return range.kind == orca::web::ModelPaintKind::support &&
                                 range.paint_state == 1 && range.vertex_count > 0;
                      }));

    const auto painted_triangle = painted_volume->mesh().its.indices.front();
    const Slic3r::Vec3d painted_local_hit =
        (painted_volume->mesh().its.vertices[painted_triangle[0]].cast<double>() +
         painted_volume->mesh().its.vertices[painted_triangle[1]].cast<double>() +
         painted_volume->mesh().its.vertices[painted_triangle[2]].cast<double>()) /
        3.0;
    const Slic3r::Transform3d painted_world =
        painted_native.objects.front()->instances.front()->get_matrix() * painted_volume->get_matrix();
    const Slic3r::Vec3d painted_world_hit = painted_world * painted_local_hit;
    request.model_id = painted_input.id;
    request.hit_position = {painted_world_hit.x(), painted_world_hit.y(), painted_world_hit.z()};
    orca::web::ModelPaintJob repeat_job;
    const auto repeated = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return repeat_job.start(painted_input, request, temporary.path, "native-paint-repeat",
                                std::move(complete));
    });
    INFO(repeated.error);
    REQUIRE(repeated.success);
    CHECK_FALSE(repeated.modified);

    const auto fuzzy_triangle = painted_volume->mesh().its.indices[2];
    const Slic3r::Vec3d fuzzy_local_hit =
        (painted_volume->mesh().its.vertices[fuzzy_triangle[0]].cast<double>() +
         painted_volume->mesh().its.vertices[fuzzy_triangle[1]].cast<double>() +
         painted_volume->mesh().its.vertices[fuzzy_triangle[2]].cast<double>()) /
        3.0;
    const Slic3r::Vec3d fuzzy_world_hit = painted_world * fuzzy_local_hit;
    request.model_id = painted_input.id;
    request.triangle_index = 2;
    request.hit_position = {fuzzy_world_hit.x(), fuzzy_world_hit.y(), fuzzy_world_hit.z()};
    request.kind = orca::web::ModelPaintKind::fuzzy_skin;
    request.paint_state = 1;
    orca::web::ModelPaintJob fuzzy_job;
    const auto fuzzy = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return fuzzy_job.start(painted_input, request, temporary.path, "native-paint-fuzzy",
                               std::move(complete));
    });
    INFO(fuzzy.error);
    REQUIRE(fuzzy.success);
    REQUIRE(fuzzy.modified);
    Slic3r::Model fuzzy_native = load_native_model(fuzzy.path);
    REQUIRE(fuzzy_native.objects.front()->volumes.size() == 1);
    Slic3r::ModelVolume* fuzzy_volume = fuzzy_native.objects.front()->volumes.front();
    CHECK(fuzzy_volume->fuzzy_skin_facets.has_facets(*fuzzy_volume,
                                                     Slic3r::EnforcerBlockerType::FUZZY_SKIN));
    CHECK_FALSE(fuzzy_volume->supported_facets.empty());
}

TEST_CASE("Native brush painting applies a stroke across a real model", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelPaintJob::available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "brush.stl", 20.0);
    const orca::web::ModelFile input =
        model_file(14, "brush.stl", temporary.path / "brush.stl");

    Slic3r::Model native = load_native_model(input.stored_path);
    REQUIRE(native.objects.size() == 1);
    REQUIRE(native.objects.front()->volumes.size() == 1);
    Slic3r::ModelVolume* volume = native.objects.front()->volumes.front();
    const Slic3r::Transform3d world =
        native.objects.front()->instances.front()->get_matrix() * volume->get_matrix();
    const Slic3r::Vec3d camera = world * Slic3r::Vec3d(10.0, 10.0, 100.0);

    std::vector<std::size_t> top_triangles;
    for (std::size_t index = 0; index < volume->mesh().its.indices.size() && top_triangles.size() < 2;
         ++index) {
        const auto& triangle = volume->mesh().its.indices[index];
        const Slic3r::Vec3f normal =
            (volume->mesh().its.vertices[triangle[1]] - volume->mesh().its.vertices[triangle[0]])
                .cross(volume->mesh().its.vertices[triangle[2]] - volume->mesh().its.vertices[triangle[0]]);
        if (normal.norm() > 0.0f && normal.normalized().z() > 0.9f)
            top_triangles.push_back(index);
    }
    REQUIRE(top_triangles.size() == 2);

    orca::web::ModelPaintRequest request;
    request.model_id = input.id;
    request.kind = orca::web::ModelPaintKind::support;
    request.mode = orca::web::ModelPaintMode::brush;
    request.paint_state = 1;
    request.brush_radius_mm = 4.0f;
    for (const std::size_t triangle_index : top_triangles) {
        const auto& triangle = volume->mesh().its.indices[triangle_index];
        const Slic3r::Vec3d centroid =
            (volume->mesh().its.vertices[triangle[0]].cast<double>() +
             volume->mesh().its.vertices[triangle[1]].cast<double>() +
             volume->mesh().its.vertices[triangle[2]].cast<double>()) /
            3.0;
        const Slic3r::Vec3d world_hit = world * centroid;
        request.samples.push_back({0, 0, 0, triangle_index,
                                   {world_hit.x(), world_hit.y(), world_hit.z()},
                                   {camera.x(), camera.y(), camera.z()}});
    }

    orca::web::ModelPaintJob job;
    const auto result = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return job.start(input, request, temporary.path, "native-brush", std::move(complete));
    });
    INFO(result.error);
    REQUIRE(result.success);
    REQUIRE(result.modified);
    Slic3r::Model painted = load_native_model(result.path);
    Slic3r::ModelVolume* painted_volume = painted.objects.front()->volumes.front();
    CHECK(painted_volume->supported_facets.has_facets(*painted_volume,
                                                      Slic3r::EnforcerBlockerType::ENFORCER));
    CHECK_FALSE(painted_volume->supported_facets
                    .get_facets(*painted_volume, Slic3r::EnforcerBlockerType::ENFORCER)
                    .indices.empty());
}

TEST_CASE("Native capsule brush connects distant stroke samples", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelPaintJob::available());
    TemporaryDirectory temporary;
    Slic3r::TriangleMesh refined = Slic3r::Test::cube(40.0);
    refined.its = Slic3r::subdivide_mesh_uniform(refined.its, 5.0f, 6);
    const auto model_path = temporary.path / "capsule.stl";
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &refined, true));
    const orca::web::ModelFile input = model_file(16, "capsule.stl", model_path);

    Slic3r::Model native = load_native_model(input.stored_path);
    REQUIRE(native.objects.size() == 1);
    Slic3r::ModelObject* object = native.objects.front();
    REQUIRE(object->volumes.size() == 1);
    Slic3r::ModelVolume* volume = object->volumes.front();
    const Slic3r::Transform3d world = object->instances.front()->get_matrix() * volume->get_matrix();

    Slic3r::Vec3d minimum = volume->mesh().its.vertices.front().cast<double>();
    Slic3r::Vec3d maximum = minimum;
    for (const Slic3r::Vec3f& vertex : volume->mesh().its.vertices) {
        minimum = minimum.cwiseMin(vertex.cast<double>());
        maximum = maximum.cwiseMax(vertex.cast<double>());
    }

    struct TopTriangle
    {
        std::size_t index{0};
        Slic3r::Vec3d centroid{0.0, 0.0, 0.0};
    };
    std::vector<TopTriangle> top_triangles;
    for (std::size_t index = 0; index < volume->mesh().its.indices.size(); ++index) {
        const auto& triangle = volume->mesh().its.indices[index];
        const Slic3r::Vec3d first = volume->mesh().its.vertices[triangle[0]].cast<double>();
        const Slic3r::Vec3d second = volume->mesh().its.vertices[triangle[1]].cast<double>();
        const Slic3r::Vec3d third = volume->mesh().its.vertices[triangle[2]].cast<double>();
        const Slic3r::Vec3d normal = (second - first).cross(third - first);
        if (normal.norm() <= 0.0)
            continue;
        const Slic3r::Vec3d unit = normal.normalized();
        const Slic3r::Vec3d centroid = (first + second + third) / 3.0;
        if (unit.z() > 0.9 && centroid.z() > maximum.z() - 0.5)
            top_triangles.push_back({index, centroid});
    }
    REQUIRE_FALSE(top_triangles.empty());

    const auto nearest_top = [&](const Slic3r::Vec3d& target) {
        return *std::min_element(top_triangles.begin(), top_triangles.end(),
                                 [&](const TopTriangle& left, const TopTriangle& right) {
                                     return (left.centroid - target).squaredNorm() <
                                            (right.centroid - target).squaredNorm();
                                 });
    };
    const double width = maximum.x() - minimum.x();
    const double center_y = (minimum.y() + maximum.y()) * 0.5;
    const TopTriangle first = nearest_top({minimum.x() + width * 0.125, center_y, maximum.z()});
    const TopTriangle second = nearest_top({maximum.x() - width * 0.125, center_y, maximum.z()});
    const Slic3r::Vec3d midpoint = (first.centroid + second.centroid) * 0.5;
    constexpr float radius = 3.0f;
    REQUIRE((first.centroid - second.centroid).norm() > 20.0);
    REQUIRE((first.centroid - midpoint).norm() > 2.0 * radius);

    orca::web::ModelPaintRequest request;
    request.model_id = input.id;
    request.kind = orca::web::ModelPaintKind::support;
    request.mode = orca::web::ModelPaintMode::brush;
    request.paint_state = 1;
    request.brush_radius_mm = radius;
    const Slic3r::Vec3d camera =
        world * Slic3r::Vec3d((minimum.x() + maximum.x()) * 0.5, center_y, maximum.z() + 60.0);
    for (const TopTriangle* endpoint : {&first, &second}) {
        const Slic3r::Vec3d world_hit = world * endpoint->centroid;
        request.samples.push_back({0, 0, 0, endpoint->index,
                                   {world_hit.x(), world_hit.y(), world_hit.z()},
                                   {camera.x(), camera.y(), camera.z()}});
    }

    orca::web::ModelPaintJob job;
    const auto result = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return job.start(input, request, temporary.path, "native-capsule", std::move(complete));
    });
    INFO(result.error);
    REQUIRE(result.success);
    REQUIRE(result.modified);
    Slic3r::Model painted = load_native_model(result.path);
    REQUIRE(painted.objects.size() == 1);
    Slic3r::ModelVolume* painted_volume = painted.objects.front()->volumes.front();
    const indexed_triangle_set facets =
        painted_volume->supported_facets.get_facets(*painted_volume, Slic3r::EnforcerBlockerType::ENFORCER);
    bool midpoint_painted = false;
    for (const auto& triangle : facets.indices) {
        const Slic3r::Vec3d centroid =
            (facets.vertices[triangle[0]].cast<double>() + facets.vertices[triangle[1]].cast<double>() +
             facets.vertices[triangle[2]].cast<double>()) /
            3.0;
        const Slic3r::Vec3d normal =
            (facets.vertices[triangle[1]] - facets.vertices[triangle[0]]).cast<double>().cross(
                (facets.vertices[triangle[2]] - facets.vertices[triangle[0]]).cast<double>());
        if (normal.norm() <= 0.0 || normal.normalized().z() < 0.9 || centroid.z() < maximum.z() - 0.5)
            continue;
        if ((centroid.head<2>() - midpoint.head<2>()).norm() < 7.0) {
            midpoint_painted = true;
            break;
        }
    }
    CHECK(midpoint_painted);
}

TEST_CASE("Native planar fill paints disconnected coplanar faces", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelPaintJob::available());
    TemporaryDirectory temporary;
    Slic3r::TriangleMesh combined = Slic3r::Test::cube(10.0);
    Slic3r::TriangleMesh second_cube = Slic3r::Test::cube(10.0);
    second_cube.translate({30.0f, 0.0f, 0.0f});
    combined.merge(second_cube);
    const auto model_path = temporary.path / "coplanar.stl";
    REQUIRE(Slic3r::store_stl(model_path.string().c_str(), &combined, true));
    const orca::web::ModelFile input = model_file(17, "coplanar.stl", model_path);

    Slic3r::Model native = load_native_model(input.stored_path);
    REQUIRE(native.objects.size() == 1);
    Slic3r::ModelObject* object = native.objects.front();
    REQUIRE(object->volumes.size() == 1);
    Slic3r::ModelVolume* volume = object->volumes.front();
    const Slic3r::Transform3d world = object->instances.front()->get_matrix() * volume->get_matrix();

    Slic3r::Vec3d minimum = volume->mesh().its.vertices.front().cast<double>();
    Slic3r::Vec3d maximum = minimum;
    for (const Slic3r::Vec3f& vertex : volume->mesh().its.vertices) {
        minimum = minimum.cwiseMin(vertex.cast<double>());
        maximum = maximum.cwiseMax(vertex.cast<double>());
    }
    const double width = maximum.x() - minimum.x();

    std::size_t first_top = volume->mesh().its.indices.size();
    Slic3r::Vec3d first_hit{};
    for (std::size_t index = 0; index < volume->mesh().its.indices.size(); ++index) {
        const auto& triangle = volume->mesh().its.indices[index];
        const Slic3r::Vec3d first = volume->mesh().its.vertices[triangle[0]].cast<double>();
        const Slic3r::Vec3d second = volume->mesh().its.vertices[triangle[1]].cast<double>();
        const Slic3r::Vec3d third = volume->mesh().its.vertices[triangle[2]].cast<double>();
        const Slic3r::Vec3d normal = (second - first).cross(third - first);
        const Slic3r::Vec3d centroid = (first + second + third) / 3.0;
        if (normal.norm() > 0.0 && normal.normalized().z() > 0.9 &&
            centroid.z() > maximum.z() - 0.5 && centroid.x() < minimum.x() + width * 0.25) {
            first_top = index;
            first_hit = world * centroid;
            break;
        }
    }
    REQUIRE(first_top < volume->mesh().its.indices.size());
    const double second_cube_x = minimum.x() + width * 0.75;
    const double top_z = maximum.z() - 0.5;

    const auto paints_second_cube = [&](std::filesystem::path painted_path) {
        Slic3r::Model painted = load_native_model(std::move(painted_path));
        REQUIRE(painted.objects.size() == 1);
        Slic3r::ModelVolume* painted_volume = painted.objects.front()->volumes.front();
        const indexed_triangle_set facets =
            painted_volume->supported_facets.get_facets(*painted_volume, Slic3r::EnforcerBlockerType::ENFORCER);
        for (const auto& triangle : facets.indices) {
            const Slic3r::Vec3d centroid =
                (facets.vertices[triangle[0]].cast<double>() + facets.vertices[triangle[1]].cast<double>() +
                 facets.vertices[triangle[2]].cast<double>()) /
                3.0;
            const Slic3r::Vec3d normal =
                (facets.vertices[triangle[1]] - facets.vertices[triangle[0]]).cast<double>().cross(
                    (facets.vertices[triangle[2]] - facets.vertices[triangle[0]]).cast<double>());
            if (normal.norm() > 0.0 && normal.normalized().z() > 0.9 &&
                centroid.x() > second_cube_x && centroid.z() > top_z)
                return true;
        }
        return false;
    };

    orca::web::ModelPaintRequest request;
    request.model_id = input.id;
    request.kind = orca::web::ModelPaintKind::support;
    request.mode = orca::web::ModelPaintMode::planar_fill;
    request.paint_state = 1;
    request.planar_fill_offset_mm = 0.0f;
    request.triangle_index = first_top;
    request.hit_position = {first_hit.x(), first_hit.y(), first_hit.z()};

    request.planar_fill_connected = true;
    orca::web::ModelPaintJob connected_job;
    const auto connected = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return connected_job.start(input, request, temporary.path, "planar-connected", std::move(complete));
    });
    INFO(connected.error);
    REQUIRE(connected.success);
    REQUIRE(connected.modified);
    CHECK_FALSE(paints_second_cube(connected.path));

    request.planar_fill_connected = false;
    orca::web::ModelPaintJob planar_job;
    const auto planar = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return planar_job.start(input, request, temporary.path, "planar-all", std::move(complete));
    });
    INFO(planar.error);
    REQUIRE(planar.success);
    REQUIRE(planar.modified);
    CHECK(paints_second_cube(planar.path));
}

TEST_CASE("Native overhang-only paint rejects top facets and paints bottom facets", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelPaintJob::available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "overhang.stl", 20.0);
    const orca::web::ModelFile input =
        model_file(15, "overhang.stl", temporary.path / "overhang.stl");

    Slic3r::Model native = load_native_model(input.stored_path);
    Slic3r::ModelVolume* volume = native.objects.front()->volumes.front();
    const Slic3r::Transform3d world =
        native.objects.front()->instances.front()->get_matrix() * volume->get_matrix();
    std::size_t top_index = volume->mesh().its.indices.size();
    std::size_t bottom_index = volume->mesh().its.indices.size();
    for (std::size_t index = 0; index < volume->mesh().its.indices.size(); ++index) {
        const auto& triangle = volume->mesh().its.indices[index];
        const Slic3r::Vec3f normal =
            (volume->mesh().its.vertices[triangle[1]] - volume->mesh().its.vertices[triangle[0]])
                .cross(volume->mesh().its.vertices[triangle[2]] - volume->mesh().its.vertices[triangle[0]]);
        if (normal.norm() <= 0.0f)
            continue;
        const float z = normal.normalized().z();
        if (z > 0.9f && top_index == volume->mesh().its.indices.size())
            top_index = index;
        if (z < -0.9f && bottom_index == volume->mesh().its.indices.size())
            bottom_index = index;
    }
    REQUIRE(top_index < volume->mesh().its.indices.size());
    REQUIRE(bottom_index < volume->mesh().its.indices.size());

    const auto world_hit = [&](std::size_t triangle_index) {
        const auto& triangle = volume->mesh().its.indices[triangle_index];
        const Slic3r::Vec3d centroid =
            (volume->mesh().its.vertices[triangle[0]].cast<double>() +
             volume->mesh().its.vertices[triangle[1]].cast<double>() +
             volume->mesh().its.vertices[triangle[2]].cast<double>()) /
            3.0;
        return world * centroid;
    };

    orca::web::ModelPaintRequest request;
    request.model_id = input.id;
    request.kind = orca::web::ModelPaintKind::support;
    request.mode = orca::web::ModelPaintMode::fill;
    request.paint_state = 1;
    request.fill_angle_degrees = 30.0f;
    request.overhang_only = true;
    request.overhang_threshold_degrees = 45.0f;
    request.triangle_index = top_index;
    Slic3r::Vec3d hit = world_hit(top_index);
    request.hit_position = {hit.x(), hit.y(), hit.z()};
    orca::web::ModelPaintJob top_job;
    const auto top = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return top_job.start(input, request, temporary.path, "overhang-top", std::move(complete));
    });
    INFO(top.error);
    REQUIRE(top.success);
    CHECK_FALSE(top.modified);

    request.triangle_index = bottom_index;
    hit = world_hit(bottom_index);
    request.hit_position = {hit.x(), hit.y(), hit.z()};
    orca::web::ModelPaintJob bottom_job;
    const auto bottom = run_job<orca::web::ModelPaintResult>([&](auto complete) {
        return bottom_job.start(input, request, temporary.path, "overhang-bottom", std::move(complete));
    });
    INFO(bottom.error);
    REQUIRE(bottom.success);
    REQUIRE(bottom.modified);
    Slic3r::Model painted = load_native_model(bottom.path);
    Slic3r::ModelVolume* painted_volume = painted.objects.front()->volumes.front();
    CHECK(painted_volume->supported_facets.has_facets(*painted_volume,
                                                      Slic3r::EnforcerBlockerType::ENFORCER));
}

TEST_CASE("Native simplification reduces a real mesh", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelSimplifyJob::available());
    TemporaryDirectory temporary;
    Slic3r::TriangleMesh sphere = Slic3r::Test::mesh(Slic3r::Test::TestMesh::sphere_50mm);
    REQUIRE(Slic3r::store_stl((temporary.path / "sphere.stl").string().c_str(), &sphere, true));
    const orca::web::ModelFile input = model_file(5, "sphere.stl", temporary.path / "sphere.stl");

    orca::web::ModelSimplifyRequest request;
    request.model_id = input.id;
    request.decimate_ratio_percent = 50.0;
    orca::web::ModelSimplifyJob job;
    const auto result = run_job<orca::web::ModelSimplifyResult>([&](auto complete) {
        return job.start(input, request, temporary.path / "simplify", "native-simplify", std::move(complete));
    });
    INFO(result.error);
    REQUIRE(result.success);
    CHECK(result.original_triangles > result.simplified_triangles);
    CHECK(result.simplified_triangles > 0);
    REQUIRE(std::filesystem::file_size(result.path) > 0);
    CHECK(load_native_model(result.path).objects.size() == 1);
}

TEST_CASE("Native mesh booleans run union difference and intersection", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelBooleanJob::available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "source.stl", 10.0);
    store_cube(temporary.path / "tool.stl", 8.0, 1.0f, 1.0f, 1.0f);
    const orca::web::ModelFile source = model_file(6, "source.stl", temporary.path / "source.stl");
    const orca::web::ModelFile tool = model_file(7, "tool.stl", temporary.path / "tool.stl");

    for (const auto operation : {orca::web::ModelBooleanOperation::union_operation,
                                 orca::web::ModelBooleanOperation::difference,
                                 orca::web::ModelBooleanOperation::intersection}) {
        orca::web::ModelBooleanRequest request;
        request.source_id = source.id;
        request.tool_id = tool.id;
        request.operation = operation;
        orca::web::ModelBooleanJob job;
        const auto result = run_job<orca::web::ModelBooleanResult>([&](auto complete) {
            return job.start(source, tool, request, temporary.path / "boolean", "native-boolean",
                             std::move(complete));
        });
        INFO(result.error);
        REQUIRE(result.success);
        CHECK(result.triangles > 0);
        REQUIRE(std::filesystem::file_size(result.path) > 0);
        CHECK(load_native_model(result.path).objects.size() == 1);
    }
}

TEST_CASE("Native split separates disconnected objects", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelSplitJob::available());
    TemporaryDirectory temporary;
    Slic3r::TriangleMesh merged = Slic3r::Test::cube(10.0);
    Slic3r::TriangleMesh second = Slic3r::Test::cube(10.0);
    second.translate({20.0f, 0.0f, 0.0f});
    Slic3r::its_merge(merged.its, second.its);
    REQUIRE(Slic3r::store_stl((temporary.path / "two-cubes.stl").string().c_str(), &merged, true));
    const orca::web::ModelFile input =
        model_file(8, "two-cubes.stl", temporary.path / "two-cubes.stl");

    orca::web::ModelSplitRequest request;
    request.model_id = input.id;
    request.mode = orca::web::ModelSplitMode::objects;
    orca::web::ModelSplitJob job;
    const auto result = run_job<orca::web::ModelSplitResult>([&](auto complete) {
        return job.start(input, request, temporary.path / "split", "native-split", std::move(complete));
    });
    INFO(result.error);
    REQUIRE(result.success);
    CHECK(result.piece_count == 2);
    REQUIRE(result.outputs.size() == 2);
    for (const auto& output : result.outputs) {
        REQUIRE(std::filesystem::file_size(output.path) > 0);
        CHECK(load_native_model(output.path).objects.size() == 1);
    }
}

TEST_CASE("Native repair closes an open mesh", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelRepairJob::available());
    TemporaryDirectory temporary;
    Slic3r::TriangleMesh open = Slic3r::Test::cube(10.0);
    REQUIRE(open.its.indices.size() > 1);
    open.its.indices.pop_back();
    REQUIRE(Slic3r::store_stl((temporary.path / "open.stl").string().c_str(), &open, true));
    const orca::web::ModelFile input = model_file(9, "open.stl", temporary.path / "open.stl");

    orca::web::ModelRepairRequest request;
    request.model_id = input.id;
    request.part_index = 0;
    orca::web::ModelRepairJob job;
    const auto result = run_job<orca::web::ModelRepairResult>([&](auto complete) {
        return job.start(input, request, temporary.path / "repair", "native-repair", std::move(complete));
    });
    INFO(result.error);
    REQUIRE(result.success);
    CHECK(result.modified);
    CHECK(result.volume_count == 1);
    REQUIRE(std::filesystem::file_size(result.path) > 0);
    const Slic3r::Model repaired = load_native_model(result.path);
    REQUIRE(repaired.objects.size() == 1);
    CHECK(repaired.objects.front()->raw_mesh().stats().manifold());
}

TEST_CASE("Native replacement swaps a model part", "[WebGuiNativeModels]")
{
    REQUIRE(orca::web::ModelReplaceJob::available());
    TemporaryDirectory temporary;
    store_cube(temporary.path / "part.stl", 10.0);
    store_cube(temporary.path / "replacement.stl", 6.0);
    const orca::web::ModelFile input = model_file(10, "part.stl", temporary.path / "part.stl");

    orca::web::ModelReplaceRequest request;
    request.model_id = input.id;
    request.part_index = 0;
    request.replacement_path = temporary.path / "replacement.stl";
    request.replacement_client_name = "replacement.stl";
    orca::web::ModelReplaceJob job;
    const auto result = run_job<orca::web::ModelReplaceResult>([&](auto complete) {
        return job.start(input, request, temporary.path / "replace", "native-replace", std::move(complete));
    });
    INFO(result.error);
    REQUIRE(result.success);
    REQUIRE(std::filesystem::file_size(result.path) > 0);
    const Slic3r::Model replaced = load_native_model(result.path);
    REQUIRE(replaced.objects.size() == 1);
    REQUIRE(replaced.objects.front()->volumes.size() == 1);
    const double size = replaced.objects.front()->volumes.front()->mesh().bounding_box().size().x();
    CHECK(std::abs(size - 6.0) < 0.05);
}
