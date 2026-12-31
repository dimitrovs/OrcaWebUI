#include "PrinterHostJob.hpp"

#include "slic3r/Utils/PrintHost.hpp"

#include <libslic3r/PrintConfig.hpp>

#include <boost/filesystem/path.hpp>
#include <wx/string.h>

#include <algorithm>
#include <exception>
#include <memory>
#include <utility>

namespace orca::web {
namespace {

std::string upstream_endpoint(const PrinterHostRequest& request)
{
    if (request.host == PrinterHostType::flashforge &&
        (request.serial_number.empty() || request.api_key.empty())) {
        std::string endpoint = request.endpoint;
        const auto scheme = endpoint.find("://");
        if (scheme != std::string::npos)
            endpoint.erase(0, scheme + 3);
        const auto path = endpoint.find('/');
        if (path != std::string::npos)
            endpoint.erase(path);
        if (endpoint.size() > 2 && endpoint.front() == '[') {
            const auto bracket = endpoint.find(']');
            if (bracket != std::string::npos)
                endpoint.erase(bracket + 1);
        } else {
            const auto port = endpoint.rfind(':');
            if (port != std::string::npos && endpoint.find(':') == port)
                endpoint.erase(port);
        }
        return endpoint;
    }
    // ESP3D's client always prepends http:// to print_host. The Wt connection
    // model stores canonical HTTP(S) URLs, so pass it only the authority here.
    if (request.host == PrinterHostType::esp3d) {
        if (request.endpoint.rfind("http://", 0) == 0)
            return request.endpoint.substr(7);
        if (request.endpoint.rfind("https://", 0) == 0)
            return request.endpoint.substr(8);
    }
    return request.endpoint;
}

std::unique_ptr<Slic3r::PrintHost> make_print_host(const PrinterHostRequest& request)
{
    Slic3r::DynamicPrintConfig config;
    Slic3r::PrintHostType host_type = Slic3r::htMoonraker;
    switch (request.host) {
    case PrinterHostType::moonraker: host_type = Slic3r::htMoonraker; break;
    case PrinterHostType::octoprint: host_type = Slic3r::htOctoPrint; break;
    case PrinterHostType::prusalink: host_type = Slic3r::htPrusaLink; break;
    case PrinterHostType::prusaconnect: host_type = Slic3r::htPrusaConnect; break;
    case PrinterHostType::duet: host_type = Slic3r::htDuet; break;
    case PrinterHostType::astrobox: host_type = Slic3r::htAstroBox; break;
    case PrinterHostType::esp3d: host_type = Slic3r::htESP3D; break;
    case PrinterHostType::flashair: host_type = Slic3r::htFlashAir; break;
    case PrinterHostType::flashforge: host_type = Slic3r::htFlashforge; break;
    }
    config.set_key_value("host_type", new Slic3r::ConfigOptionEnum<Slic3r::PrintHostType>(host_type));
    config.set_key_value("print_host", new Slic3r::ConfigOptionString(upstream_endpoint(request)));
    config.set_key_value("printhost_apikey", new Slic3r::ConfigOptionString(request.api_key));
    config.set_key_value("flashforge_serial_number", new Slic3r::ConfigOptionString(request.serial_number));
    config.set_key_value("printhost_cafile", new Slic3r::ConfigOptionString());
    config.set_key_value("printhost_authorization_type",
                         new Slic3r::ConfigOptionEnum<Slic3r::AuthorizationType>(Slic3r::atKeyPassword));
    config.set_key_value("printhost_user", new Slic3r::ConfigOptionString());
    config.set_key_value("printhost_password", new Slic3r::ConfigOptionString());
    config.set_key_value("printhost_ssl_ignore_revoke", new Slic3r::ConfigOptionBool(false));
    return std::unique_ptr<Slic3r::PrintHost>(Slic3r::PrintHost::get_print_host(&config));
}

std::string host_label(PrinterHostType host)
{
    return printer_host_name(host);
}

} // namespace

PrinterHostResult test_printer_host(const PrinterHostRequest& request)
{
    PrinterHostResult result;
    try {
        const auto host = make_print_host(request);
        if (!host) {
            result.message = "The " + host_label(request.host) + " print host is unavailable in this build.";
            return result;
        }
        wxString message;
        result.ok = host->test(message);
        if (result.ok) {
            result.message = host->get_test_ok_msg().utf8();
            if (result.message.empty())
                result.message = "Connection to " + host_label(request.host) + " is working correctly.";
        } else {
            wxString failed = host->get_test_failed_msg(message);
            result.message = failed.utf8();
            if (result.message.empty())
                result.message = message.utf8();
            if (result.message.empty())
                result.message = "Could not connect to " + host_label(request.host) + ".";
        }
    } catch (const std::exception& error) {
        result.ok = false;
        result.message = error.what();
    } catch (...) {
        result.ok = false;
        result.message = "The printer host request failed.";
    }
    return result;
}

PrinterHostResult upload_printer_file(const PrinterHostRequest& request,
                                      const std::filesystem::path& source_path,
                                      const std::string& upload_name,
                                      PrinterHostProgressCallback progress,
                                      std::atomic_bool* canceled)
{
    PrinterHostResult result;
    try {
        if (source_path.empty() || upload_name.empty()) {
            result.message = "No G-code file is available to upload.";
            return result;
        }
        std::error_code error;
        if (!std::filesystem::is_regular_file(source_path, error) || error) {
            result.message = "The G-code file is missing or unreadable.";
            return result;
        }

        const auto host = make_print_host(request);
        if (!host) {
            result.message = "The " + host_label(request.host) + " print host is unavailable in this build.";
            return result;
        }

        Slic3r::PrintHostUpload upload;
        upload.source_path = boost::filesystem::path(source_path.string());
        upload.upload_path = boost::filesystem::path(upload_name);
        upload.storage = request.host == PrinterHostType::moonraker ? "gcodes" : std::string();
        const bool starts_print = host->get_post_upload_actions().has(Slic3r::PrintHostPostUploadAction::StartPrint);
        upload.post_action = starts_print ? Slic3r::PrintHostPostUploadAction::StartPrint
                                          : Slic3r::PrintHostPostUploadAction::None;
        if (request.host == PrinterHostType::flashair)
            upload.upload_path = boost::filesystem::path("/") / upload_name;

        std::string host_error;
        std::string host_info;
        Slic3r::PrintHost::ProgressFn progress_fn =
            [&progress, canceled](Slic3r::Http::Progress update, bool& stop) {
                if (canceled && canceled->load(std::memory_order_acquire)) {
                    stop = true;
                    return;
                }
                if (progress)
                    progress(update.ulnow, update.ultotal);
            };
        Slic3r::PrintHost::ErrorFn error_fn = [&host_error](wxString error) {
            host_error = error.utf8();
        };
        Slic3r::PrintHost::InfoFn info_fn = [&host_info](wxString, wxString info) {
            if (host_info.empty())
                host_info = info.utf8();
        };

        if (!host->upload(std::move(upload), std::move(progress_fn), std::move(error_fn), std::move(info_fn))) {
            result.ok = false;
            result.message = host_error.empty()
                                 ? (canceled && canceled->load(std::memory_order_acquire)
                                        ? "The G-code upload was canceled."
                                        : "The G-code upload failed.")
                                 : host_error;
            return result;
        }
        result.ok = true;
        result.message = !host_info.empty()
                             ? host_info
                             : (starts_print ? "The G-code was uploaded and the print was started."
                                             : "The G-code was uploaded.");
    } catch (const std::exception& error) {
        result.ok = false;
        result.message = error.what();
    } catch (...) {
        result.ok = false;
        result.message = "The G-code upload failed.";
    }
    return result;
}

PrinterHostJob::PrinterHostJob() = default;

PrinterHostJob::~PrinterHostJob()
{
    cancel_and_wait();
}

bool PrinterHostJob::available()
{
    return true;
}

bool PrinterHostJob::start_test(const PrinterHostRequest& request, CompleteCallback complete)
{
    return start([request](std::atomic_bool&) {
        return test_printer_host(request);
    }, std::move(complete));
}

bool PrinterHostJob::start_upload(const PrinterHostRequest& request,
                                  const std::filesystem::path& source_path,
                                  const std::string& upload_name,
                                  PrinterHostProgressCallback progress,
                                  CompleteCallback complete)
{
    return start([request, source_path, upload_name, progress = std::move(progress)](
                     std::atomic_bool& canceled) {
        return upload_printer_file(request, source_path, upload_name, progress, &canceled);
    }, std::move(complete));
}

bool PrinterHostJob::start(Work work, CompleteCallback complete)
{
    std::lock_guard lock(m_worker_mutex);
    if (m_running.load(std::memory_order_acquire))
        return false;
    if (m_worker.joinable())
        m_worker.join();

    m_canceled.store(false, std::memory_order_release);
    m_running.store(true, std::memory_order_release);
    m_worker = std::thread([this, work = std::move(work), complete = std::move(complete)]() mutable {
        PrinterHostResult result;
        try {
            result = work(m_canceled);
        } catch (const std::exception& error) {
            result.message = error.what();
        } catch (...) {
            result.message = "The printer host request failed.";
        }
        if (complete)
            complete(std::move(result));
        m_running.store(false, std::memory_order_release);
    });
    return true;
}

void PrinterHostJob::cancel()
{
    m_canceled.store(true, std::memory_order_release);
}

void PrinterHostJob::cancel_and_wait()
{
    cancel();
    std::lock_guard lock(m_worker_mutex);
    if (m_worker.joinable())
        m_worker.join();
}

bool PrinterHostJob::running() const
{
    return m_running.load(std::memory_order_acquire);
}

} // namespace orca::web
