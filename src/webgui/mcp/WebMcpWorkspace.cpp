#include "WebMcpWorkspace.hpp"

#include "engine/NativeEnvironment.hpp"
#include "engine/ProfileCatalog.hpp"
#include "model/ServerConfig.hpp"

#include <system_error>

namespace orca::web {

WebMcpWorkspace::WebMcpWorkspace(std::filesystem::path workspace_root)
    : m_store(std::move(workspace_root))
{
    detail::ensure_native_environment();
    std::error_code ec;
    std::filesystem::create_directories(m_store.root(), ec);
    const SharedServerConfig shared = load_shared_server_config();
    if (shared.has_printer_connection)
        m_printer_connection.set(shared.printer_connection);
    if (shared.has_profile) {
        m_settings.set(shared.default_profile);
        return;
    }
    const ProfileCatalog& custom = load_profile_catalog("Custom");
    if (custom.available()) {
        m_settings.set(default_profile_selection(custom));
    } else {
        const auto vendors = profile_vendors();
        for (const std::string& vendor : vendors) {
            const ProfileCatalog& catalog = load_profile_catalog(vendor);
            if (catalog.available()) {
                m_settings.set(default_profile_selection(catalog));
                break;
            }
        }
    }
}

std::filesystem::path WebMcpWorkspace::next_output_path(const std::string& prefix,
                                                        const std::string& extension)
{
    std::lock_guard lock(m_slice_mutex);
    std::error_code ec;
    std::filesystem::create_directories(m_store.root(), ec);
    return m_store.root() / (prefix + "-" + std::to_string(m_next_artifact_id++) + extension);
}

void WebMcpWorkspace::store_slice_result(std::uint64_t plate_id, SliceResult result)
{
    std::lock_guard lock(m_slice_mutex);
    m_slice_results[plate_id] = std::move(result);
}

std::optional<SliceResult> WebMcpWorkspace::slice_result(std::uint64_t plate_id) const
{
    std::lock_guard lock(m_slice_mutex);
    const auto it = m_slice_results.find(plate_id);
    if (it == m_slice_results.end())
        return std::nullopt;
    return it->second;
}

bool WebMcpWorkspace::slice_result_is_current(const SliceResult& result) const
{
    return result.success &&
           result.settings_revision == m_settings.revision() &&
           result.project_fingerprint == m_store.slice_fingerprint(result.plate_id);
}

void WebMcpWorkspace::clear_slice_results()
{
    std::lock_guard lock(m_slice_mutex);
    m_slice_results.clear();
}

} // namespace orca::web
