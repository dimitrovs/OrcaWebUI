#include "ProfilePersistence.hpp"

#include "CookieCodec.hpp"
#include "PrintOverrides.hpp"

#include <algorithm>
#include <cstdint>
#include <set>
#include <utility>

namespace orca::web {
namespace {

constexpr char magic_v1[] = {'O', 'W', 'P', '1'};
constexpr char magic_v2[] = {'O', 'W', 'P', '2'};
constexpr char magic[] = {'O', 'W', 'P', '3'};
constexpr std::size_t max_saved_sets = 64;
constexpr std::size_t max_override_entries = 512;
constexpr std::size_t max_key_bytes = 128;
constexpr std::size_t max_value_bytes = 16 * 1024;
constexpr std::size_t cookie_chunk_size = 2800;
constexpr std::size_t max_cookie_chunks = 64;
constexpr std::size_t max_cookie_payload_bytes = 128 * 1024;

bool valid_native_key(std::string_view key)
{
    return !key.empty() && key.size() <= max_key_bytes &&
           std::all_of(key.begin(), key.end(), [](unsigned char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
           });
}

void append_u32(std::string& output, std::uint32_t value)
{
    for (unsigned int shift = 0; shift < 32; shift += 8)
        output.push_back(static_cast<char>((value >> shift) & 0xffU));
}

bool read_u32(std::string_view& input, std::uint32_t& value)
{
    if (input.size() < 4)
        return false;
    value = 0;
    for (unsigned int shift = 0; shift < 32; shift += 8)
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(input[shift / 8])) << shift;
    input.remove_prefix(4);
    return true;
}

void append_block(std::string& output, std::string_view value)
{
    append_u32(output, static_cast<std::uint32_t>(value.size()));
    output.append(value);
}

bool read_block(std::string_view& input, std::size_t maximum, std::string_view& value)
{
    std::uint32_t size = 0;
    if (!read_u32(input, size) || size > maximum || input.size() < size)
        return false;
    value = input.substr(0, size);
    input.remove_prefix(size);
    return true;
}

bool append_overrides(std::string& output, const PrintOverrides& overrides)
{
    if (!parse_print_overrides(overrides).ok)
        return false;
    append_u32(output, static_cast<std::uint32_t>(overrides.size()));
    for (const auto& [key, value] : overrides) {
        append_block(output, key);
        append_block(output, value);
    }
    return output.size() <= max_profile_state_bytes;
}

bool read_overrides(std::string_view& input, PrintOverrides& overrides, std::string& error)
{
    std::uint32_t count = 0;
    if (!read_u32(input, count) || count > max_override_entries) {
        error = "An override list has an invalid entry count.";
        return false;
    }
    std::set<std::string, std::less<>> seen;
    for (std::uint32_t index = 0; index < count; ++index) {
        std::string_view key;
        std::string_view value;
        if (!read_block(input, max_key_bytes, key) || key.empty() ||
            !read_block(input, max_value_bytes, value) || !seen.emplace(key).second) {
            error = "An override entry is truncated, oversized or repeated.";
            return false;
        }
        overrides.emplace(key, value);
    }
    const ParsedPrintOverrides parsed = parse_print_overrides(overrides);
    if (!parsed.ok) {
        error = parsed.error;
        return false;
    }
    overrides = parsed.values;
    return true;
}

bool append_native_overrides(std::string& output, const NativeOverrideMap& overrides)
{
    if (overrides.size() > max_override_entries)
        return false;
    append_u32(output, static_cast<std::uint32_t>(overrides.size()));
    for (const auto& [key, value] : overrides) {
        if (!valid_native_key(key) || value.size() > max_value_bytes ||
            value.find('\0') != std::string::npos)
            return false;
        append_block(output, key);
        append_block(output, value);
    }
    return output.size() <= max_profile_state_bytes;
}

bool read_native_overrides(std::string_view& input, NativeOverrideMap& overrides, std::string& error)
{
    overrides.clear();
    std::uint32_t count = 0;
    if (!read_u32(input, count) || count > max_override_entries) {
        error = "An additional native override list has an invalid entry count.";
        return false;
    }
    std::set<std::string, std::less<>> seen;
    for (std::uint32_t index = 0; index < count; ++index) {
        std::string_view key;
        std::string_view value;
        if (!read_block(input, max_key_bytes, key) || !valid_native_key(key) ||
            !read_block(input, max_value_bytes, value) || value.find('\0') != std::string_view::npos ||
            !seen.emplace(key).second) {
            error = "An additional native override is truncated, oversized, invalid or repeated.";
            return false;
        }
        overrides.emplace(key, value);
    }
    return true;
}

bool append_filament_overrides(std::string& output, const std::vector<PrintOverrides>& overrides)
{
    if (overrides.size() > max_filament_slots)
        return false;
    append_u32(output, static_cast<std::uint32_t>(overrides.size()));
    for (const PrintOverrides& slot : overrides) {
        for (const auto& [key, value] : slot) {
            if (!is_filament_slot_override_key(key))
                return false;
        }
        if (!append_overrides(output, slot))
            return false;
    }
    return output.size() <= max_profile_state_bytes;
}

bool read_filament_overrides(std::string_view& input, std::vector<PrintOverrides>& overrides, std::string& error)
{
    overrides.clear();
    std::uint32_t count = 0;
    if (!read_u32(input, count) || count > max_filament_slots) {
        error = "The per-filament override list has an invalid slot count.";
        return false;
    }
    overrides.reserve(count);
    for (std::uint32_t slot = 0; slot < count; ++slot) {
        PrintOverrides values;
        if (!read_overrides(input, values, error))
            return false;
        for (const auto& [key, value] : values) {
            if (!is_filament_slot_override_key(key)) {
                error = "A per-filament override is not a filament-level setting: " + key;
                return false;
            }
        }
        overrides.push_back(std::move(values));
    }
    return true;
}

} // namespace

std::string serialize_profile_state(const ProfileSelection& selection,
                                    const std::vector<SavedOverrideSet>& saved_sets)
{
    if (saved_sets.size() > max_saved_sets)
        return {};
    if (!selection.filament_overrides.empty() &&
        selection.filament_overrides.size() != selected_filaments(selection).size())
        return {};
    std::string output(magic, sizeof(magic));
    if (!append_overrides(output, selection.overrides))
        return {};
    append_u32(output, static_cast<std::uint32_t>(saved_sets.size()));
    for (const SavedOverrideSet& set : saved_sets) {
        if (set.name.empty() || set.name.size() > 64)
            return {};
        append_block(output, set.name);
        if (!append_overrides(output, set.overrides))
            return {};
    }
    if (!append_native_overrides(output, selection.native_overrides))
        return {};
    for (const SavedOverrideSet& set : saved_sets) {
        if (!append_native_overrides(output, set.native_overrides))
            return {};
    }
    if (!append_filament_overrides(output, selection.filament_overrides))
        return {};
    return output.size() <= max_profile_state_bytes ? output : std::string{};
}

bool parse_profile_state(std::string_view bytes, ProfileSelection& selection,
                         std::vector<SavedOverrideSet>& saved_sets, std::string& error)
{
    saved_sets.clear();
    if (bytes.size() < sizeof(magic) || bytes.size() > max_profile_state_bytes) {
        error = "The stored profile state is invalid or too large.";
        return false;
    }
    const bool v1 = bytes.substr(0, sizeof(magic_v1)) == std::string_view(magic_v1, sizeof(magic_v1));
    const bool v2 = bytes.substr(0, sizeof(magic_v2)) == std::string_view(magic_v2, sizeof(magic_v2));
    const bool current = bytes.substr(0, sizeof(magic)) == std::string_view(magic, sizeof(magic));
    if (!v1 && !v2 && !current) {
        error = "The stored profile state is invalid or too large.";
        return false;
    }
    bytes.remove_prefix(sizeof(magic));
    PrintOverrides overrides;
    if (!read_overrides(bytes, overrides, error)) {
        return false;
    }
    selection.overrides = std::move(overrides);
    selection.native_overrides.clear();
    selection.filament_overrides.clear();

    std::uint32_t set_count = 0;
    if (!read_u32(bytes, set_count) || set_count > max_saved_sets) {
        error = "The stored setting-set list is invalid.";
        return false;
    }
    std::set<std::string, std::less<>> names;
    for (std::uint32_t index = 0; index < set_count; ++index) {
        std::string_view name;
        if (!read_block(bytes, 64, name) || name.empty() || !names.emplace(name).second) {
            error = "The stored setting-set name is invalid.";
            return false;
        }
        SavedOverrideSet set;
        set.name = std::string(name);
        if (!read_overrides(bytes, set.overrides, error)) {
            return false;
        }
        saved_sets.push_back(std::move(set));
    }
    if (v2 || current) {
        if (!read_native_overrides(bytes, selection.native_overrides, error))
            return false;
        for (SavedOverrideSet& set : saved_sets) {
            if (!read_native_overrides(bytes, set.native_overrides, error))
                return false;
        }
    }
    if (current && !read_filament_overrides(bytes, selection.filament_overrides, error))
        return false;
    if (!bytes.empty()) {
        error = "The stored profile state contains trailing data.";
        return false;
    }
    return true;
}

std::vector<std::string> serialize_profile_state_cookies(const ProfileSelection& selection,
                                                         const std::vector<SavedOverrideSet>& saved_sets)
{
    const std::string serialized = serialize_profile_state(selection, saved_sets);
    if (serialized.empty())
        return {};
    const std::string encoded = encode_cookie_component(serialized);
    if (encoded.empty() || encoded.size() > cookie_chunk_size * max_cookie_chunks)
        return {};
    std::vector<std::string> chunks;
    chunks.reserve((encoded.size() + cookie_chunk_size - 1) / cookie_chunk_size);
    for (std::size_t offset = 0; offset < encoded.size(); offset += cookie_chunk_size)
        chunks.push_back(encoded.substr(offset, cookie_chunk_size));
    return chunks;
}

bool parse_profile_state_cookies(const std::vector<std::string>& chunks, ProfileSelection& selection,
                                 std::vector<SavedOverrideSet>& saved_sets, std::string& error)
{
    if (chunks.empty() || chunks.size() > max_cookie_chunks) {
        error = "The stored profile cookie chunks are missing or excessive.";
        return false;
    }
    std::string encoded;
    for (const std::string& chunk : chunks) {
        if (chunk.empty() || encoded.size() + chunk.size() > max_cookie_payload_bytes) {
            error = "The stored profile cookie data is empty or too large.";
            return false;
        }
        encoded += chunk;
    }
    std::string serialized;
    if (!decode_cookie_component(encoded, serialized)) {
        error = "The stored profile cookie data contains invalid encoding.";
        return false;
    }
    return parse_profile_state(serialized, selection, saved_sets, error);
}

} // namespace orca::web
