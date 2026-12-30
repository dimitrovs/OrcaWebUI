#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace orca::web {

// Owns the persistent side of per-browser crash recovery. The archive lives
// outside the disposable Wt session directory so it survives a reload, browser
// close, or web-server restart until a successful manual save or discard.
class SessionBackup final
{
public:
    explicit SessionBackup(std::filesystem::path root = default_root());

    static std::filesystem::path default_root();
    static std::string           new_token();
    static bool                  valid_token(std::string_view token);

    const std::filesystem::path& root() const { return m_root; }
    std::filesystem::path        directory(const std::string& token) const;
    std::filesystem::path        archive_path(const std::string& token) const;
    std::filesystem::path        working_path(const std::string& token, std::uint64_t generation) const;
    bool                         prepare(const std::string& token, std::string& error) const;
    bool                         exists(const std::string& token) const;
    bool                         discard(const std::string& token) const;

private:
    void prune_stale(const std::string& keep) const;

    std::filesystem::path m_root;
};

} // namespace orca::web
