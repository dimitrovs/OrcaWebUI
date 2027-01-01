#pragma once

#include "WebMcpWorkspace.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace orca::web {

struct WebMcpServerConfig
{
    std::filesystem::path data_dir;
    std::uint16_t         port{13619};
    std::string           token_override;
    bool                  write_discovery_file{true};
};

// Hosts OrcaSlicer's upstream MCP protocol, dispatch core, job registry, and
// HTTP server inside OrcaSlicerWeb, backed by WebMcpWorkspace and optional
// live browser session sync via WebSessionRegistry.
class WebMcpServer
{
public:
    explicit WebMcpServer(WebMcpServerConfig config);
    ~WebMcpServer();

    WebMcpServer(const WebMcpServer&)            = delete;
    WebMcpServer& operator=(const WebMcpServer&) = delete;

    bool start(std::string& error);
    void stop();

    bool running() const;
    std::uint16_t port() const;
    const std::string& token() const;
    std::filesystem::path token_file() const;
    std::filesystem::path discovery_file() const;

    WebMcpWorkspace& workspace();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace orca::web
