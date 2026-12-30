#include "ModelExportInternal.hpp"

#include "ModelTransformEngine.hpp"

#include <libslic3r/Format/STL.hpp>
#include <libslic3r/Model.hpp>

#include <exception>
#include <system_error>
#include <utility>

namespace orca::web {

bool ModelExportJob::available()
{
    return true;
}

namespace detail {

ModelExportResult export_model_stl(const ModelFile& input, const std::filesystem::path& output)
{
    ModelExportResult result;
    result.path = output;
    try {
        Slic3r::Model model = Slic3r::Model::read_from_file(input.stored_path.string());
        if (model.objects.empty()) {
            result.error = "The model does not contain any exportable objects.";
            return result;
        }
        apply_model_primitives(model, input);
        apply_model_transform(model, input.transform);
        apply_model_structure(model, input);

        std::error_code remove_error;
        std::filesystem::remove(output, remove_error);
        if (!Slic3r::store_stl(output.string().c_str(), &model, true)) {
            result.error = "OrcaSlicer could not write the STL export.";
            return result;
        }
        std::error_code size_error;
        result.bytes = std::filesystem::file_size(output, size_error);
        if (size_error || result.bytes == 0) {
            result.error = "The STL export was written but could not be read back.";
            return result;
        }
        result.success = true;
    } catch (const std::exception& error) {
        result.error = error.what();
    }
    return result;
}

} // namespace detail

} // namespace orca::web
