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
#ifdef ORCA_WEBGUI_HAS_MCP
#include "mcp/WebMcpServer.hpp"
#endif

#include <Wt/Http/Request.h>
#include <Wt/Http/Response.h>
#include <Wt/WApplication.h>
#include <Wt/WLink.h>
#include <Wt/WResource.h>
#include <Wt/WServer.h>

#include <algorithm>
#include <cstdint>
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

class HealthResource final : public Wt::WResource
{
public:
    void handleRequest(const Wt::Http::Request&, Wt::Http::Response& response) override
    {
        response.setStatus(200);
        response.setMimeType("application/json");
        response.addHeader("Cache-Control", "no-store");
        response.out() << "{\"status\":\"ok\"}\n";
    }
};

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
            if (std::filesystem::is_regular_file(candidate / "assets" / "orca.css", error) && !error)
                return candidate;
        }
    }
    return std::filesystem::path(ORCA_WEBGUI_DOCROOT);
}

std::filesystem::path resolve_wt_config(const char* executable)
{
    std::error_code error;
    const auto executable_path = std::filesystem::absolute(executable, error);
    if (!error) {
        const auto executable_dir = executable_path.parent_path();
        const std::filesystem::path candidates[]{
            executable_dir / "wt_config.xml",
            executable_dir.parent_path() / "share" / "orcaslicer-web" / "wt_config.xml",
        };
        for (const auto& candidate : candidates) {
            error.clear();
            if (std::filesystem::is_regular_file(candidate, error) && !error)
                return candidate;
        }
    }
#ifdef ORCA_WEBGUI_WT_CONFIG
    const std::filesystem::path source_path = ORCA_WEBGUI_WT_CONFIG;
    if (std::filesystem::is_regular_file(source_path, error) && !error)
        return source_path;
#endif
    return {};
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

bool env_truthy(const char* name)
{
    const char* raw = std::getenv(name);
    if (!raw || !*raw)
        return false;
    const std::string_view v(raw);
    return v != "0" && v != "false" && v != "FALSE" && v != "no" && v != "NO";
}

std::uint16_t parse_port(std::string_view raw, std::uint16_t fallback)
{
    try {
        const unsigned long val = std::stoul(std::string(raw));
        if (val >= 1 && val <= 65535)
            return static_cast<std::uint16_t>(val);
    } catch (...) {
    }
    return fallback;
}

std::filesystem::path resolve_data_dir()
{
    if (const char* env_dir = std::getenv("ORCA_WEB_DATA_DIR"); env_dir && *env_dir)
        return std::filesystem::path(env_dir);
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / ".config" / "orcaslicer-web";
    return std::filesystem::temp_directory_path() / "orcaslicer-web";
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

        bool mcp_enabled = env_truthy("ORCA_MCP_ENABLED");
        std::uint16_t mcp_port = 13619;
        if (const char* env_port = std::getenv("ORCA_MCP_PORT"); env_port && *env_port)
            mcp_port = parse_port(env_port, mcp_port);

        const std::filesystem::path docroot = resolve_docroot(argv[0]);
        const std::filesystem::path wt_config = resolve_wt_config(argv[0]);
        const std::string docroot_argument = docroot.string();
        std::vector<std::string> argument_storage;
        argument_storage.reserve(static_cast<std::size_t>(argc) + 4);
        if (argc > 0)
            argument_storage.emplace_back(argv[0]);
        for (int index = 1; index < argc; ++index) {
            const std::string_view arg(argv[index]);
            if (arg == "--mcp") {
                mcp_enabled = true;
                continue;
            }
            if (arg == "--no-mcp") {
                mcp_enabled = false;
                continue;
            }
            if (arg.rfind("--mcp-port=", 0) == 0) {
                mcp_enabled = true;
                mcp_port = parse_port(arg.substr(11), mcp_port);
                continue;
            }
            if (arg == "--mcp-port" && index + 1 < argc) {
                mcp_enabled = true;
                mcp_port = parse_port(argv[++index], mcp_port);
                continue;
            }
            argument_storage.emplace_back(arg);
        }

        if (!has_option(argument_storage, "--docroot"))
            argument_storage.push_back("--docroot=" + docroot_argument);
        if (!has_option(argument_storage, "--config") &&
            !has_option(argument_storage, "-c") && !wt_config.empty())
            argument_storage.push_back("--config=" + wt_config.string());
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
        auto health_resource = std::make_shared<HealthResource>();
        server.addResource(health_resource, "/healthz");
        server.addEntryPoint(Wt::EntryPointType::Application, create_application, "/");
        if (!server.start()) {
            std::cerr << "OrcaWebUI could not start the HTTP server.\n";
            return 1;
        }

#ifdef ORCA_WEBGUI_HAS_MCP
        std::unique_ptr<orca::web::WebMcpServer> mcp_server;
        if (mcp_enabled) {
            orca::web::WebMcpServerConfig mcp_cfg;
            mcp_cfg.data_dir = resolve_data_dir();
            mcp_cfg.port     = mcp_port;
            if (const char* env_tok = std::getenv("ORCA_MCP_TOKEN"); env_tok && *env_tok)
                mcp_cfg.token_override = env_tok;
            mcp_server = std::make_unique<orca::web::WebMcpServer>(std::move(mcp_cfg));
            std::string mcp_err;
            if (!mcp_server->start(mcp_err)) {
                std::cerr << "OrcaWebUI MCP server failed to start: " << mcp_err << '\n';
                mcp_server.reset();
            } else {
                std::cerr << "OrcaWebUI MCP server listening on 127.0.0.1:" << mcp_server->port()
                          << "/mcp (token file: " << mcp_server->token_file().string() << ").\n";
            }
        }
#else
        if (mcp_enabled)
            std::cerr << "OrcaWebUI MCP server requires a full libslic3r build.\n";
#endif

        std::cerr << "OrcaWebUI is ready.\n";
        server.waitForShutdown();

#ifdef ORCA_WEBGUI_HAS_MCP
        if (mcp_server)
            mcp_server->stop();
#endif
    } catch (const Wt::WServer::Exception& error) {
        std::cerr << "OrcaWebUI server error: " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "OrcaWebUI startup error: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
