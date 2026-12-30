#pragma once

#include "ProjectSettings.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace orca::web {

inline constexpr std::size_t max_profile_state_bytes = 32 * 1024;

std::string serialize_profile_state(const ProfileSelection& selection,
                                    const std::vector<SavedOverrideSet>& saved_sets);
bool parse_profile_state(std::string_view bytes, ProfileSelection& selection,
                         std::vector<SavedOverrideSet>& saved_sets, std::string& error);

std::vector<std::string> serialize_profile_state_cookies(const ProfileSelection& selection,
                                                         const std::vector<SavedOverrideSet>& saved_sets);
bool parse_profile_state_cookies(const std::vector<std::string>& chunks, ProfileSelection& selection,
                                 std::vector<SavedOverrideSet>& saved_sets, std::string& error);

} // namespace orca::web
