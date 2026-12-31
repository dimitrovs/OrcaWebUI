#include "printer/PrinterHostJob.hpp"

#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <istream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

struct HttpRequest
{
    std::string method;
    std::string target;
    std::string headers;
    std::string body;
};

std::string lowercase(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string trim_cr(std::string value)
{
    if (!value.empty() && value.back() == '\r')
        value.pop_back();
    return value;
}

HttpRequest read_request(boost::asio::ip::tcp::socket& socket)
{
    boost::asio::streambuf buffer;
    boost::asio::read_until(socket, buffer, "\r\n\r\n");
    std::istream input(&buffer);
    HttpRequest request;
    std::string line;
    std::getline(input, line);
    line = trim_cr(std::move(line));
    const auto method_end = line.find(' ');
    const auto target_end = method_end == std::string::npos ? std::string::npos : line.find(' ', method_end + 1);
    request.method = line.substr(0, method_end);
    request.target = line.substr(method_end + 1, target_end - method_end - 1);

    std::size_t content_length = 0;
    bool expect_continue = false;
    while (std::getline(input, line)) {
        line = trim_cr(std::move(line));
        if (line.empty())
            break;
        request.headers += line + "\r\n";
        const auto colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        const std::string name = lowercase(line.substr(0, colon));
        std::string value = line.substr(colon + 1);
        value.erase(value.begin(), std::find_if(value.begin(), value.end(), [](unsigned char c) {
            return !std::isspace(c);
        }));
        if (name == "content-length")
            content_length = static_cast<std::size_t>(std::stoull(value));
        else if (name == "expect" && lowercase(value) == "100-continue")
            expect_continue = true;
    }

    if (expect_continue) {
        const std::string accepted = "HTTP/1.1 100 Continue\r\n\r\n";
        boost::asio::write(socket, boost::asio::buffer(accepted));
    }
    if (content_length > 0) {
        const std::size_t buffered = buffer.size();
        if (buffered < content_length)
            boost::asio::read(socket, buffer, boost::asio::transfer_at_least(content_length - buffered));
        request.body.resize(content_length);
        input.read(request.body.data(), static_cast<std::streamsize>(content_length));
    }
    return request;
}

class LoopbackHostServer
{
public:
    using Responder = std::function<std::string(const HttpRequest&)>;

    LoopbackHostServer(std::size_t expected_requests, Responder responder)
        : m_responder(std::move(responder))
        , m_acceptor(m_io, boost::asio::ip::tcp::endpoint(
                               boost::asio::ip::address_v4::loopback(), 0))
    {
        m_port = m_acceptor.local_endpoint().port();
        m_worker = std::thread([this, expected_requests]() {
            for (std::size_t index = 0; index < expected_requests; ++index) {
                boost::asio::ip::tcp::socket socket(m_io);
                boost::system::error_code error;
                m_acceptor.accept(socket, error);
                if (error)
                    return;
                HttpRequest request = read_request(socket);
                const std::string body = m_responder(request);
                {
                    std::lock_guard lock(m_mutex);
                    m_requests.push_back(std::move(request));
                }
                const std::string response =
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                    std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
                boost::asio::write(socket, boost::asio::buffer(response), error);
                socket.shutdown(boost::asio::ip::tcp::socket::shutdown_both, error);
            }
        });
    }

    ~LoopbackHostServer()
    {
        if (m_worker.joinable()) {
            boost::system::error_code error;
            m_acceptor.close(error);
            m_io.stop();
            m_worker.join();
        }
    }

    std::string endpoint() const
    {
        return "http://127.0.0.1:" + std::to_string(m_port);
    }

    std::vector<HttpRequest> wait()
    {
        if (m_worker.joinable())
            m_worker.join();
        std::lock_guard lock(m_mutex);
        return m_requests;
    }

private:
    unsigned short             m_port{0};
    boost::asio::io_context   m_io;
    boost::asio::ip::tcp::acceptor m_acceptor;
    Responder                  m_responder;
    std::thread                m_worker;
    std::mutex                 m_mutex;
    std::vector<HttpRequest>   m_requests;
};

std::string moonraker_response(const HttpRequest& request)
{
    if (request.method == "GET" && request.target == "/server/info")
        return R"({"result":{"klippy_state":"ready"}})";
    if (request.method == "POST" && request.target == "/server/files/upload")
        return R"({"item":{"path":"demo.gcode"},"print_started":true,"print_queued":false})";
    throw std::runtime_error("Unexpected Moonraker request: " + request.method + " " + request.target);
}

std::string octoprint_response(const HttpRequest& request)
{
    if (request.method == "GET" && request.target == "/api/version")
        return R"({"api":"0.1","server":"1.9.0","text":"OctoPrint 1.10.0"})";
    if (request.method == "POST" && request.target == "/api/files/local")
        return R"({"done":true})";
    throw std::runtime_error("Unexpected OctoPrint request: " + request.method + " " + request.target);
}

std::string prusalink_response(const HttpRequest& request)
{
    if (request.method == "GET" && request.target == "/api/version")
        return R"({"api":"0.1","server":"0.8.0","text":"PrusaLink 0.8.0","capabilities":{"upload-by-put":true}})";
    if (request.method == "PUT" && request.target == "/api/v1/files/local/demo.gcode")
        return "{}";
    throw std::runtime_error("Unexpected PrusaLink request: " + request.method + " " + request.target);
}

std::string prusaconnect_response(const HttpRequest& request)
{
    if (request.method == "GET" && request.target == "/api/version")
        return R"({"api":"0.1","server":"0.8.0","text":"PrusaLink 0.8.0","capabilities":{"upload-by-put":false}})";
    if (request.method == "POST" && request.target == "/api/files/local")
        return "Upload accepted";
    throw std::runtime_error("Unexpected PrusaConnect request: " + request.method + " " + request.target);
}

std::filesystem::path make_gcode_file()
{
    static std::atomic<unsigned> next{1};
    const auto path = std::filesystem::temp_directory_path() /
                      ("orcaslicer-webgui-print-" + std::to_string(next.fetch_add(1)) + ".gcode");
    std::ofstream output(path, std::ios::binary);
    output << "G28\nG1 X10 Y10 F3000\n";
    for (int line = 0; line < 2048; ++line)
        output << "; synthetic upload progress line " << line << "\n";
    return path;
}

void check_header(const HttpRequest& request, const std::string& expected)
{
    CHECK(request.headers.find(expected) != std::string::npos);
}

void check_upload_body(const HttpRequest& request)
{
    CHECK(request.body.find("name=\"print\"\r\n\r\ntrue") != std::string::npos);
    CHECK(request.body.find("filename=\"demo.gcode\"") != std::string::npos);
    CHECK(request.body.find("G28\nG1 X10 Y10 F3000") != std::string::npos);
}

} // namespace

TEST_CASE("Moonraker test and upload use Orca's print host client", "[WebGuiPrinter]")
{
    LoopbackHostServer server(3, moonraker_response);
    const std::filesystem::path gcode = make_gcode_file();
    const orca::web::PrinterHostRequest request{
        orca::web::PrinterHostType::moonraker, server.endpoint(), "moonraker-secret"};

    const orca::web::PrinterHostResult test = orca::web::test_printer_host(request);
    CHECK(test.ok);
    CHECK(test.message.find("Moonraker") != std::string::npos);

    std::size_t sent = 0;
    std::size_t total = 0;
    const orca::web::PrinterHostResult upload = orca::web::upload_printer_file(
        request, gcode, "demo.gcode", [&](std::size_t now, std::size_t maximum) {
            sent = now;
            total = maximum;
        });
    CHECK(upload.ok);
    CHECK(total >= 20);
    CHECK(sent <= total);

    const auto requests = server.wait();
    REQUIRE(requests.size() == 3);
    CHECK(requests[0].method == "GET");
    CHECK(requests[0].target == "/server/info");
    check_header(requests[0], "X-Api-Key: moonraker-secret");
    CHECK(requests[1].method == "GET");
    CHECK(requests[1].target == "/server/info");
    CHECK(requests[2].method == "POST");
    CHECK(requests[2].target == "/server/files/upload");
    CHECK(requests[2].body.find("name=\"root\"\r\n\r\ngcodes") != std::string::npos);
    check_upload_body(requests[2]);
    std::error_code error;
    std::filesystem::remove(gcode, error);
}

TEST_CASE("OctoPrint test and upload use Orca's print host client", "[WebGuiPrinter]")
{
    LoopbackHostServer server(3, octoprint_response);
    const std::filesystem::path gcode = make_gcode_file();
    const orca::web::PrinterHostRequest request{
        orca::web::PrinterHostType::octoprint, server.endpoint(), "octoprint-secret"};

    const orca::web::PrinterHostResult test = orca::web::test_printer_host(request);
    CHECK(test.ok);
    CHECK(test.message.find("OctoPrint") != std::string::npos);

    const orca::web::PrinterHostResult upload =
        orca::web::upload_printer_file(request, gcode, "demo.gcode");
    CHECK(upload.ok);

    const auto requests = server.wait();
    REQUIRE(requests.size() == 3);
    CHECK(requests[0].method == "GET");
    CHECK(requests[0].target == "/api/version");
    check_header(requests[0], "X-Api-Key: octoprint-secret");
    CHECK(requests[1].method == "GET");
    CHECK(requests[1].target == "/api/version");
    CHECK(requests[2].method == "POST");
    CHECK(requests[2].target == "/api/files/local");
    check_upload_body(requests[2]);
    std::error_code error;
    std::filesystem::remove(gcode, error);
}

TEST_CASE("PrusaLink test and upload use Orca's print host client", "[WebGuiPrinter]")
{
    LoopbackHostServer server(3, prusalink_response);
    const std::filesystem::path gcode = make_gcode_file();
    const orca::web::PrinterHostRequest request{
        orca::web::PrinterHostType::prusalink, server.endpoint(), "prusalink-secret"};

    const orca::web::PrinterHostResult test = orca::web::test_printer_host(request);
    CHECK(test.ok);
    CHECK(test.message.find("PrusaLink") != std::string::npos);

    const orca::web::PrinterHostResult upload =
        orca::web::upload_printer_file(request, gcode, "demo.gcode");
    CHECK(upload.ok);

    const auto requests = server.wait();
    REQUIRE(requests.size() == 3);
    CHECK(requests[0].method == "GET");
    CHECK(requests[0].target == "/api/version");
    check_header(requests[0], "X-Api-Key: prusalink-secret");
    CHECK(requests[1].method == "GET");
    CHECK(requests[1].target == "/api/version");
    CHECK(requests[2].method == "PUT");
    CHECK(requests[2].target == "/api/v1/files/local/demo.gcode");
    check_header(requests[2], "Print-After-Upload: ?1");
    check_header(requests[2], "Content-Type: text/x.gcode");
    CHECK(requests[2].body.find("G28") != std::string::npos);
    std::error_code error;
    std::filesystem::remove(gcode, error);
}

TEST_CASE("PrusaConnect test and upload use Orca's print host client", "[WebGuiPrinter]")
{
    LoopbackHostServer server(3, prusaconnect_response);
    const std::filesystem::path gcode = make_gcode_file();
    const orca::web::PrinterHostRequest request{
        orca::web::PrinterHostType::prusaconnect, server.endpoint(), "prusaconnect-secret"};

    const orca::web::PrinterHostResult test = orca::web::test_printer_host(request);
    CHECK(test.ok);
    CHECK(test.message.find("Prusa Connect") != std::string::npos);

    const orca::web::PrinterHostResult upload =
        orca::web::upload_printer_file(request, gcode, "demo.gcode");
    CHECK(upload.ok);

    const auto requests = server.wait();
    REQUIRE(requests.size() == 3);
    CHECK(requests[0].method == "GET");
    CHECK(requests[0].target == "/api/version");
    CHECK(requests[2].method == "POST");
    CHECK(requests[2].target == "/api/files/local");
    check_header(requests[2], "X-Api-Key: prusaconnect-secret");
    CHECK(requests[2].body.find("name=\"to_print\"\r\n\r\nTrue") != std::string::npos);
    CHECK(requests[2].body.find("filename=\"demo.gcode\"") != std::string::npos);
    CHECK(requests[2].body.find("G28") != std::string::npos);
    std::error_code error;
    std::filesystem::remove(gcode, error);
}

TEST_CASE("Printer host worker completes back on its callback", "[WebGuiPrinter]")
{
    LoopbackHostServer server(1, moonraker_response);
    orca::web::PrinterHostJob job;
    std::promise<orca::web::PrinterHostResult> completed;
    auto future = completed.get_future();
    const bool started = job.start_test(
        {orca::web::PrinterHostType::moonraker, server.endpoint(), {}},
        [&](orca::web::PrinterHostResult result) { completed.set_value(std::move(result)); });
    REQUIRE(started);
    REQUIRE(future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    const orca::web::PrinterHostResult result = future.get();
    CHECK(result.ok);
    job.cancel_and_wait();
    CHECK(server.wait().size() == 1);
}
