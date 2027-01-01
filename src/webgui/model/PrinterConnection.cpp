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
    case PrinterHostType::duet: return "Duet";
    case PrinterHostType::astrobox: return "AstroBox";
    case PrinterHostType::esp3d: return "ESP3D";
    case PrinterHostType::flashair: return "FlashAir";
    case PrinterHostType::flashforge: return "Flashforge";
    }
    return "Printer";
}

const char* printer_host_cookie_value(PrinterHostType host)
{
    switch (host) {
    case PrinterHostType::moonraker: return "moonraker";
    case PrinterHostType::octoprint: return "octoprint";
    case PrinterHostType::prusalink: return "prusalink";
    case PrinterHostType::prusaconnect: return "prusaconnect";
    case PrinterHostType::duet: return "duet";
    case PrinterHostType::astrobox: return "astrobox";
    case PrinterHostType::esp3d: return "esp3d";
    case PrinterHostType::flashair: return "flashair";
    case PrinterHostType::flashforge: return "flashforge";
    }
    return "moonraker";
}

bool parse_printer_host_cookie(const std::string& value, PrinterHostType& host)
{
    for (PrinterHostType candidate : {PrinterHostType::moonraker, PrinterHostType::octoprint,
                                      PrinterHostType::prusalink, PrinterHostType::prusaconnect,
                                      PrinterHostType::duet, PrinterHostType::astrobox,
                                      PrinterHostType::esp3d, PrinterHostType::flashair,
                                      PrinterHostType::flashforge}) {
        if (value == printer_host_cookie_value(candidate)) {
            host = candidate;
            return true;
        }
    }
    return false;
}

bool printer_host_starts_print(PrinterHostType host)
{
    return host != PrinterHostType::flashair;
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

    if (host_type == PrinterHostType::flashforge && !value.empty() && value.find("://") == std::string::npos)
        value = "http://" + value;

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
    if (host_type == PrinterHostType::esp3d && https) {
        result.error = "ESP3D addresses must use http:// because its print host client does not support HTTPS.";
        return result;
    }
    if (host_type == PrinterHostType::flashforge && https) {
        result.error = "Flashforge addresses must use http:// because its local API client uses HTTP on port 8898.";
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
