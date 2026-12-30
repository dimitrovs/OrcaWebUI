#pragma once

#include <string>
#include <string_view>

namespace orca::web {

std::string encode_cookie_component(std::string_view value);
bool        decode_cookie_component(std::string_view encoded, std::string& value);

} // namespace orca::web
