#include "SliceEngineInternal.hpp"

#include "ProfileBundleInternal.hpp"
#include "ModelTransformEngine.hpp"
#include "ToolpathPreview.hpp"

#include <libslic3r/Exception.hpp>
#include <libslic3r/GCode/GCodeProcessor.hpp>
#include <libslic3r/Geometry.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/ModelArrange.hpp>
#include <libslic3r/Print.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <system_error>
#include <thread>
#include <utility>

namespace orca::web {

bool SliceJob::slicing_available()
{
    return true;
}

namespace detail {
namespace {

SliceResult failure(std::string message)
{
    SliceResult result;
    result.error = std::move(message);
    return result;
}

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

} // namespace

SliceResult slice_files(const std::vector<ModelFile>& inputs,
                        const std::filesystem::path&                gcode_path,
                        const ProfileSelection&                     profiles,
                        const PlateSettings&                        plate_settings,
                        std::atomic<bool>&                          canceled,
                        const SliceProgressCallback&                progress)
{
    if (inputs.empty())
        return failure("Add at least one model before slicing.");
    if (canceled.load(std::memory_order_acquire)) {
        SliceResult result;
        result.canceled = true;
        return result;
    }

    try {
        Slic3r::Model model;
        bool has_explicit_transform = false;
        for (std::size_t index = 0; index < inputs.size(); ++index) {
            Slic3r::Model imported = read_model_file(inputs[index].stored_path.string());
            apply_model_primitives(imported, inputs[index]);
            apply_model_transform(imported, inputs[index].transform);
            apply_model_structure(imported, inputs[index]);
            has_explicit_transform = has_explicit_transform || !inputs[index].transform.is_identity();
            if (index == 0)
                model = std::move(imported);
            else {
                // Model::load_from only transfers project metadata; clone each object to merge files.
                for (Slic3r::ModelObject* object : imported.objects)
                    model.add_object(*object);
            }
        }
        if (model.objects.empty())
            return failure("The selected files did not contain a printable model.");
        const bool has_printable_object = std::any_of(
            model.objects.begin(), model.objects.end(), [](const Slic3r::ModelObject* object) {
                return object != nullptr && object->printable &&
                       std::any_of(object->instances.begin(), object->instances.end(),
                                   [](const Slic3r::ModelInstance* instance) {
                                       return instance != nullptr && instance->printable;
                                   });
            });
        if (!has_printable_object)
            return failure("No printable objects were found on this build plate.");

        std::string profile_error;
        Slic3r::DynamicPrintConfig config = profile_config(profiles, profile_error);
        if (!profile_error.empty())
            return failure(profile_error);
        apply_plate_settings(config, plate_settings);
        config.set_key_value("gcode_comments", new Slic3r::ConfigOptionBool(true));

        if (!has_explicit_transform)
            Slic3r::arrange_objects(model, Slic3r::InfiniteBed{},
                                    Slic3r::ArrangeParams{Slic3r::scaled(Slic3r::min_object_distance(config))});

        Slic3r::Print print;
        for (Slic3r::ModelObject* object : model.objects) {
            object->ensure_on_bed();
            print.auto_assign_extruders(object);
        }
        if (progress)
            progress({5, "Preparing the model"});
        print.apply(model, config);
        print.validate();
        PrintCancelMonitor cancel_monitor(print, canceled);
        int reported_percent = 5;
        print.set_status_callback([&](const Slic3r::PrintBase::SlicingStatus& status) {
            if (status.percent >= 0)
                reported_percent = std::max(reported_percent, std::clamp(status.percent, 0, 100));
            if (progress)
                progress({reported_percent, status.text.empty() ? "Slicing" : status.text});
        });
        print.process();
        if (canceled.load(std::memory_order_acquire)) {
            SliceResult result;
            result.canceled = true;
            return result;
        }

        if (progress)
            progress({98, "Writing G-code"});
        std::error_code remove_error;
        std::filesystem::remove(gcode_path, remove_error);
        Slic3r::GCodeProcessorResult processed;
        const std::string exported_path = print.export_gcode(gcode_path.string(), &processed, nullptr);

        SliceResult result;
        result.success    = true;
        result.gcode_path = exported_path.empty() ? gcode_path : std::filesystem::path(exported_path);
        result.statistics.estimated_print_time = print.print_statistics().estimated_normal_print_time;
        result.statistics.used_filament_mm     = print.print_statistics().total_used_filament;
        result.statistics.filament_weight_g    = print.print_statistics().total_weight;
        result.toolpaths                        = build_toolpath_preview(processed);
        result.used_filaments                   = build_used_filaments(processed);
        std::error_code size_error;
        const auto size = std::filesystem::file_size(result.gcode_path, size_error);
        if (!size_error)
            result.statistics.gcode_bytes = size;
        if (progress)
            progress({100, "Slice complete"});
        return result;
    } catch (const Slic3r::CanceledException&) {
        SliceResult result;
        result.canceled = true;
        return result;
    } catch (const std::exception& error) {
        return failure(error.what());
    }
}

} // namespace detail

} // namespace orca::web
