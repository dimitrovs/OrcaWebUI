#include "PrinterConnection.hpp"

#include <algorithm>
#include <cctype>

namespace orca::web {

const char* printer_host_name(PrinterHostType host)
{
    switch (host) {
    case PrinterHostType::moonraker: return "Moonraker";
    case PrinterHostType::octoprint: return "OctoPrint";
    case PrinterHostType::prusalink: return "PrusaLink";
    case PrinterHostType::prusaconnect: return "PrusaConnect";
    }
    return "Printer";
}

NormalizedEndpoint normalize_printer_endpoint(const std::string& input, PrinterHostType host_type)
{
    NormalizedEndpoint result;
    const auto not_space = [](unsigned char c) { return !std::isspace(c); };
    const auto first = std::find_if(input.begin(), input.end(), not_space);
    const auto last  = std::find_if(input.rbegin(), input.rend(), not_space).base();
    std::string value(first, last);

    while (!value.empty() && value.back() == '/')
        value.pop_back();

    const bool http  = value.rfind("http://", 0) == 0;
    const bool https = value.rfind("https://", 0) == 0;
    const auto scheme_end = value.find("://");
    const std::string authority = scheme_end == std::string::npos ? std::string{} : value.substr(scheme_end + 3);
    const std::string host_name = authority.substr(0, authority.find('/'));
    const bool safe_characters = std::none_of(value.begin(), value.end(), [](unsigned char c) {
        return std::iscntrl(c) || std::isspace(c);
    });
    const bool forbidden = value.find('@') != std::string::npos || value.find('?') != std::string::npos ||
                           value.find('#') != std::string::npos;
    if (value.size() > 2048 || (!http && !https) || host_name.empty() || !safe_characters || forbidden) {
        result.error = std::string("Enter an http:// or https:// ") +
                       printer_host_name(host_type) +
                       " address without credentials, a query, or a fragment.";
        return result;
    }

    result.valid    = true;
    result.endpoint = std::move(value);
    return result;
}

NormalizedEndpoint normalize_moonraker_endpoint(const std::string& input)
{
    return normalize_printer_endpoint(input, PrinterHostType::moonraker);
}

NormalizedEndpoint normalize_octoprint_endpoint(const std::string& input)
{
    return normalize_printer_endpoint(input, PrinterHostType::octoprint);
}

std::string resolve_endpoint_url(const std::string& endpoint, const std::string& reference)
{
    if (reference.rfind("http://", 0) == 0 || reference.rfind("https://", 0) == 0)
        return reference;
    const auto scheme = endpoint.find("://");
    if (scheme == std::string::npos)
        return {};
    if (!reference.empty() && reference.front() == '/') {
        const auto path_start = endpoint.find('/', scheme + 3);
        return endpoint.substr(0, path_start) + reference;
    }
    return endpoint + "/" + reference;
}

} // namespace orca::web
