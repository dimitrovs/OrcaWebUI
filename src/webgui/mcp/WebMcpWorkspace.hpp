#pragma once

#include "engine/SliceJob.hpp"
#include "model/PrinterConnection.hpp"
#include "model/ProjectSettings.hpp"
#include "model/SessionOutput.hpp"
#include "model/SessionStore.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace orca::web {

// Dedicated server-side headless workspace owned by the MCP server.
// Always available even when zero browser tabs are connected, using the same
// SessionStore, ProjectSettings, and native engine pipeline as the Wt UI.
class WebMcpWorkspace
{
public:
    explicit WebMcpWorkspace(std::filesystem::path workspace_root);

    SessionStore& store() { return m_store; }
    const SessionStore& store() const { return m_store; }

    ProjectSettings& settings() { return m_settings; }
    const ProjectSettings& settings() const { return m_settings; }

    PrinterConnectionSettings& printer_connection() { return m_printer_connection; }
    const PrinterConnectionSettings& printer_connection() const { return m_printer_connection; }

    SessionOutputSettings& output() { return m_output; }
    const SessionOutputSettings& output() const { return m_output; }

    std::filesystem::path next_output_path(const std::string& prefix, const std::string& extension);

    void store_slice_result(std::uint64_t plate_id, SliceResult result);
    std::optional<SliceResult> slice_result(std::uint64_t plate_id) const;
    bool slice_result_is_current(const SliceResult& result) const;
    void clear_slice_results();

    std::mutex& operation_mutex() { return m_operation_mutex; }

private:
    SessionStore              m_store;
    ProjectSettings           m_settings;
    PrinterConnectionSettings m_printer_connection;
    SessionOutputSettings     m_output;

    mutable std::mutex                      m_slice_mutex;
    std::map<std::uint64_t, SliceResult>    m_slice_results;
    std::uint64_t                           m_next_artifact_id{1};
    std::mutex                              m_operation_mutex;
};

} // namespace orca::web
