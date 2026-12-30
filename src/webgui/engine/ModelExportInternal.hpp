#pragma once

#include "ModelExportJob.hpp"

namespace orca::web::detail {

ModelExportResult export_model_stl(const ModelFile& input, const std::filesystem::path& output);

} // namespace orca::web::detail
