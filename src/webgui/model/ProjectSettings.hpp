#pragma once

#include "NativeSettings.hpp"

#include <map>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace orca::web {

using PrintOverrides = std::map<std::string, std::string>;

struct SavedOverrideSet
{
    std::string    name;
    PrintOverrides overrides;
    NativeOverrideMap native_overrides;
};

struct ProfileSelection
{
    std::string printer;
    std::string process;
    std::string filament;
    std::string vendor;
    PrintOverrides overrides;
    NativeOverrideMap native_overrides;
    std::vector<std::string> additional_filaments;
    std::vector<std::uint32_t> filament_map;
    std::vector<PrintOverrides> filament_overrides;
};

inline constexpr std::size_t max_filament_slots = 64;

inline std::vector<std::string> selected_filaments(const ProfileSelection& selection)
{
    std::vector<std::string> filaments;
    if (selection.filament.empty())
        return filaments;
    filaments.reserve(1 + selection.additional_filaments.size());
    filaments.push_back(selection.filament);
    for (const std::string& filament : selection.additional_filaments) {
        if (filament.empty() || filaments.size() >= max_filament_slots)
            continue;
        filaments.push_back(filament);
    }
    return filaments;
}

inline std::vector<std::uint32_t> normalized_filament_map(const ProfileSelection& selection)
{
    const std::size_t count = selected_filaments(selection).size();
    if (selection.filament_map.size() == count)
        return selection.filament_map;
    return std::vector<std::uint32_t>(count, 1);
}

// Preset names are snapshotted before crossing into the slicing thread. The
// Wt session owns this object, while the job keeps only its value copy.
class ProjectSettings
{
public:
    ProfileSelection snapshot() const
    {
        std::lock_guard lock(m_mutex);
        return m_selection;
    }

    void set(ProfileSelection selection)
    {
        std::lock_guard lock(m_mutex);
        if (same(m_selection, selection))
            return;
        m_selection = std::move(selection);
        ++m_revision;
    }

    void commit(ProfileSelection selection)
    {
        std::lock_guard lock(m_mutex);
        if (same(m_selection, selection))
            return;
        remember(m_selection);
        m_selection = std::move(selection);
        ++m_revision;
    }

    bool undo()
    {
        std::lock_guard lock(m_mutex);
        if (m_undo.empty())
            return false;
        m_redo.push_back(m_selection);
        m_selection = std::move(m_undo.back());
        m_undo.pop_back();
        ++m_revision;
        return true;
    }

    bool redo()
    {
        std::lock_guard lock(m_mutex);
        if (m_redo.empty())
            return false;
        if (m_undo.size() == 50)
            m_undo.erase(m_undo.begin());
        m_undo.push_back(m_selection);
        m_selection = std::move(m_redo.back());
        m_redo.pop_back();
        ++m_revision;
        return true;
    }

    bool can_undo() const
    {
        std::lock_guard lock(m_mutex);
        return !m_undo.empty();
    }

    bool can_redo() const
    {
        std::lock_guard lock(m_mutex);
        return !m_redo.empty();
    }

    std::uint64_t revision() const
    {
        std::lock_guard lock(m_mutex);
        return m_revision;
    }

    void clear_history()
    {
        std::lock_guard lock(m_mutex);
        m_undo.clear();
        m_redo.clear();
    }

    std::vector<SavedOverrideSet> saved_sets() const
    {
        std::lock_guard lock(m_mutex);
        return m_saved_sets;
    }

    void restore_saved_sets(std::vector<SavedOverrideSet> sets)
    {
        std::lock_guard lock(m_mutex);
        m_saved_sets.clear();
        for (SavedOverrideSet& set : sets) {
            set.name = clean_name(std::move(set.name));
            if (set.name.empty())
                continue;
            const auto duplicate = std::find_if(m_saved_sets.begin(), m_saved_sets.end(), [&](const SavedOverrideSet& existing) {
                return existing.name == set.name;
            });
            if (duplicate == m_saved_sets.end())
                m_saved_sets.push_back(std::move(set));
        }
    }

    std::string save_set(std::string name)
    {
        PrintOverrides overrides;
        NativeOverrideMap native_overrides;
        {
            std::lock_guard lock(m_mutex);
            overrides = m_selection.overrides;
            native_overrides = m_selection.native_overrides;
        }
        return save_set(std::move(name), std::move(overrides), std::move(native_overrides));
    }

    std::string save_set(std::string name, PrintOverrides overrides,
                         NativeOverrideMap native_overrides = {})
    {
        name = clean_name(std::move(name));
        if (name.empty())
            return {};
        std::lock_guard lock(m_mutex);
        const auto existing = std::find_if(m_saved_sets.begin(), m_saved_sets.end(), [&](const SavedOverrideSet& set) {
            return set.name == name;
        });
        if (existing == m_saved_sets.end())
            m_saved_sets.push_back({name, std::move(overrides), std::move(native_overrides)});
        else {
            existing->overrides = std::move(overrides);
            existing->native_overrides = std::move(native_overrides);
        }
        return name;
    }

    bool apply_set(const std::string& name, ProfileSelection& selection) const
    {
        std::lock_guard lock(m_mutex);
        const auto found = std::find_if(m_saved_sets.begin(), m_saved_sets.end(), [&](const SavedOverrideSet& set) {
            return set.name == name;
        });
        if (found == m_saved_sets.end())
            return false;
        selection.overrides = found->overrides;
        selection.native_overrides = found->native_overrides;
        return true;
    }

    bool remove_set(const std::string& name)
    {
        std::lock_guard lock(m_mutex);
        const auto found = std::find_if(m_saved_sets.begin(), m_saved_sets.end(), [&](const SavedOverrideSet& set) {
            return set.name == name;
        });
        if (found == m_saved_sets.end())
            return false;
        m_saved_sets.erase(found);
        return true;
    }

private:
    mutable std::mutex m_mutex;
    ProfileSelection    m_selection;
    std::vector<ProfileSelection> m_undo;
    std::vector<ProfileSelection> m_redo;
    std::vector<SavedOverrideSet>  m_saved_sets;
    std::uint64_t                  m_revision{0};

    static bool same(const ProfileSelection& left, const ProfileSelection& right)
    {
        return left.printer == right.printer && left.process == right.process && left.filament == right.filament &&
               left.vendor == right.vendor && left.overrides == right.overrides &&
               left.native_overrides == right.native_overrides &&
               left.additional_filaments == right.additional_filaments && left.filament_map == right.filament_map &&
               left.filament_overrides == right.filament_overrides;
    }

    void remember(const ProfileSelection& selection)
    {
        if (m_undo.size() == 50)
            m_undo.erase(m_undo.begin());
        m_undo.push_back(selection);
        m_redo.clear();
    }

    static std::string clean_name(std::string name)
    {
        const auto first = std::find_if_not(name.begin(), name.end(), [](unsigned char c) { return std::isspace(c); });
        const auto last  = std::find_if_not(name.rbegin(), name.rend(), [](unsigned char c) { return std::isspace(c); }).base();
        if (first >= last)
            return {};

        std::string clean;
        const std::size_t begin = static_cast<std::size_t>(first - name.begin());
        const std::size_t end   = static_cast<std::size_t>(last - name.begin());
        for (std::size_t index = begin; index < end && clean.size() < 64;) {
            const unsigned char c = static_cast<unsigned char>(name[index]);
            if (c < 0x20 || c == 0x7f) {
                if (!clean.empty() && clean.back() != ' ')
                    clean.push_back(' ');
                ++index;
                continue;
            }

            std::size_t length = 1;
            if ((c & 0xe0) == 0xc0)
                length = 2;
            else if ((c & 0xf0) == 0xe0)
                length = 3;
            else if ((c & 0xf8) == 0xf0)
                length = 4;
            if (index + length > end || clean.size() + length > 64)
                break;
            clean.append(name, index, length);
            index += length;
        }
        while (!clean.empty() && clean.back() == ' ')
            clean.pop_back();
        return clean;
    }
};

} // namespace orca::web
