#include "slic3r/Utils/PrintHost.hpp"

#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/Utils/AstroBox.hpp"
#include "slic3r/Utils/Duet.hpp"
#include "slic3r/Utils/ESP3D.hpp"
#include "slic3r/Utils/FlashAir.hpp"
#include "slic3r/Utils/Flashforge.hpp"
#include "slic3r/Utils/Moonraker.hpp"
#include "slic3r/Utils/OctoPrint.hpp"

#include <libslic3r/AppConfig.hpp>
#include <libslic3r/PrintConfig.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>

#include <sstream>
#include <string>

namespace Slic3r::GUI {

AppConfig* get_app_config()
{
    static AppConfig config;
    return &config;
}

wxString from_u8(const std::string& value)
{
    return wxString::FromUTF8(value);
}

std::string into_u8(const wxString& value)
{
    return value.utf8();
}

WebPrintHostApplication& wxGetApp()
{
    static WebPrintHostApplication application;
    return application;
}

} // namespace Slic3r::GUI

namespace Slic3r {

PrintHost::~PrintHost() = default;

PrintHost* PrintHost::get_print_host(DynamicPrintConfig* config)
{
    if (config == nullptr)
        return nullptr;
    const auto* host_type = config->option<ConfigOptionEnum<PrintHostType>>("host_type");
    switch (host_type == nullptr ? htOctoPrint : host_type->value) {
    case htPrusaLink: return new PrusaLink(config);
    case htPrusaConnect: return new PrusaConnect(config);
    case htMoonraker: return new Moonraker(config);
    case htOctoPrint: return new OctoPrint(config);
    case htDuet: return new Duet(config);
    case htAstroBox: return new AstroBox(config);
    case htESP3D: return new ESP3D(config);
    case htFlashAir: return new FlashAir(config);
    case htFlashforge: return new Flashforge(config);
    default: return nullptr;
    }
}

std::string PrintHost::get_print_host_webui(DynamicPrintConfig* config)
{
    if (config == nullptr)
        return {};
    std::string url = config->opt_string("print_host_webui");
    if (url.empty())
        url = config->opt_string("print_host");
    if (url.empty())
        return {};
    if (!boost::algorithm::istarts_with(url, "http") && !boost::algorithm::istarts_with(url, "file:"))
        url = "http://" + url;
    return url;
}

int PrintHost::get_err_code_from_body(const std::string& body)
{
    boost::property_tree::ptree root;
    std::istringstream stream(body);
    try {
        boost::property_tree::read_json(stream, root);
    } catch (...) {
        return -1;
    }
    return root.get<int>("err", 0);
}

wxString PrintHost::format_error(const std::string& body, const std::string& error, unsigned status) const
{
    if (status != 0) {
        std::string reason;
        boost::property_tree::ptree root;
        std::istringstream stream(body);
        try {
            boost::property_tree::read_json(stream, root);
            reason = root.get<std::string>("error.message", "");
        } catch (...) {
        }
        if (reason.empty())
            reason = body;
        return wxString::FromUTF8("HTTP " + std::to_string(status) + (reason.empty() ? "" : ": " + reason));
    }
    if (error.find("curl:Timeout was reached") != std::string::npos)
        return timed_out_message();
    return wxString::FromUTF8(error);
}

wxString PrintHost::timed_out_message()
{
    return wxString::FromUTF8("Connection timed out. Check the printer network connection.");
}

} // namespace Slic3r
