#pragma once

#include "TextEmbossJob.hpp"

#include <atomic>
#include <filesystem>
#include <string>

namespace orca::web::detail {

TextEmbossResult generate_text_model(const TextEmbossRequest& request,
                                     const std::optional<ModelFile>& target_model,
                                     const std::filesystem::path& output_directory,
                                     const std::string& output_prefix,
                                     const std::atomic_bool& canceled);

} // namespace orca::web::detail
