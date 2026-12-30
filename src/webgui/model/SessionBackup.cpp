#include "SessionBackup.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <random>
#include <system_error>
#include <vector>

namespace orca::web {

SessionBackup::SessionBackup(std::filesystem::path root) : m_root(std::move(root)) {}

void SessionBackup::prune_stale(const std::string& keep) const
{
    constexpr auto retention = std::chrono::hours(24 * 30);
    constexpr std::size_t max_directories = 256;
    std::error_code error;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> entries;
    for (std::filesystem::directory_iterator iterator(m_root, error), end;
         !error && iterator != end; iterator.increment(error)) {
        std::error_code type_error;
        if (!iterator->is_directory(type_error) || type_error)
            continue;
        const std::string name = iterator->path().filename().string();
        if (!valid_token(name))
            continue;
        std::error_code time_error;
        const auto modified = iterator->last_write_time(time_error);
        if (time_error)
            continue;
        entries.emplace_back(modified, iterator->path());
    }
    const auto now = std::filesystem::file_time_type::clock::now();
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> retained;
    retained.reserve(entries.size());
    for (const auto& entry : entries) {
        if (entry.second.filename() != keep && entry.first + retention < now) {
            std::error_code remove_error;
            std::filesystem::remove_all(entry.second, remove_error);
        } else {
            retained.push_back(entry);
        }
    }
    const std::size_t keep_reservation =
        std::filesystem::is_directory(directory(keep), error) && !error ? 0 : 1;
    const std::size_t target = max_directories > keep_reservation ? max_directories - keep_reservation : 0;
    if (retained.size() <= target)
        return;
    std::sort(retained.begin(), retained.end(), [](const auto& left, const auto& right) {
        return left.first < right.first;
    });
    std::size_t remaining = retained.size();
    for (const auto& entry : retained) {
        if (remaining <= target)
            break;
        if (entry.second.filename() == keep)
            continue;
        std::error_code remove_error;
        std::filesystem::remove_all(entry.second, remove_error);
        if (!remove_error)
            --remaining;
    }
}

std::filesystem::path SessionBackup::default_root()
{
    if (const char* configured = std::getenv("ORCA_WEB_BACKUP_DIR"); configured && *configured)
        return std::filesystem::path(configured);
    std::error_code error;
    const auto temp = std::filesystem::temp_directory_path(error);
    if (!error && !temp.empty())
        return temp / "orcaslicer-web-backups";
    return std::filesystem::path("orcaslicer-web-backups");
}

std::string SessionBackup::new_token()
{
    try {
        std::random_device random;
        std::array<unsigned char, 16> bytes{};
        for (unsigned char& value : bytes)
            value = static_cast<unsigned char>(random() & 0xffU);
        static constexpr char hex[] = "0123456789abcdef";
        std::string token;
        token.reserve(bytes.size() * 2);
        for (const unsigned char value : bytes) {
            token.push_back(hex[value >> 4]);
            token.push_back(hex[value & 0x0f]);
        }
        return token;
    } catch (...) {
        return {};
    }
}

bool SessionBackup::valid_token(std::string_view token)
{
    return token.size() == 32 &&
           std::all_of(token.begin(), token.end(), [](unsigned char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

std::filesystem::path SessionBackup::directory(const std::string& token) const
{
    return valid_token(token) ? m_root / token : std::filesystem::path{};
}

std::filesystem::path SessionBackup::archive_path(const std::string& token) const
{
    const auto dir = directory(token);
    return dir.empty() ? std::filesystem::path{} : dir / "backup.3mf";
}

std::filesystem::path SessionBackup::working_path(const std::string& token, std::uint64_t generation) const
{
    const auto dir = directory(token);
    if (dir.empty())
        return {};
    return dir / ("backup-" + std::to_string(generation) + ".3mf");
}

bool SessionBackup::prepare(const std::string& token, std::string& error) const
{
    if (!valid_token(token)) {
        error = "The automatic backup token is invalid.";
        return false;
    }
    if (m_root.empty()) {
        error = "The automatic backup directory is not configured.";
        return false;
    }
    std::error_code filesystem_error;
    std::filesystem::create_directories(m_root, filesystem_error);
    if (filesystem_error || !std::filesystem::is_directory(m_root)) {
        error = "The automatic backup root directory could not be created.";
        return false;
    }
    prune_stale(token);
    const auto dir = directory(token);
    std::filesystem::create_directories(dir, filesystem_error);
    if (filesystem_error || !std::filesystem::is_directory(dir)) {
        error = "The automatic backup directory could not be created.";
        return false;
    }
#ifndef _WIN32
    std::filesystem::permissions(m_root, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, filesystem_error);
    if (filesystem_error) {
        error = "The automatic backup root permissions could not be secured.";
        return false;
    }
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace, filesystem_error);
    if (filesystem_error) {
        error = "The automatic backup directory permissions could not be secured.";
        return false;
    }
#endif
    return true;
}

bool SessionBackup::exists(const std::string& token) const
{
    const auto path = archive_path(token);
    if (path.empty())
        return false;
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error &&
           std::filesystem::file_size(path, error) > 0 && !error;
}

bool SessionBackup::discard(const std::string& token) const
{
    const auto dir = directory(token);
    if (dir.empty())
        return false;
    std::error_code error;
    std::filesystem::remove_all(dir, error);
    return !error;
}

} // namespace orca::web
