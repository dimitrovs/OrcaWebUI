#ifdef ORCA_WEBGUI_HAS_LIBSLIC3R
// libslic3r's SVG/emboss objects use the header-only nanosvg implementation.
// Define it before any libslic3r header can include nanosvg.h without the
// implementation macro, matching the profile validator and test mains.
#define NANOSVG_IMPLEMENTATION
#include <nanosvg/nanosvg.h>
#define NANOSVGRAST_IMPLEMENTATION
#include <nanosvg/nanosvgrast.h>
#endif

#include "ApplicationFrame.hpp"
#include "engine/NativeEnvironment.hpp"

#include <Wt/WApplication.h>
#include <Wt/WLink.h>
#include <Wt/WServer.h>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifndef ORCA_WEBGUI_DOCROOT
#error ORCA_WEBGUI_DOCROOT must name the directory containing assets and the Wt runtime
#endif

namespace {

std::unique_ptr<Wt::WApplication> create_application(const Wt::WEnvironment& environment)
{
    auto application = std::make_unique<Wt::WApplication>(environment);
    application->setTitle("OrcaWebUI - unofficial OrcaSlicer fork");
    application->useStyleSheet(Wt::WLink("assets/orca.css"));
    application->root()->addNew<orca::web::ApplicationFrame>();
    return application;
}

bool has_option(const std::vector<std::string>& arguments, std::string_view name)
{
    return std::any_of(arguments.begin(), arguments.end(), [name](const std::string& argument) {
        return argument == name || argument.rfind(std::string(name) + '=', 0) == 0;
    });
}

std::filesystem::path resolve_docroot(const char* executable)
{
    std::error_code error;
    const auto executable_path = std::filesystem::absolute(executable, error);
    if (!error) {
        const auto executable_dir = executable_path.parent_path();
        const std::filesystem::path candidates[]{
            executable_dir / "docroot",
            executable_dir.parent_path() / "share" / "orcaslicer-web" / "docroot",
        };
        for (const auto& candidate : candidates) {
            error.clear();
            if (std::filesystem::is_regular_file(candidate / "wt_config.xml", error) && !error)
                return candidate;
        }
    }
    return std::filesystem::path(ORCA_WEBGUI_DOCROOT);
}

std::filesystem::path resolve_i18n_dir(const char* executable)
{
    std::error_code error;
    const auto executable_path = std::filesystem::absolute(executable, error);
    if (!error) {
        const auto executable_dir = executable_path.parent_path();
        const std::filesystem::path candidates[]{
            executable_dir / "i18n",
            executable_dir / "share" / "orcaslicer-web" / "i18n",
            executable_dir.parent_path() / "share" / "orcaslicer-web" / "i18n",
        };
        for (const auto& candidate : candidates) {
            error.clear();
            if (std::filesystem::is_directory(candidate / "fr", error) && !error)
                return candidate;
        }
    }
#ifdef ORCA_WEBGUI_I18N_DIR
    const std::filesystem::path source_path = ORCA_WEBGUI_I18N_DIR;
    if (std::filesystem::is_directory(source_path / "fr", error) && !error)
        return source_path;
#endif
    return {};
}

std::filesystem::path resolve_font_dir(const char* executable)
{
    std::error_code error;
    const auto executable_path = std::filesystem::absolute(executable, error);
    if (!error) {
        const auto executable_dir = executable_path.parent_path();
        const std::filesystem::path candidates[]{
            executable_dir / "fonts",
            executable_dir / "share" / "orcaslicer-web" / "fonts",
            executable_dir.parent_path() / "share" / "orcaslicer-web" / "fonts",
        };
        for (const auto& candidate : candidates) {
            error.clear();
            if (std::filesystem::is_regular_file(candidate / "Sarabun-Medium.ttf", error) && !error)
                return candidate;
        }
    }
#ifdef ORCA_WEBGUI_FONT_DIR
    const std::filesystem::path source_path = ORCA_WEBGUI_FONT_DIR;
    if (std::filesystem::is_regular_file(source_path / "Sarabun-Medium.ttf", error) && !error)
        return source_path;
#endif
    return {};
}

} // namespace

int main(int argc, char* argv[])
{
    try {
        orca::web::detail::ensure_native_environment();
        const std::filesystem::path i18n_dir = resolve_i18n_dir(argv[0]);
        if (!i18n_dir.empty()) {
#ifdef _WIN32
            _putenv_s("ORCA_WEB_I18N_DIR", i18n_dir.string().c_str());
#else
            setenv("ORCA_WEB_I18N_DIR", i18n_dir.string().c_str(), 0);
#endif
        }
        const std::filesystem::path font_dir = resolve_font_dir(argv[0]);
        if (!font_dir.empty()) {
#ifdef _WIN32
            _putenv_s("ORCA_WEB_FONT_DIR", font_dir.string().c_str());
#else
            setenv("ORCA_WEB_FONT_DIR", font_dir.string().c_str(), 0);
#endif
        }
        const std::filesystem::path docroot = resolve_docroot(argv[0]);
        const std::string docroot_argument = docroot.string();
        std::vector<std::string> argument_storage;
        argument_storage.reserve(static_cast<std::size_t>(argc) + 3);
        for (int index = 0; index < argc; ++index)
            argument_storage.emplace_back(argv[index]);

        if (!has_option(argument_storage, "--docroot"))
            argument_storage.push_back("--docroot=" + docroot_argument);
        if (!has_option(argument_storage, "--config") &&
            !has_option(argument_storage, "-c"))
            argument_storage.push_back("--config=" + (docroot / "wt_config.xml").string());
#ifdef ORCA_WEBGUI_WT_RESOURCES_DIR
        if (!has_option(argument_storage, "--resources-dir"))
            argument_storage.push_back(std::string("--resources-dir=") + ORCA_WEBGUI_WT_RESOURCES_DIR);
#endif
        if (!has_option(argument_storage, "--http-address"))
            argument_storage.emplace_back("--http-address=0.0.0.0");
        if (!has_option(argument_storage, "--http-port"))
            argument_storage.emplace_back("--http-port=8080");

        std::vector<char*> arguments;
        arguments.reserve(argument_storage.size());
        for (auto& argument : argument_storage)
            arguments.push_back(argument.data());

        Wt::WServer server(static_cast<int>(arguments.size()), arguments.data(), WTHTTP_CONFIGURATION);
        server.addEntryPoint(Wt::EntryPointType::Application, create_application, "/");
        if (!server.start()) {
            std::cerr << "OrcaWebUI could not start the HTTP server.\n";
            return 1;
        }
        std::cerr << "OrcaWebUI is ready.\n";
        server.waitForShutdown();
    } catch (const Wt::WServer::Exception& error) {
        std::cerr << "OrcaWebUI server error: " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "OrcaWebUI startup error: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
