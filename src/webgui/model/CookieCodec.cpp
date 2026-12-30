#include "CookieCodec.hpp"

namespace orca::web {
namespace {

int hex_digit(char value)
{
    if (value >= '0' && value <= '9')
        return value - '0';
    if (value >= 'a' && value <= 'f')
        return value - 'a' + 10;
    if (value >= 'A' && value <= 'F')
        return value - 'A' + 10;
    return -1;
}

} // namespace

std::string encode_cookie_component(std::string_view value)
{
    std::string encoded;
    for (const unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            encoded.push_back(static_cast<char>(c));
            continue;
        }
        encoded.push_back('%');
        encoded.push_back("0123456789ABCDEF"[c >> 4]);
        encoded.push_back("0123456789ABCDEF"[c & 0x0f]);
    }
    return encoded;
}

bool decode_cookie_component(std::string_view encoded, std::string& value)
{
    value.clear();
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        if (encoded[index] != '%') {
            value.push_back(encoded[index]);
            continue;
        }
        if (index + 2 >= encoded.size())
            return false;
        const int high = hex_digit(encoded[index + 1]);
        const int low = hex_digit(encoded[index + 2]);
        if (high < 0 || low < 0)
            return false;
        value.push_back(static_cast<char>((high << 4) | low));
        index += 2;
    }
    return true;
}

} // namespace orca::web
