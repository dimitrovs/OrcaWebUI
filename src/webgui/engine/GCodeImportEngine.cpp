#include "GCodeImportInternal.hpp"

#include "ToolpathPreview.hpp"

#include <libslic3r/GCode/GCodeProcessor.hpp>
#include <libslic3r/PrintBase.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <utility>

namespace orca::web {

bool GCodeImportJob::available()
{
    return true;
}

namespace detail {
namespace {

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

} // namespace

SliceResult import_gcode_file(const std::filesystem::path& path, std::atomic<bool>& canceled)
{
    SliceResult result;
    result.gcode_path = path;
    if (canceled.load(std::memory_order_acquire)) {
        result.canceled = true;
        return result;
    }

    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size == 0 || size > GCodeImportJob::max_file_size) {
        result.error = "The selected G-code file is empty, unreadable or larger than 256 MiB.";
        return result;
    }

    try {
        Slic3r::GCodeProcessor processor;
        processor.init_filament_maps_and_nozzle_type_when_import_only_gcode();
        processor.process_file(path.string(), [&canceled]() {
            if (canceled.load(std::memory_order_acquire))
                throw Slic3r::CanceledException();
        });
        if (canceled.load(std::memory_order_acquire)) {
            result.canceled = true;
            return result;
        }

        const Slic3r::GCodeProcessorResult& processed = processor.get_result();
        result.toolpaths = build_toolpath_preview(processed);
        result.used_filaments = build_used_filaments(processed);
        if (!result.toolpaths || result.toolpaths->segment_count == 0) {
            result.error = "The G-code file does not contain extrusion or travel moves to preview.";
            return result;
        }

        result.success = true;
        result.statistics.imported_gcode = true;
        result.statistics.gcode_bytes = size;
        result.statistics.estimated_print_time =
            format_duration(processed.print_statistics.modes[static_cast<std::size_t>(
                Slic3r::PrintEstimatedStatistics::ETimeMode::Normal)].time);
        return result;
    } catch (const Slic3r::CanceledException&) {
        result.canceled = true;
        return result;
    } catch (const std::exception& exception) {
        result.error = exception.what();
        return result;
    }
}

} // namespace detail

} // namespace orca::web
