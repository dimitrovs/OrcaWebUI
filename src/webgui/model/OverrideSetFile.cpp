#include "OverrideSetFile.hpp"

#include "PrintOverrides.hpp"

#include <algorithm>
#include <functional>
#include <iomanip>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace orca::web {
namespace {

constexpr std::size_t max_file_size = 256 * 1024;
constexpr std::size_t max_lines     = 512;
constexpr std::size_t max_key_size = 128;
constexpr std::size_t max_value_size = 16 * 1024;
constexpr const char* file_header = "# OrcaSlicer Web override set v1";

std::string escape_value(std::string_view value)
{
    std::ostringstream output;
    for (const unsigned char c : value) {
        if (c == '\\')
            output << "\\\\";
        else if (c == '\n')
            output << "\\n";
        else if (c == '\r')
            output << "\\r";
        else if (c == '\t')
            output << "\\t";
        else if (c < 0x20 || c == 0x7f)
            output << "\\x" << std::hex << std::uppercase << std::setw(2) << std::setfill('0')
                   << static_cast<unsigned int>(c) << std::dec << std::nouppercase;
        else
            output << static_cast<char>(c);
    }
    return output.str();
}

int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

bool unescape_value(std::string_view encoded, std::string& value)
{
    value.clear();
    value.reserve(encoded.size());
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        const char c = encoded[index];
        if (c != '\\') {
            value.push_back(c);
            continue;
        }
        if (++index == encoded.size())
            return false;
        switch (encoded[index]) {
        case '\\': value.push_back('\\'); break;
        case 'n': value.push_back('\n'); break;
        case 'r': value.push_back('\r'); break;
        case 't': value.push_back('\t'); break;
        case 'x': {
            if (index + 2 >= encoded.size())
                return false;
            const int high = hex_value(encoded[index + 1]);
            const int low  = hex_value(encoded[index + 2]);
            if (high < 0 || low < 0)
                return false;
            value.push_back(static_cast<char>((high << 4) | low));
            index += 2;
            break;
        }
        default: return false;
        }
    }
    return true;
}

std::string_view trim_key(std::string_view key)
{
    while (!key.empty() && (key.front() == ' ' || key.front() == '\t'))
        key.remove_prefix(1);
    while (!key.empty() && (key.back() == ' ' || key.back() == '\t'))
        key.remove_suffix(1);
    return key;
}

bool is_supported_override(std::string_view key)
{
    return std::any_of(std::begin(supported_print_override_keys), std::end(supported_print_override_keys),
                       [&](const char* supported) { return key == supported; });
}

ParsedOverrideSetFile failure(std::string message)
{
    ParsedOverrideSetFile result;
    result.error = std::move(message);
    return result;
}

} // namespace

std::string serialize_override_set(const std::string& name, const ProfileSelection& selection)
{
    const ParsedPrintOverrides parsed = parse_print_overrides(selection.overrides);
    if (!parsed.ok)
        return {};

    std::ostringstream output;
    output << file_header << '\n';
    output << "name=" << escape_value(name.empty() ? "Imported overrides" : name) << '\n';
    output << "vendor=" << escape_value(selection.vendor) << '\n';
    output << "printer=" << escape_value(selection.printer) << '\n';
    output << "process=" << escape_value(selection.process) << '\n';
    output << "filament=" << escape_value(selection.filament) << '\n';
    for (const auto& [key, value] : parsed.values)
        output << key << '=' << escape_value(value) << '\n';
    return output.str();
}

ParsedOverrideSetFile parse_override_set_file(const std::string& contents)
{
    if (contents.empty())
        return failure("The override file is empty.");
    if (contents.size() > max_file_size)
        return failure("The override file is larger than 256 KiB.");
    if (contents.find('\0') != std::string::npos)
        return failure("The override file contains binary data.");

    std::istringstream input(contents);
    std::string line;
    if (!std::getline(input, line))
        return failure("The override file is empty.");
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    if (line != file_header)
        return failure("This is not an OrcaSlicer Web override set file.");

    ParsedOverrideSetFile result;
    std::set<std::string, std::less<>> seen_keys;
    std::size_t line_count = 1;
    while (std::getline(input, line)) {
        if (++line_count > max_lines)
            return failure("The override file contains too many lines.");
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line.front() == '#')
            continue;

        const std::size_t separator = line.find('=');
        if (separator == std::string::npos)
            return failure("Every line in an override file must use key = value syntax.");
        const std::string_view key = trim_key(std::string_view(line).substr(0, separator));
        const std::string_view encoded = trim_key(std::string_view(line).substr(separator + 1));
        if (key.empty() || key.size() > max_key_size)
            return failure("The override file contains an invalid key.");
        std::string key_text(key);
        if (!seen_keys.insert(key_text).second)
            return failure("The override file repeats the key " + key_text + ".");
        if (encoded.size() > max_value_size)
            return failure("The value for " + key_text + " is too long.");

        std::string decoded;
        if (!unescape_value(encoded, decoded))
            return failure("The value for " + key_text + " contains an invalid escape sequence.");
        if (key == "name")
            result.value.name = std::move(decoded);
        else if (key == "vendor")
            result.value.vendor = std::move(decoded);
        else if (key == "printer")
            result.value.printer = std::move(decoded);
        else if (key == "process")
            result.value.process = std::move(decoded);
        else if (key == "filament")
            result.value.filament = std::move(decoded);
        else if (is_supported_override(key))
            result.value.overrides[key_text] = std::move(decoded);
        else
            return failure("The override file contains the unknown key " + key_text + ".");
    }

    if (result.value.overrides.empty())
        return failure("The override file does not contain any print overrides.");
    if (result.value.name.empty())
        result.value.name = "Imported overrides";
    const ParsedPrintOverrides parsed = parse_print_overrides(result.value.overrides);
    if (!parsed.ok)
        return failure(parsed.error);
    result.value.overrides = parsed.values;
    result.ok = true;
    return result;
}

} // namespace orca::web
