#include <catch2/catch_test_macros.hpp>

#include "mcp/WebMcpServer.hpp"
#include "mcp/WebSessionRegistry.hpp"

#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/http/write.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

namespace {

namespace net  = boost::asio;
namespace http = boost::beast::http;
using tcp      = net::ip::tcp;
using json     = nlohmann::json;

struct HttpReply
{
    int         status{0};
    std::string body;
};

HttpReply post_mcp(std::uint16_t port, const std::string& token, const std::string& body,
                   http::verb method = http::verb::post)
{
    net::io_context ioc;
    tcp::socket     socket(ioc);
    socket.connect(tcp::endpoint(net::ip::make_address("127.0.0.1"), port));
    http::request<http::string_body> req{method, "/mcp", 11};
    req.set(http::field::host, "127.0.0.1:" + std::to_string(port));
    req.set(http::field::content_type, "application/json");
    if (!token.empty())
        req.set(http::field::authorization, "Bearer " + token);
    req.body() = body;
    req.prepare_payload();
    http::write(socket, req);
    boost::beast::flat_buffer         buffer;
    http::response<http::string_body> res;
    http::read(socket, buffer, res);
    return {static_cast<int>(res.result_int()), res.body()};
}

json call_tool(std::uint16_t port, const std::string& token, int id, const std::string& name,
               const json& args = json::object())
{
    const json rpc = {
        {"jsonrpc", "2.0"},
        {"id", id},
        {"method", "tools/call"},
        {"params", {{"name", name}, {"arguments", args}}},
    };
    const HttpReply reply = post_mcp(port, token, rpc.dump());
    REQUIRE(reply.status == 200);
    const json parsed = json::parse(reply.body);
    REQUIRE(parsed.contains("result"));
    REQUIRE_FALSE(parsed["result"].value("isError", false));
    const std::string text = parsed["result"]["content"][0]["text"].get<std::string>();
    return json::parse(text);
}

struct TempDir
{
    std::filesystem::path path;
    TempDir()
    {
        path = std::filesystem::temp_directory_path() / "orcawebui-mcp-test";
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

} // namespace

TEST_CASE("WebMcpServer enforces auth and serves MCP protocol and tools", "[WebGUI][Mcp]")
{
    TempDir temp;
    orca::web::WebMcpServerConfig cfg;
    cfg.data_dir       = temp.path;
    cfg.port           = 0;
    cfg.token_override = "test-web-mcp-token";
    orca::web::WebMcpServer server(std::move(cfg));

    std::string err;
    REQUIRE(server.start(err));
    REQUIRE(server.running());
    const std::uint16_t port = server.port();
    REQUIRE(port != 0);

    // Auth & method checks
    CHECK(post_mcp(port, "", "{}").status == 401);
    CHECK(post_mcp(port, "wrong-token", "{}").status == 401);
    CHECK(post_mcp(port, "test-web-mcp-token", "", http::verb::get).status == 405);

    // Initialize handshake
    const json init_req = {
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "initialize"},
        {"params",
         {{"protocolVersion", "2025-11-25"},
          {"capabilities", json::object()},
          {"clientInfo", {{"name", "catch2-test"}, {"version", "1.0"}}}}},
    };
    const HttpReply init_reply = post_mcp(port, "test-web-mcp-token", init_req.dump());
    REQUIRE(init_reply.status == 200);
    const json init_json = json::parse(init_reply.body);
    CHECK(init_json["result"]["serverInfo"]["name"] == "orcawebui");

    // tools/list
    const json list_req = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}, {"params", json::object()}};
    const HttpReply list_reply = post_mcp(port, "test-web-mcp-token", list_req.dump());
    REQUIRE(list_reply.status == 200);
    const json list_json = json::parse(list_reply.body);
    REQUIRE(list_json["result"]["tools"].is_array());
    CHECK(list_json["result"]["tools"].size() >= 30);

    // app_state & plate management
    const json state = call_tool(port, "test-web-mcp-token", 3, "app_state");
    CHECK(state["ready"] == true);
    CHECK(state["active_plate_id"] == 1);

    const json added = call_tool(port, "test-web-mcp-token", 4, "plate_add", {{"name", "Second Plate"}});
    CHECK(added["plate"]["name"] == "Second Plate");

    // Session registry integration
    orca::web::WebSessionCallbacks cb;
    cb.get_summary = []() {
        orca::web::WebSessionSummary s;
        s.session_id  = "mock-browser-1";
        s.workspace   = "prepare";
        s.plate_count = 1;
        s.model_count = 2;
        return s;
    };
    orca::web::WebSessionRegistry::instance().register_session("mock-browser-1", std::move(cb));
    const json sessions = call_tool(port, "test-web-mcp-token", 5, "session_list");
    CHECK(sessions["total"] == 1);
    CHECK(sessions["sessions"][0]["session_id"] == "mock-browser-1");
    orca::web::WebSessionRegistry::instance().unregister_session("mock-browser-1");

    // Settings override round-trip
    const json set_res = call_tool(port, "test-web-mcp-token", 6, "settings_set",
                                   {{"values", {{"layer_height", "0.24"}, {"filament_colour", "00ff00"}}}});
    CHECK(set_res["overrides"]["layer_height"] == "0.24");
    CHECK(set_res["overrides"]["filament_colour"] == "#00FF00");

    const json get_res = call_tool(port, "test-web-mcp-token", 7, "settings_get",
                                   {{"keys", {"layer_height", "filament_colour"}}});
    CHECK(get_res["overrides"]["filament_colour"] == "#00FF00");

    server.stop();
    CHECK_FALSE(server.running());
}
