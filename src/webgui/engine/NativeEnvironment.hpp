#pragma once

#include <filesystem>

namespace orca::web::detail {

std::filesystem::path configured_profile_directory();
void ensure_native_environment();

} // namespace orca::web::detail
