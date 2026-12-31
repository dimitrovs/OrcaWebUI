#include "NativeEnvironment.hpp"

#include <libslic3r/Utils.hpp>

#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace orca::web::detail {
namespace {

std::filesystem::path environment_path(const char* name)
{
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0' ? std::filesystem::path(value) : std::filesystem::path{};
}

std::filesystem::path default_data_directory()
{
    if (std::filesystem::path configured = environment_path("ORCA_WEB_DATA_DIR"); !configured.empty())
        return configured;
    if (std::filesystem::path xdg = environment_path("XDG_CONFIG_HOME"); !xdg.empty())
        return xdg / "orcaslicer-web";
    if (std::filesystem::path home = environment_path("HOME"); !home.empty())
        return home / ".config" / "orcaslicer-web";
    std::error_code error;
    const std::filesystem::path temporary = std::filesystem::temp_directory_path(error);
    if (!error)
        return temporary / ("orcaslicer-web-" + std::to_string(
#if defined(_WIN32)
            _getpid()
#else
            getpid()
#endif
        ));
    return std::filesystem::current_path(error) / ".orcaslicer-web";
}

void initialize()
{
    const std::filesystem::path profiles = configured_profile_directory();
    if (!profiles.empty()) {
        const std::filesystem::path resources = profiles.parent_path();
        if (Slic3r::resources_dir().empty())
            Slic3r::set_resources_dir(resources.string());
        if (Slic3r::var_dir().empty())
            Slic3r::set_var_dir((resources / "images").string());
        if (Slic3r::localization_dir().empty())
            Slic3r::set_local_dir((resources / "i18n").string());
        if (Slic3r::sys_shapes_dir().empty())
            Slic3r::set_sys_shapes_dir((resources / "shapes").string());
        if (Slic3r::custom_gcodes_dir().empty())
            Slic3r::set_custom_gcodes_dir((resources / "custom_gcodes").string());
    }

    if (Slic3r::data_dir().empty())
        Slic3r::set_data_dir(default_data_directory().string());

    if (Slic3r::temporary_dir().empty()) {
        std::error_code error;
        std::filesystem::path temporary;
        if (!Slic3r::data_dir().empty())
            temporary = std::filesystem::path(Slic3r::data_dir()) / "tmp";
        else
            temporary = std::filesystem::temp_directory_path(error) / "orcaslicer-web-tmp";
        std::filesystem::create_directories(temporary, error);
        Slic3r::set_temporary_dir(temporary.string());
    }
}

} // namespace

std::filesystem::path configured_profile_directory()
{
    if (const std::filesystem::path configured = environment_path("ORCA_WEB_PROFILE_DIR"); !configured.empty())
        return configured;
#ifdef ORCA_WEBGUI_PROFILE_DIR
    return ORCA_WEBGUI_PROFILE_DIR;
#else
    return {};
#endif
}

void ensure_native_environment()
{
    static std::once_flag once;
    std::call_once(once, initialize);
}

} // namespace orca::web::detail
