#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace orca::web {

struct PrintableOutput
{
    std::filesystem::path path;
    std::string           filename;
    std::uint64_t         bytes{0};
    bool                  from_slice{false};
    std::vector<std::uint32_t> used_filaments;

    bool valid() const { return !path.empty() && !filename.empty(); }
};

class SessionOutputSettings
{
public:
    PrintableOutput snapshot() const
    {
        std::lock_guard lock(m_mutex);
        return m_output;
    }

    void set(PrintableOutput output)
    {
        std::lock_guard lock(m_mutex);
        m_output = std::move(output);
    }

    void clear()
    {
        std::lock_guard lock(m_mutex);
        m_output = {};
    }

private:
    mutable std::mutex m_mutex;
    PrintableOutput    m_output;
};

} // namespace orca::web
