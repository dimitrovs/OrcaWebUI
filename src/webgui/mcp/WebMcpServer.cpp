#include "WebMcpServer.hpp"
#include "WebSessionRegistry.hpp"

#include "engine/CalibrationEngineInternal.hpp"
#include "engine/CalibrationJob.hpp"
#include "engine/ModelArrangeInternal.hpp"
#include "engine/ModelBooleanInternal.hpp"
#include "engine/ModelCutInternal.hpp"
#include "engine/ModelExportInternal.hpp"
#include "engine/ModelRepairInternal.hpp"
#include "engine/ModelSimplifyInternal.hpp"
#include "engine/ModelSplitInternal.hpp"
#include "engine/NativeEnvironment.hpp"
#include "engine/ProfileCatalog.hpp"
#include "engine/ProjectFileInternal.hpp"
#include "engine/SliceEngineInternal.hpp"
#include "engine/TextEmbossInternal.hpp"
#include "model/PrintOverrides.hpp"
#include "model/PrinterConnection.hpp"
#include "printer/PrinterHostJob.hpp"

#include "libslic3r_version.h"
#include "slic3r/GUI/CommandCatalog.hpp"
#include "slic3r/GUI/CommandTypes.hpp"
#include "slic3r/GUI/Mcp/JobRegistry.hpp"
#include "slic3r/GUI/Mcp/McpCore.hpp"
#include "slic3r/GUI/Mcp/McpHttpServer.hpp"
#include "slic3r/GUI/Mcp/McpJournal.hpp"
#include "slic3r/GUI/Mcp/McpProtocol.hpp"
#include "slic3r/GUI/Mcp/McpToken.hpp"
#include "slic3r/GUI/Mcp/UiInvoker.hpp"

#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace orca::web {
namespace {

using json = nlohmann::json;
using Slic3r::GUI::CommandCatalog;
using Slic3r::GUI::GuardClass;
using Slic3r::GUI::NativeCommand;
using Slic3r::GUI::ToolContext;
using Slic3r::GUI::ToolFailure;
using Slic3r::GUI::ToolResult;
using Slic3r::GUI::Mcp::GuardState;
using Slic3r::GUI::Mcp::JobRegistry;
using Slic3r::GUI::Mcp::Journal;
using Slic3r::GUI::Mcp::McpCore;
using Slic3r::GUI::Mcp::McpHttpServer;
using Slic3r::GUI::Mcp::McpProtocol;
using Slic3r::GUI::Mcp::PostReply;
using Slic3r::GUI::Mcp::PostRequest;
using Slic3r::GUI::Mcp::ServerInfo;
using Slic3r::GUI::Mcp::UiDispatcher;
using Slic3r::GUI::Mcp::UiInvoker;

class InlineDispatcher final : public UiDispatcher
{
public:
    void post(std::function<void()> fn) override
    {
        if (fn)
            fn();
    }
};

std::string to_lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

json transform_to_json(const ModelTransform& t)
{
    return {
        {"x_mm", t.x_mm},
        {"y_mm", t.y_mm},
        {"z_mm", t.z_mm},
        {"rotation_x_degrees", t.rotation_x_degrees},
        {"rotation_y_degrees", t.rotation_y_degrees},
        {"rotation_z_degrees", t.rotation_z_degrees},
        {"scale", t.scale},
        {"mirror_x", t.mirror_x},
        {"mirror_y", t.mirror_y},
        {"mirror_z", t.mirror_z},
    };
}

std::string bed_type_to_string(PlateBedType type)
{
    switch (type) {
    case PlateBedType::inherit: return "inherit";
    case PlateBedType::cool: return "cool";
    case PlateBedType::engineering: return "engineering";
    case PlateBedType::high_temp: return "high_temp";
    case PlateBedType::textured_pei: return "textured_pei";
    case PlateBedType::textured_cool: return "textured_cool";
    case PlateBedType::supertack: return "supertack";
    }
    return "inherit";
}

std::optional<PlateBedType> parse_bed_type(const std::string& s)
{
    const std::string v = to_lower(s);
    if (v == "inherit") return PlateBedType::inherit;
    if (v == "cool") return PlateBedType::cool;
    if (v == "engineering") return PlateBedType::engineering;
    if (v == "high_temp") return PlateBedType::high_temp;
    if (v == "textured_pei") return PlateBedType::textured_pei;
    if (v == "textured_cool") return PlateBedType::textured_cool;
    if (v == "supertack") return PlateBedType::supertack;
    return std::nullopt;
}

std::string print_sequence_to_string(PlatePrintSequence seq)
{
    switch (seq) {
    case PlatePrintSequence::inherit: return "inherit";
    case PlatePrintSequence::by_layer: return "by_layer";
    case PlatePrintSequence::by_object: return "by_object";
    }
    return "inherit";
}

std::optional<PlatePrintSequence> parse_print_sequence(const std::string& s)
{
    const std::string v = to_lower(s);
    if (v == "inherit") return PlatePrintSequence::inherit;
    if (v == "by_layer") return PlatePrintSequence::by_layer;
    if (v == "by_object") return PlatePrintSequence::by_object;
    return std::nullopt;
}

std::string spiral_mode_to_string(PlateSpiralMode mode)
{
    switch (mode) {
    case PlateSpiralMode::inherit: return "inherit";
    case PlateSpiralMode::off: return "off";
    case PlateSpiralMode::on: return "on";
    }
    return "inherit";
}

std::optional<PlateSpiralMode> parse_spiral_mode(const std::string& s)
{
    const std::string v = to_lower(s);
    if (v == "inherit") return PlateSpiralMode::inherit;
    if (v == "off") return PlateSpiralMode::off;
    if (v == "on") return PlateSpiralMode::on;
    return std::nullopt;
}

std::string host_type_to_string(PrinterHostType host)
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

std::optional<PrinterHostType> parse_host_type(const std::string& s)
{
    const std::string v = to_lower(s);
    if (v == "moonraker") return PrinterHostType::moonraker;
    if (v == "octoprint") return PrinterHostType::octoprint;
    if (v == "prusalink") return PrinterHostType::prusalink;
    if (v == "prusaconnect") return PrinterHostType::prusaconnect;
    if (v == "duet") return PrinterHostType::duet;
    if (v == "astrobox") return PrinterHostType::astrobox;
    if (v == "esp3d") return PrinterHostType::esp3d;
    if (v == "flashair") return PrinterHostType::flashair;
    if (v == "flashforge") return PrinterHostType::flashforge;
    return std::nullopt;
}

json plate_to_json(const ModelPlate& plate, std::size_t model_count, bool active)
{
    json settings = {
        {"bed_type", bed_type_to_string(plate.settings.bed_type)},
        {"print_sequence", print_sequence_to_string(plate.settings.print_sequence)},
        {"spiral_mode", spiral_mode_to_string(plate.settings.spiral_mode)},
        {"locked", plate.settings.locked},
    };
    if (plate.settings.skirt_start_angle)
        settings["skirt_start_angle"] = *plate.settings.skirt_start_angle;
    return {
        {"id", plate.id},
        {"name", plate.name},
        {"active", active},
        {"model_count", model_count},
        {"settings", std::move(settings)},
    };
}

json model_to_json(const ModelFile& m)
{
    return {
        {"id", m.id},
        {"name", m.client_name},
        {"plate_id", m.plate_id},
        {"size_bytes", m.size_bytes},
        {"visible", m.visible},
        {"printable", m.printable},
        {"transform", transform_to_json(m.transform)},
        {"object_count", m.objects.size()},
    };
}

json profile_to_json(const ProfileSelection& p)
{
    return {
        {"vendor", p.vendor},
        {"printer", p.printer},
        {"process", p.process},
        {"filament", p.filament},
        {"filaments", selected_filaments(p)},
        {"filament_map", normalized_filament_map(p)},
        {"override_count", p.overrides.size()},
        {"native_override_count", p.native_overrides.size()},
    };
}

json slice_stats_to_json(const SliceResult& r, bool current)
{
    json out = {
        {"success", r.success},
        {"canceled", r.canceled},
        {"current", current},
        {"plate_id", r.plate_id},
        {"gcode_path", r.gcode_path.string()},
        {"gcode_bytes", r.statistics.gcode_bytes},
        {"estimated_print_time", r.statistics.estimated_print_time},
        {"used_filament_mm", r.statistics.used_filament_mm},
        {"filament_weight_g", r.statistics.filament_weight_g},
        {"used_filaments", r.used_filaments},
    };
    if (!r.error.empty())
        out["error"] = r.error;
    return out;
}

ModelFile find_model_or_throw(const SessionStore& store, std::uint64_t id)
{
    for (const ModelFile& m : store.models()) {
        if (m.id == id)
            return m;
    }
    throw ToolFailure("Model not found: " + std::to_string(id));
}

PlateSettings plate_settings_for(const SessionStore& store, std::uint64_t plate_id)
{
    for (const ModelPlate& plate : store.plates()) {
        if (plate.id == plate_id)
            return plate.settings;
    }
    return {};
}

NativeCommand make_inspect_tool(std::string key, std::string group, std::string description,
                                json schema, Slic3r::GUI::CommandFn fn, bool open_world = false)
{
    NativeCommand cmd;
    cmd.key         = std::move(key);
    cmd.title       = cmd.key;
    cmd.group       = std::move(group);
    cmd.description = std::move(description);
    cmd.input_schema = std::move(schema);
    cmd.run         = std::move(fn);
    cmd.listed      = true;
    cmd.read_only   = true;
    cmd.idempotent  = true;
    cmd.open_world  = open_world;
    cmd.guard       = GuardClass::Inspect;
    cmd.inline_call = true;
    cmd.journal     = false;
    return cmd;
}

NativeCommand make_mutate_tool(std::string key, std::string group, std::string description,
                               json schema, Slic3r::GUI::CommandFn fn,
                               bool open_world = false, bool cancellable = false, int budget_ms = 45000)
{
    NativeCommand cmd;
    cmd.key         = std::move(key);
    cmd.title       = cmd.key;
    cmd.group       = std::move(group);
    cmd.description = std::move(description);
    cmd.input_schema = std::move(schema);
    cmd.run         = std::move(fn);
    cmd.listed      = true;
    cmd.read_only   = false;
    cmd.open_world  = open_world;
    cmd.cancellable = cancellable;
    cmd.guard       = GuardClass::Mutate;
    cmd.inline_call = false;
    cmd.journal     = true;
    cmd.budget_ms   = budget_ms;
    return cmd;
}

ServerInfo web_server_info()
{
    ServerInfo info;
    info.name    = "orcawebui";
    info.title   = "OrcaWebUI";
    info.version = SLIC3R_VERSION;
    info.instructions =
        "OrcaWebUI, a networked 3D-printing slicer built on OrcaSlicer's native libslic3r engine.\n"
        "Workflow: call `app_state` to inspect active profiles, plates, models, and live browser sessions; "
        "use `vendor_list` / `printer_list` / `process_list` / `filament_list` + `profile_select` and "
        "`settings_set` to configure slicing; `object_import` or `project_open` to load geometry; "
        "`plate_slice` to slice; `plate_slice_stats` / `gcode_export` to inspect or save G-code; "
        "and `printer_*` tools to discover, query, or upload to printers.\n"
        "Browser sessions: `session_list` lists open browser tabs; `session_pull` imports a browser session's "
        "profiles/models into the MCP workspace; `session_push` pushes the MCP workspace's profiles to a browser tab.\n"
        "Long operations (slicing, calibration, printer uploads) return `{status:\"running\", job}` if they exceed "
        "the reply budget; use `app_wait {for:\"job\", job}` to wait or `job_cancel {job}` to stop them.";
    return info;
}

} // namespace

struct WebMcpServer::Impl
{
    WebMcpServerConfig             config;
    WebMcpWorkspace                workspace;
    InlineDispatcher               dispatcher;
    UiInvoker                      ui_invoker;
    JobRegistry                    jobs;
    Journal                        journal;
    CommandCatalog                 catalog;
    std::unique_ptr<McpCore>       core;
    std::unique_ptr<McpProtocol>   protocol;
    std::unique_ptr<McpHttpServer> http;
    std::string                    token;
    std::atomic<bool>              stopping{false};

    explicit Impl(WebMcpServerConfig cfg)
        : config(std::move(cfg))
        , workspace(config.data_dir / "mcp" / "workspace")
        , ui_invoker(dispatcher, [this]() {
            GuardState gs;
            gs.closing = stopping.load(std::memory_order_acquire);
            return gs;
        })
    {
        register_tools();
        catalog.seal();
        core = std::make_unique<McpCore>(catalog, ui_invoker, jobs, &journal);
        protocol = std::make_unique<McpProtocol>(catalog, *core, web_server_info());
    }

    void register_tools();
};

void WebMcpServer::Impl::register_tools()
{
    // --- App & Jobs -----------------------------------------------------------------------------

    catalog.add(make_inspect_tool(
        "app_state", "App",
        "Inspect OrcaWebUI MCP server state: active profiles, plates, model counts, running jobs, and connected browser sessions.",
        {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
        [this](const json&, ToolContext&) {
            const auto plates = workspace.store().plates();
            const auto models = workspace.store().models();
            const std::uint64_t active_plate = workspace.store().active_plate_id();
            json plates_json = json::array();
            for (const ModelPlate& plate : plates) {
                const std::size_t count = workspace.store().models_for_plate(plate.id).size();
                plates_json.push_back(plate_to_json(plate, count, plate.id == active_plate));
            }
            const auto sessions = WebSessionRegistry::instance().list_sessions();
            json sessions_json = json::array();
            for (const auto& s : sessions) {
                sessions_json.push_back({
                    {"session_id", s.session_id},
                    {"workspace", s.workspace},
                    {"plate_count", s.plate_count},
                    {"model_count", s.model_count},
                    {"printer", s.printer},
                    {"slicing", s.slicing},
                });
            }
            const PrinterConnection conn = workspace.printer_connection().snapshot();
            return ToolResult::ok({
                {"ready", true},
                {"version", SLIC3R_VERSION},
                {"slicing_available", SliceJob::slicing_available()},
                {"profile", profile_to_json(workspace.settings().snapshot())},
                {"active_plate_id", active_plate},
                {"plates", std::move(plates_json)},
                {"model_count", models.size()},
                {"jobs", jobs.list()},
                {"browser_sessions", std::move(sessions_json)},
                {"printer_configured", !conn.endpoint.empty()},
                {"printer_host", host_type_to_string(conn.host)},
            });
        }));

    catalog.add(make_inspect_tool(
        "app_wait", "App",
        "Wait for a running job (`for: \"job\"`) or for all background jobs to become idle (`for: \"idle\"`).",
        {{"type", "object"},
         {"properties",
          {{"for", {{"type", "string"}, {"enum", {"job", "idle"}}}},
           {"job", {{"type", "string"}}},
           {"timeout_ms", {{"type", "integer"}, {"minimum", 0}, {"maximum", 600000}}}}},
         {"required", {"for"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext& ctx) {
            const std::string mode = args.at("for").get<std::string>();
            const int timeout_ms = args.value("timeout_ms", 45000);
            if (mode == "job") {
                const std::string id = args.value("job", std::string{});
                if (id.empty())
                    throw ToolFailure("`job` is required when `for` is \"job\".");
                auto res = jobs.wait(id, std::chrono::milliseconds(timeout_ms), [&]() { return ctx.cancelled(); });
                if (!res)
                    return ToolResult::ok({{"status", "running"}, {"job", id}});
                return *res;
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            const auto excluded = ctx.lineage();
            while (jobs.any_running_except(excluded)) {
                if (ctx.cancelled() || std::chrono::steady_clock::now() >= deadline)
                    return ToolResult::ok({{"idle", false}, {"jobs", jobs.list()}});
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            return ToolResult::ok({{"idle", true}});
        }));

    {
        NativeCommand cancel_cmd = make_inspect_tool(
            "job_cancel", "App",
            "Request cancellation of a running MCP job by id.",
            {{"type", "object"},
             {"properties", {{"job", {{"type", "string"}}}}},
             {"required", {"job"}},
             {"additionalProperties", false}},
            [this](const json& args, ToolContext&) {
                const std::string id = args.at("job").get<std::string>();
                jobs.request_stop(id);
                return ToolResult::ok({{"job", id}, {"cancel_requested", true}});
            });
        cancel_cmd.read_only                = false;
        cancel_cmd.guard                    = GuardClass::Recover;
        cancel_cmd.allowed_during_operation = true;
        catalog.add(std::move(cancel_cmd));
    }

    // --- Browser Sessions -----------------------------------------------------------------------

    catalog.add(make_inspect_tool(
        "session_list", "Sessions",
        "List active browser sessions currently connected to OrcaWebUI.",
        {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
        [](const json&, ToolContext&) {
            const auto sessions = WebSessionRegistry::instance().list_sessions();
            json items = json::array();
            for (const auto& s : sessions) {
                items.push_back({
                    {"session_id", s.session_id},
                    {"workspace", s.workspace},
                    {"active_plate_id", s.active_plate_id},
                    {"plate_count", s.plate_count},
                    {"model_count", s.model_count},
                    {"vendor", s.vendor},
                    {"printer", s.printer},
                    {"process", s.process},
                    {"filament", s.filament},
                    {"slicing", s.slicing},
                });
            }
            return ToolResult::ok({{"sessions", std::move(items)}, {"total", sessions.size()}});
        }));

    catalog.add(make_mutate_tool(
        "session_pull", "Sessions",
        "Copy the active profile selection and models from a live browser session into the MCP workspace.",
        {{"type", "object"},
         {"properties", {{"session_id", {{"type", "string"}}}}},
         {"required", {"session_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::string sid = args.at("session_id").get<std::string>();
            auto snap = WebSessionRegistry::instance().pull_session(sid);
            if (!snap)
                throw ToolFailure("Browser session not found or unavailable: " + sid);
            std::lock_guard op_lock(workspace.operation_mutex());
            workspace.settings().commit(snap->profiles);
            workspace.store().clear();
            workspace.clear_slice_results();
            std::size_t imported = 0;
            for (const ModelFile& m : snap->models) {
                auto res = workspace.store().import_file(m.stored_path, m.client_name, ImportTransfer::copy);
                if (res.ok()) {
                    workspace.store().update_transform(res.model->id, m.transform);
                    ++imported;
                }
            }
            return ToolResult::ok({
                {"session_id", sid},
                {"profile", profile_to_json(workspace.settings().snapshot())},
                {"imported_models", imported},
            });
        }));

    catalog.add(make_mutate_tool(
        "session_push", "Sessions",
        "Push the MCP workspace's active profile selection and overrides to a live browser session.",
        {{"type", "object"},
         {"properties", {{"session_id", {{"type", "string"}}}}},
         {"required", {"session_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::string sid = args.at("session_id").get<std::string>();
            std::string err;
            if (!WebSessionRegistry::instance().push_profiles_to_session(sid, workspace.settings().snapshot(), err))
                throw ToolFailure(err.empty() ? "Failed to push profiles to session." : err);
            return ToolResult::ok({{"session_id", sid}, {"pushed", true}});
        }));

    // --- Profiles & Settings --------------------------------------------------------------------

    catalog.add(make_inspect_tool(
        "vendor_list", "Profiles",
        "List available printer vendors in the native profile catalog.",
        {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
        [](const json&, ToolContext&) {
            const auto vendors = profile_vendors();
            return ToolResult::ok({{"vendors", vendors}, {"total", vendors.size()}});
        }));

    catalog.add(make_inspect_tool(
        "printer_list", "Profiles",
        "List printers for a vendor (defaults to the active vendor).",
        {{"type", "object"},
         {"properties", {{"vendor", {{"type", "string"}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            std::string vendor = args.value("vendor", workspace.settings().snapshot().vendor);
            if (vendor.empty())
                vendor = "Custom";
            const ProfileCatalog& cat = load_profile_catalog(vendor);
            if (!cat.available())
                throw ToolFailure(cat.error.empty() ? "Vendor catalog unavailable: " + vendor : cat.error);
            json items = json::array();
            for (const PrinterProfiles& p : cat.printers) {
                items.push_back({
                    {"name", p.name},
                    {"model", p.model},
                    {"extruder_count", p.extruder_count},
                    {"process_count", p.processes.size()},
                });
            }
            return ToolResult::ok({{"vendor", cat.vendor}, {"printers", std::move(items)}, {"total", cat.printers.size()}});
        }));

    catalog.add(make_inspect_tool(
        "process_list", "Profiles",
        "List compatible print process profiles for a vendor and printer.",
        {{"type", "object"},
         {"properties", {{"vendor", {{"type", "string"}}}, {"printer", {{"type", "string"}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const ProfileSelection cur = workspace.settings().snapshot();
            const std::string vendor = args.value("vendor", cur.vendor.empty() ? std::string("Custom") : cur.vendor);
            const std::string printer = args.value("printer", cur.printer);
            const ProfileCatalog& cat = load_profile_catalog(vendor);
            if (!cat.available())
                throw ToolFailure("Vendor catalog unavailable: " + vendor);
            for (const PrinterProfiles& p : cat.printers) {
                if (p.name == printer || printer.empty()) {
                    json names = json::array();
                    for (const ProcessProfiles& proc : p.processes)
                        names.push_back(proc.name);
                    return ToolResult::ok({{"vendor", cat.vendor}, {"printer", p.name}, {"processes", std::move(names)}});
                }
            }
            throw ToolFailure("Printer not found: " + printer);
        }));

    catalog.add(make_inspect_tool(
        "filament_list", "Profiles",
        "List compatible filament profiles for a vendor, printer, and process.",
        {{"type", "object"},
         {"properties",
          {{"vendor", {{"type", "string"}}},
           {"printer", {{"type", "string"}}},
           {"process", {{"type", "string"}}},
           {"filter", {{"type", "string"}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const ProfileSelection cur = workspace.settings().snapshot();
            const std::string vendor = args.value("vendor", cur.vendor.empty() ? std::string("Custom") : cur.vendor);
            const std::string printer = args.value("printer", cur.printer);
            const std::string process = args.value("process", cur.process);
            const std::string filter = to_lower(args.value("filter", std::string{}));
            const ProfileCatalog& cat = load_profile_catalog(vendor);
            if (!cat.available())
                throw ToolFailure("Vendor catalog unavailable: " + vendor);
            for (const PrinterProfiles& p : cat.printers) {
                if (!printer.empty() && p.name != printer)
                    continue;
                for (const ProcessProfiles& proc : p.processes) {
                    if (!process.empty() && proc.name != process)
                        continue;
                    json names = json::array();
                    for (const std::string& f : proc.filaments) {
                        if (filter.empty() || to_lower(f).find(filter) != std::string::npos)
                            names.push_back(f);
                    }
                    return ToolResult::ok({
                        {"vendor", cat.vendor},
                        {"printer", p.name},
                        {"process", proc.name},
                        {"filaments", std::move(names)},
                    });
                }
            }
            throw ToolFailure("Printer/process combination not found.");
        }));

    catalog.add(make_mutate_tool(
        "profile_select", "Profiles",
        "Select vendor, printer, process, and filament(s) for the MCP workspace.",
        {{"type", "object"},
         {"properties",
          {{"vendor", {{"type", "string"}}},
           {"printer", {{"type", "string"}}},
           {"process", {{"type", "string"}}},
           {"filament", {{"type", "string"}}},
           {"filaments", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            ProfileSelection next = workspace.settings().snapshot();
            const std::string vendor = args.value("vendor", next.vendor.empty() ? std::string("Custom") : next.vendor);
            const ProfileCatalog& cat = load_profile_catalog(vendor);
            if (!cat.available())
                throw ToolFailure(cat.error.empty() ? "Vendor catalog unavailable: " + vendor : cat.error);

            if (vendor != next.vendor)
                next = default_profile_selection(cat);
            next.vendor = cat.vendor;

            if (args.contains("printer"))
                next.printer = args.at("printer").get<std::string>();
            const auto pit = std::find_if(cat.printers.begin(), cat.printers.end(),
                                          [&](const PrinterProfiles& p) { return p.name == next.printer; });
            if (pit == cat.printers.end())
                throw ToolFailure("Printer not found in vendor " + cat.vendor + ": " + next.printer);

            if (args.contains("process"))
                next.process = args.at("process").get<std::string>();
            auto proc_it = std::find_if(pit->processes.begin(), pit->processes.end(),
                                        [&](const ProcessProfiles& pr) { return pr.name == next.process; });
            if (proc_it == pit->processes.end()) {
                if (args.contains("process"))
                    throw ToolFailure("Process not found for printer " + pit->name + ": " + next.process);
                if (pit->processes.empty())
                    throw ToolFailure("No compatible processes for printer " + pit->name);
                proc_it = pit->processes.begin();
                next.process = proc_it->name;
            }

            if (args.contains("filaments")) {
                const auto arr = args.at("filaments").get<std::vector<std::string>>();
                if (arr.empty())
                    throw ToolFailure("`filaments` cannot be empty.");
                next.filament = arr.front();
                next.additional_filaments.assign(arr.begin() + 1, arr.end());
                next.filament_map.clear();
            } else if (args.contains("filament")) {
                next.filament = args.at("filament").get<std::string>();
            }
            if (std::find(proc_it->filaments.begin(), proc_it->filaments.end(), next.filament) == proc_it->filaments.end()) {
                if (args.contains("filament") || args.contains("filaments"))
                    throw ToolFailure("Filament not compatible with process " + proc_it->name + ": " + next.filament);
                if (!proc_it->filaments.empty())
                    next.filament = proc_it->filaments.front();
            }
            workspace.settings().commit(next);
            return ToolResult::ok({{"profile", profile_to_json(workspace.settings().snapshot())}});
        }));

    catalog.add(make_inspect_tool(
        "settings_list", "Profiles",
        "List available native slicing setting definitions (filterable by search query or category).",
        {{"type", "object"},
         {"properties",
          {{"search", {{"type", "string"}}},
           {"category", {{"type", "string"}}},
           {"offset", {{"type", "integer"}, {"minimum", 0}}},
           {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 200}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const auto defs = native_setting_definitions(workspace.settings().snapshot());
            const std::string q = to_lower(args.value("search", std::string{}));
            const std::string cat = to_lower(args.value("category", std::string{}));
            std::vector<const NativeSettingDefinition*> matched;
            for (const auto& d : defs) {
                if (!cat.empty() && to_lower(d.category) != cat)
                    continue;
                if (!q.empty() && to_lower(d.key).find(q) == std::string::npos &&
                    to_lower(d.label).find(q) == std::string::npos)
                    continue;
                matched.push_back(&d);
            }
            const std::size_t offset = static_cast<std::size_t>(args.value("offset", 0));
            const std::size_t limit = static_cast<std::size_t>(args.value("limit", 50));
            json items = json::array();
            for (std::size_t i = offset; i < matched.size() && items.size() < limit; ++i) {
                const auto* d = matched[i];
                items.push_back({
                    {"key", d->key},
                    {"label", d->label},
                    {"category", d->category},
                    {"default", d->default_value},
                    {"unit", d->unit},
                });
            }
            json reply = {{"items", std::move(items)}, {"offset", offset}, {"total", matched.size()}};
            if (offset + limit < matched.size())
                reply["next_offset"] = offset + limit;
            return ToolResult::ok(std::move(reply));
        }));

    catalog.add(make_inspect_tool(
        "settings_get", "Profiles",
        "Get active portable and native setting overrides (optionally filtered by keys).",
        {{"type", "object"},
         {"properties", {{"keys", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const ProfileSelection sel = workspace.settings().snapshot();
            json overrides = json::object();
            json native_ov = json::object();
            if (args.contains("keys")) {
                for (const auto& k : args.at("keys").get<std::vector<std::string>>()) {
                    if (auto it = sel.overrides.find(k); it != sel.overrides.end())
                        overrides[k] = it->second;
                    if (auto it = sel.native_overrides.find(k); it != sel.native_overrides.end())
                        native_ov[k] = it->second;
                }
            } else {
                for (const auto& [k, v] : sel.overrides)
                    overrides[k] = v;
                for (const auto& [k, v] : sel.native_overrides)
                    native_ov[k] = v;
            }
            return ToolResult::ok({{"overrides", std::move(overrides)}, {"native_overrides", std::move(native_ov)}});
        }));

    catalog.add(make_mutate_tool(
        "settings_set", "Profiles",
        "Set or clear (value = null or \"\") print/filament/machine overrides in the MCP workspace.",
        {{"type", "object"},
         {"properties",
          {{"values", {{"type", "object"}}},
           {"clear_all", {{"type", "boolean"}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            ProfileSelection next = workspace.settings().snapshot();
            if (args.value("clear_all", false)) {
                next.overrides.clear();
                next.native_overrides.clear();
            }
            if (args.contains("values")) {
                for (const auto& [key, val] : args.at("values").items()) {
                    const bool is_portable =
                        std::find(std::begin(supported_print_override_keys),
                                  std::end(supported_print_override_keys), key) !=
                        std::end(supported_print_override_keys);
                    if (val.is_null() || (val.is_string() && val.get<std::string>().empty())) {
                        next.overrides.erase(key);
                        next.native_overrides.erase(key);
                        continue;
                    }
                    std::string str_val = val.is_string() ? val.get<std::string>() : val.dump();
                    if (is_portable)
                        next.overrides[key] = std::move(str_val);
                    else
                        next.native_overrides[key] = std::move(str_val);
                }
            }
            if (!next.overrides.empty()) {
                const auto parsed = parse_print_overrides(next.overrides);
                if (!parsed.ok)
                    throw ToolFailure(parsed.error);
                next.overrides = parsed.values;
            }
            if (!next.native_overrides.empty()) {
                std::string err;
                auto validated = validate_native_overrides(next, next.native_overrides, err);
                if (!validated)
                    throw ToolFailure(err.empty() ? "Invalid native override value." : err);
                next.native_overrides = std::move(*validated);
            }
            workspace.settings().commit(next);
            return ToolResult::ok({
                {"overrides", next.overrides},
                {"native_overrides", next.native_overrides},
            });
        }));

    // --- Projects & Plates ----------------------------------------------------------------------

    catalog.add(make_mutate_tool(
        "project_new", "Project",
        "Clear all models, plates, and cached slice results in the MCP workspace.",
        {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
        [this](const json&, ToolContext&) {
            std::lock_guard op_lock(workspace.operation_mutex());
            workspace.store().clear();
            workspace.clear_slice_results();
            return ToolResult::ok({{"cleared", true}, {"active_plate_id", workspace.store().active_plate_id()}});
        }));

    catalog.add(make_mutate_tool(
        "project_open", "Project",
        "Open a .3mf project file from an absolute path on the server, restoring its models, plates, and profiles.",
        {{"type", "object"},
         {"properties", {{"path", {{"type", "string"}}}}},
         {"required", {"path"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::filesystem::path path(args.at("path").get<std::string>());
            if (!path.is_absolute() || !std::filesystem::is_regular_file(path))
                throw ToolFailure("Project file must be an existing absolute path: " + path.string());
            std::lock_guard op_lock(workspace.operation_mutex());
            ProjectFileResult res = detail::inspect_project_file(path);
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Failed to open project file." : res.error);
            workspace.store().clear();
            workspace.clear_slice_results();
            if (!res.profiles.vendor.empty())
                workspace.settings().commit(res.profiles);
            std::size_t imported = 0;
            if (!res.restored_models.empty()) {
                std::vector<RestoredModelSource> sources;
                sources.reserve(res.restored_models.size());
                for (const auto& rm : res.restored_models)
                    sources.push_back({rm.path, rm.client_name, rm.media_type, rm.bytes,
                                       rm.transform, rm.plate_index, rm.objects});
                auto first = workspace.store().import_file(path, path.filename().string(), ImportTransfer::copy);
                if (first.ok()) {
                    auto replaced = workspace.store().replace_model_with_restored(
                        first.model->id, sources, res.restored_plates, res.restored_active_plate_index);
                    imported = replaced ? replaced->size() : 0;
                }
            } else {
                auto imp = workspace.store().import_file(path, path.filename().string(), ImportTransfer::copy);
                if (!imp.ok())
                    throw ToolFailure(SessionStore::error_message(imp.error));
                imported = 1;
            }
            return ToolResult::ok({
                {"path", path.string()},
                {"imported_models", imported},
                {"plate_count", workspace.store().plates().size()},
                {"profile", profile_to_json(workspace.settings().snapshot())},
            });
        }));

    catalog.add(make_mutate_tool(
        "project_save", "Project",
        "Save the current MCP workspace (models, plates, profiles, overrides) to a native .3mf file.",
        {{"type", "object"},
         {"properties",
          {{"path", {{"type", "string"}}},
           {"overwrite", {{"type", "boolean"}}}}},
         {"required", {"path"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::filesystem::path out(args.at("path").get<std::string>());
            if (!out.is_absolute())
                throw ToolFailure("Output path must be absolute.");
            if (std::filesystem::exists(out) && !args.value("overwrite", false))
                throw ToolFailure("Output file already exists (pass overwrite: true to replace).");
            std::lock_guard op_lock(workspace.operation_mutex());
            ProjectFileResult res = detail::save_project_file(
                workspace.store().models(), workspace.store().plates(), workspace.store().active_plate_id(),
                workspace.settings().snapshot(), out);
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Failed to save project." : res.error);
            return ToolResult::ok({{"path", res.project_path.string()}, {"bytes", res.bytes}});
        }));

    catalog.add(make_inspect_tool(
        "plate_list", "Plates",
        "List all build plates in the MCP workspace.",
        {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
        [this](const json&, ToolContext&) {
            const auto plates = workspace.store().plates();
            const std::uint64_t active = workspace.store().active_plate_id();
            json items = json::array();
            for (const ModelPlate& plate : plates) {
                items.push_back(plate_to_json(plate, workspace.store().models_for_plate(plate.id).size(),
                                              plate.id == active));
            }
            return ToolResult::ok({{"plates", std::move(items)}, {"active_plate_id", active}});
        }));

    catalog.add(make_mutate_tool(
        "plate_add", "Plates",
        "Add a new build plate to the MCP workspace.",
        {{"type", "object"},
         {"properties", {{"name", {{"type", "string"}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            auto created = workspace.store().add_plate(args.value("name", std::string{}));
            if (!created)
                throw ToolFailure("Could not add build plate (maximum plate limit reached).");
            return ToolResult::ok({{"plate", plate_to_json(*created, 0, created->id == workspace.store().active_plate_id())}});
        }));

    catalog.add(make_mutate_tool(
        "plate_select", "Plates",
        "Set the active build plate by plate id.",
        {{"type", "object"},
         {"properties", {{"plate_id", {{"type", "integer"}, {"minimum", 1}}}}},
         {"required", {"plate_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::uint64_t id = args.at("plate_id").get<std::uint64_t>();
            if (!workspace.store().set_active_plate(id))
                throw ToolFailure("Build plate not found: " + std::to_string(id));
            return ToolResult::ok({{"active_plate_id", id}});
        }));

    catalog.add(make_mutate_tool(
        "plate_settings_set", "Plates",
        "Update bed type, print sequence, spiral mode, or lock state on a build plate.",
        {{"type", "object"},
         {"properties",
          {{"plate_id", {{"type", "integer"}, {"minimum", 1}}},
           {"bed_type", {{"type", "string"}, {"enum", {"inherit", "cool", "engineering", "high_temp", "textured_pei", "textured_cool", "supertack"}}}},
           {"print_sequence", {{"type", "string"}, {"enum", {"inherit", "by_layer", "by_object"}}}},
           {"spiral_mode", {{"type", "string"}, {"enum", {"inherit", "off", "on"}}}},
           {"locked", {{"type", "boolean"}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::uint64_t plate_id = args.value("plate_id", workspace.store().active_plate_id());
            PlateSettings ps = plate_settings_for(workspace.store(), plate_id);
            if (args.contains("bed_type")) {
                auto v = parse_bed_type(args.at("bed_type").get<std::string>());
                if (!v) throw ToolFailure("Invalid bed_type.");
                ps.bed_type = *v;
            }
            if (args.contains("print_sequence")) {
                auto v = parse_print_sequence(args.at("print_sequence").get<std::string>());
                if (!v) throw ToolFailure("Invalid print_sequence.");
                ps.print_sequence = *v;
            }
            if (args.contains("spiral_mode")) {
                auto v = parse_spiral_mode(args.at("spiral_mode").get<std::string>());
                if (!v) throw ToolFailure("Invalid spiral_mode.");
                ps.spiral_mode = *v;
            }
            if (args.contains("locked"))
                ps.locked = args.at("locked").get<bool>();
            if (!workspace.store().set_plate_settings(plate_id, ps))
                throw ToolFailure("Build plate not found: " + std::to_string(plate_id));
            return ToolResult::ok({{"plate_id", plate_id}, {"updated", true}});
        }));

    // --- Models & Geometry ----------------------------------------------------------------------

    catalog.add(make_mutate_tool(
        "object_import", "Objects",
        "Import one or more 3D model files (STL, 3MF, OBJ, STEP) from absolute paths into the active build plate.",
        {{"type", "object"},
         {"properties", {{"paths", {{"type", "array"}, {"items", {{"type", "string"}}}, {"minItems", 1}}}}},
         {"required", {"paths"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            std::lock_guard op_lock(workspace.operation_mutex());
            json imported = json::array();
            for (const std::string& p_str : args.at("paths").get<std::vector<std::string>>()) {
                const std::filesystem::path p(p_str);
                if (!p.is_absolute() || !std::filesystem::is_regular_file(p))
                    throw ToolFailure("Model file must be an existing absolute path: " + p_str);
                ImportResult res = workspace.store().import_file(p, p.filename().string(), ImportTransfer::copy);
                if (!res.ok())
                    throw ToolFailure(SessionStore::error_message(res.error));
                imported.push_back(model_to_json(*res.model));
            }
            return ToolResult::ok({{"models", std::move(imported)}});
        }));

    catalog.add(make_inspect_tool(
        "object_list", "Objects",
        "List models in the MCP workspace (optionally filtered by plate_id).",
        {{"type", "object"},
         {"properties", {{"plate_id", {{"type", "integer"}, {"minimum", 1}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const auto models = args.contains("plate_id")
                                    ? workspace.store().models_for_plate(args.at("plate_id").get<std::uint64_t>())
                                    : workspace.store().models();
            json items = json::array();
            for (const ModelFile& m : models)
                items.push_back(model_to_json(m));
            return ToolResult::ok({{"models", std::move(items)}, {"total", models.size()}});
        }));

    catalog.add(make_mutate_tool(
        "object_transform", "Objects",
        "Set translation (mm), rotation (degrees), uniform scale, or mirroring on a model by id.",
        {{"type", "object"},
         {"properties",
          {{"model_id", {{"type", "integer"}, {"minimum", 1}}},
           {"x_mm", {{"type", "number"}}},
           {"y_mm", {{"type", "number"}}},
           {"z_mm", {{"type", "number"}}},
           {"rotation_x_degrees", {{"type", "number"}}},
           {"rotation_y_degrees", {{"type", "number"}}},
           {"rotation_z_degrees", {{"type", "number"}}},
           {"scale", {{"type", "number"}, {"exclusiveMinimum", 0}}},
           {"mirror_x", {{"type", "boolean"}}},
           {"mirror_y", {{"type", "boolean"}}},
           {"mirror_z", {{"type", "boolean"}}}}},
         {"required", {"model_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::uint64_t id = args.at("model_id").get<std::uint64_t>();
            ModelFile m = find_model_or_throw(workspace.store(), id);
            ModelTransform t = m.transform;
            if (args.contains("x_mm")) t.x_mm = args.at("x_mm").get<double>();
            if (args.contains("y_mm")) t.y_mm = args.at("y_mm").get<double>();
            if (args.contains("z_mm")) t.z_mm = args.at("z_mm").get<double>();
            if (args.contains("rotation_x_degrees")) t.rotation_x_degrees = args.at("rotation_x_degrees").get<double>();
            if (args.contains("rotation_y_degrees")) t.rotation_y_degrees = args.at("rotation_y_degrees").get<double>();
            if (args.contains("rotation_z_degrees")) t.rotation_z_degrees = args.at("rotation_z_degrees").get<double>();
            if (args.contains("scale")) t.scale = args.at("scale").get<double>();
            if (args.contains("mirror_x")) t.mirror_x = args.at("mirror_x").get<bool>();
            if (args.contains("mirror_y")) t.mirror_y = args.at("mirror_y").get<bool>();
            if (args.contains("mirror_z")) t.mirror_z = args.at("mirror_z").get<bool>();
            if (!workspace.store().update_transform(id, t))
                throw ToolFailure("Failed to update transform for model " + std::to_string(id));
            return ToolResult::ok({{"model_id", id}, {"transform", transform_to_json(t)}});
        }));

    catalog.add(make_mutate_tool(
        "object_delete", "Objects",
        "Remove a model from the MCP workspace by model_id.",
        {{"type", "object"},
         {"properties", {{"model_id", {{"type", "integer"}, {"minimum", 1}}}}},
         {"required", {"model_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::uint64_t id = args.at("model_id").get<std::uint64_t>();
            if (!workspace.store().remove_model(id))
                throw ToolFailure("Model not found: " + std::to_string(id));
            return ToolResult::ok({{"deleted", id}});
        }));

    catalog.add(make_mutate_tool(
        "object_arrange", "Objects",
        "Auto-arrange all models on the active (or specified) build plate using OrcaSlicer's native arranger.",
        {{"type", "object"},
         {"properties", {{"plate_id", {{"type", "integer"}, {"minimum", 1}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            std::lock_guard op_lock(workspace.operation_mutex());
            const std::uint64_t plate_id = args.value("plate_id", workspace.store().active_plate_id());
            const auto inputs = workspace.store().models_for_plate(plate_id);
            if (inputs.empty())
                throw ToolFailure("No models on plate " + std::to_string(plate_id));
            ModelArrangeRequest req;
            req.plate_id = plate_id;
            req.profiles = workspace.settings().snapshot();
            req.plate_settings = plate_settings_for(workspace.store(), plate_id);
            for (const auto& m : inputs)
                req.model_ids.push_back(m.id);
            ModelArrangeResult res = detail::arrange_models(inputs, req);
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Arrangement failed." : res.error);
            std::vector<ModelInstanceArrangementUpdate> updates;
            updates.reserve(res.placements.size());
            for (const auto& pl : res.placements) {
                updates.push_back({pl.model_id, pl.object_index, pl.instance_index,
                                   pl.offset_x_mm, pl.offset_y_mm, pl.rotation_z_degrees});
            }
            workspace.store().set_model_instance_arrangements(updates);
            return ToolResult::ok({{"plate_id", plate_id}, {"arranged_count", res.placements.size()}});
        }));

    catalog.add(make_mutate_tool(
        "object_cut", "Objects",
        "Cut a model along an X, Y, or Z plane at a normalized position (0..1).",
        {{"type", "object"},
         {"properties",
          {{"model_id", {{"type", "integer"}, {"minimum", 1}}},
           {"axis", {{"type", "string"}, {"enum", {"x", "y", "z"}}}},
           {"position", {{"type", "number"}, {"minimum", 0.0}, {"maximum", 1.0}}},
           {"keep_upper", {{"type", "boolean"}}},
           {"keep_lower", {{"type", "boolean"}}},
           {"keep_as_parts", {{"type", "boolean"}}}}},
         {"required", {"model_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            std::lock_guard op_lock(workspace.operation_mutex());
            const std::uint64_t id = args.at("model_id").get<std::uint64_t>();
            ModelFile m = find_model_or_throw(workspace.store(), id);
            ModelCutRequest req;
            req.model_id = id;
            const std::string ax = to_lower(args.value("axis", std::string("z")));
            req.axis = ax == "x" ? ModelCutAxis::x : (ax == "y" ? ModelCutAxis::y : ModelCutAxis::z);
            req.position = args.value("position", 0.5);
            req.keep_upper = args.value("keep_upper", true);
            req.keep_lower = args.value("keep_lower", true);
            req.keep_as_parts = args.value("keep_as_parts", false);
            ModelCutResult res = detail::cut_model(m, req, workspace.store().root(), "mcp-cut-" + std::to_string(id));
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Plane cut failed." : res.error);
            std::vector<DerivedModelSource> derived;
            for (const auto& o : res.outputs)
                derived.push_back({o.path, o.client_name, "model/3mf", o.bytes});
            auto replaced = workspace.store().replace_model_with_derived_sources(id, std::move(derived));
            json out = json::array();
            if (replaced) {
                for (const auto& rm : *replaced)
                    out.push_back(model_to_json(rm));
            }
            return ToolResult::ok({{"models", std::move(out)}});
        }));

    catalog.add(make_mutate_tool(
        "object_simplify", "Objects",
        "Simplify a model part's mesh using native quadric edge-collapse decimation.",
        {{"type", "object"},
         {"properties",
          {{"model_id", {{"type", "integer"}, {"minimum", 1}}},
           {"decimate_ratio_percent", {{"type", "number"}, {"exclusiveMinimum", 0.0}, {"exclusiveMaximum", 100.0}}}}},
         {"required", {"model_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            std::lock_guard op_lock(workspace.operation_mutex());
            const std::uint64_t id = args.at("model_id").get<std::uint64_t>();
            ModelFile m = find_model_or_throw(workspace.store(), id);
            ModelSimplifyRequest req;
            req.model_id = id;
            req.decimate_ratio_percent = args.value("decimate_ratio_percent", 50.0);
            ModelSimplifyResult res = detail::simplify_model(m, req, workspace.store().root(),
                                                             "mcp-simplify-" + std::to_string(id));
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Mesh simplification failed." : res.error);
            workspace.store().replace_model_with_derived_sources(id, {{res.path, res.client_name, "model/3mf", res.bytes}});
            return ToolResult::ok({
                {"original_triangles", res.original_triangles},
                {"simplified_triangles", res.simplified_triangles},
            });
        }));

    catalog.add(make_mutate_tool(
        "object_repair", "Objects",
        "Repair a model's mesh using OrcaSlicer's native mesh repair.",
        {{"type", "object"},
         {"properties", {{"model_id", {{"type", "integer"}, {"minimum", 1}}}}},
         {"required", {"model_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            std::lock_guard op_lock(workspace.operation_mutex());
            const std::uint64_t id = args.at("model_id").get<std::uint64_t>();
            ModelFile m = find_model_or_throw(workspace.store(), id);
            ModelRepairRequest req;
            req.model_id = id;
            ModelRepairResult res = detail::repair_model(m, req, workspace.store().root(),
                                                         "mcp-repair-" + std::to_string(id));
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Mesh repair failed." : res.error);
            if (res.modified)
                workspace.store().replace_model_with_derived_sources(id, {{res.path, res.client_name, "model/3mf", res.bytes}});
            return ToolResult::ok({
                {"modified", res.modified},
                {"welded_vertices", res.welded_vertices},
                {"removed_triangles", res.removed_triangles},
                {"filled_holes", res.filled_holes},
                {"self_intersections", res.self_intersections},
            });
        }));

    catalog.add(make_mutate_tool(
        "object_split", "Objects",
        "Split a model into separate objects or parts.",
        {{"type", "object"},
         {"properties",
          {{"model_id", {{"type", "integer"}, {"minimum", 1}}},
           {"mode", {{"type", "string"}, {"enum", {"objects", "parts"}}}}}},
         {"required", {"model_id"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            std::lock_guard op_lock(workspace.operation_mutex());
            const std::uint64_t id = args.at("model_id").get<std::uint64_t>();
            ModelFile m = find_model_or_throw(workspace.store(), id);
            ModelSplitRequest req;
            req.model_id = id;
            req.mode = args.value("mode", std::string("objects")) == "parts" ? ModelSplitMode::parts
                                                                             : ModelSplitMode::objects;
            ModelSplitResult res = detail::split_model(m, req, workspace.store().root(),
                                                       "mcp-split-" + std::to_string(id));
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Model split failed." : res.error);
            std::vector<DerivedModelSource> derived;
            for (const auto& o : res.outputs)
                derived.push_back({o.path, o.client_name, "model/3mf", o.bytes});
            auto replaced = workspace.store().replace_model_with_derived_sources(id, std::move(derived));
            json out = json::array();
            if (replaced) {
                for (const auto& rm : *replaced)
                    out.push_back(model_to_json(rm));
            }
            return ToolResult::ok({{"piece_count", res.piece_count}, {"models", std::move(out)}});
        }));

    catalog.add(make_mutate_tool(
        "object_boolean", "Objects",
        "Combine two models with native mesh boolean union, difference, or intersection.",
        {{"type", "object"},
         {"properties",
          {{"source_id", {{"type", "integer"}, {"minimum", 1}}},
           {"tool_id", {{"type", "integer"}, {"minimum", 1}}},
           {"operation", {{"type", "string"}, {"enum", {"union", "difference", "intersection"}}}}}},
         {"required", {"source_id", "tool_id", "operation"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            std::lock_guard op_lock(workspace.operation_mutex());
            const std::uint64_t src_id = args.at("source_id").get<std::uint64_t>();
            const std::uint64_t tool_id = args.at("tool_id").get<std::uint64_t>();
            ModelFile src = find_model_or_throw(workspace.store(), src_id);
            ModelFile tool = find_model_or_throw(workspace.store(), tool_id);
            ModelBooleanRequest req;
            req.source_id = src_id;
            req.tool_id = tool_id;
            const std::string op = args.at("operation").get<std::string>();
            req.operation = op == "difference" ? ModelBooleanOperation::difference
                                               : (op == "intersection" ? ModelBooleanOperation::intersection
                                                                       : ModelBooleanOperation::union_operation);
            ModelBooleanResult res = detail::run_boolean(src, tool, req, workspace.store().root(),
                                                         "mcp-bool-" + std::to_string(src_id));
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Boolean operation failed." : res.error);
            auto replaced = workspace.store().replace_models_with_derived_sources(
                {src_id, tool_id}, {{res.path, res.client_name, "model/3mf", res.bytes}});
            json out = json::array();
            if (replaced) {
                for (const auto& rm : *replaced)
                    out.push_back(model_to_json(rm));
            }
            return ToolResult::ok({{"triangles", res.triangles}, {"models", std::move(out)}});
        }));

    catalog.add(make_mutate_tool(
        "object_export_stl", "Objects",
        "Export a transformed model as a binary STL file to an absolute path.",
        {{"type", "object"},
         {"properties",
          {{"model_id", {{"type", "integer"}, {"minimum", 1}}},
           {"path", {{"type", "string"}}},
           {"overwrite", {{"type", "boolean"}}}}},
         {"required", {"model_id", "path"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::filesystem::path out(args.at("path").get<std::string>());
            if (!out.is_absolute())
                throw ToolFailure("Output path must be absolute.");
            if (std::filesystem::exists(out) && !args.value("overwrite", false))
                throw ToolFailure("Output file already exists (pass overwrite: true to replace).");
            ModelFile m = find_model_or_throw(workspace.store(), args.at("model_id").get<std::uint64_t>());
            ModelExportResult res = detail::export_model_stl(m, out);
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "STL export failed." : res.error);
            return ToolResult::ok({{"path", res.path.string()}, {"bytes", res.bytes}});
        }));

    catalog.add(make_mutate_tool(
        "text_emboss", "Objects",
        "Create a 3D text model on the active build plate using OrcaSlicer's native text embosser.",
        {{"type", "object"},
         {"properties",
          {{"text", {{"type", "string"}, {"minLength", 1}}},
           {"font_id", {{"type", "string"}, {"enum", {"sarabun-medium", "sarabun-semibold", "nanum-gothic", "nanum-gothic-bold", "harmonyos-sc", "harmonyos-sc-bold"}}}},
           {"height_mm", {{"type", "number"}, {"exclusiveMinimum", 0}}},
           {"depth_mm", {{"type", "number"}, {"exclusiveMinimum", 0}}},
           {"rotation_z_degrees", {{"type", "number"}}}}},
         {"required", {"text"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext& ctx) {
            std::lock_guard op_lock(workspace.operation_mutex());
            TextEmbossRequest req;
            req.text = args.at("text").get<std::string>();
            req.font_id = args.value("font_id", std::string("sarabun-medium"));
            req.height_mm = args.value("height_mm", 10.0);
            req.depth_mm = args.value("depth_mm", 2.0);
            req.rotation_z_degrees = args.value("rotation_z_degrees", 0.0);
            std::atomic_bool canceled{false};
            TextEmbossResult res = detail::generate_text_model(req, std::nullopt, workspace.store().root(),
                                                               "mcp-text", canceled);
            if (ctx.cancelled())
                throw ToolFailure("Text emboss canceled.");
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Text generation failed." : res.error);
            auto imp = workspace.store().import_file(res.path, res.client_name, ImportTransfer::move);
            if (!imp.ok())
                throw ToolFailure(SessionStore::error_message(imp.error));
            return ToolResult::ok({{"model", model_to_json(*imp.model)}});
        }));

    // --- Slicing & Calibration ------------------------------------------------------------------

    catalog.add(make_mutate_tool(
        "plate_slice", "Slicing",
        "Slice the active (or specified) build plate through libslic3r and return print time, filament usage, and G-code path.",
        {{"type", "object"},
         {"properties", {{"plate_id", {{"type", "integer"}, {"minimum", 1}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext& ctx) {
            if (!SliceJob::slicing_available())
                throw ToolFailure("Native libslic3r slicing engine is unavailable in this build.");
            ctx.begin_operation();
            std::lock_guard op_lock(workspace.operation_mutex());
            const std::uint64_t plate_id = args.value("plate_id", workspace.store().active_plate_id());
            const auto inputs = workspace.store().models_for_plate(plate_id);
            if (inputs.empty())
                throw ToolFailure("No models on plate " + std::to_string(plate_id));
            const ProfileSelection profiles = workspace.settings().snapshot();
            const std::uint64_t settings_rev = workspace.settings().revision();
            const std::uint64_t fingerprint = workspace.store().slice_fingerprint(plate_id);
            const PlateSettings plate_settings = plate_settings_for(workspace.store(), plate_id);
            const std::filesystem::path gcode_path = workspace.next_output_path("mcp-slice-p" + std::to_string(plate_id), ".gcode");
            std::atomic<bool> canceled{false};
            SliceResult res = detail::slice_files(
                inputs, gcode_path, profiles, plate_settings, canceled,
                [&](const SliceProgress&) {
                    if (ctx.cancelled())
                        canceled.store(true, std::memory_order_release);
                });
            res.plate_id = plate_id;
            res.project_fingerprint = fingerprint;
            res.settings_revision = settings_rev;
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Slicing failed." : res.error);
            workspace.store_slice_result(plate_id, res);
            workspace.output().set({res.gcode_path, res.gcode_path.filename().string(),
                                    res.statistics.gcode_bytes, true, res.used_filaments});
            return ToolResult::ok(slice_stats_to_json(res, true));
        },
        false, true, 120000));

    catalog.add(make_inspect_tool(
        "plate_slice_stats", "Slicing",
        "Return the latest slice statistics and G-code path for the active (or specified) build plate.",
        {{"type", "object"},
         {"properties", {{"plate_id", {{"type", "integer"}, {"minimum", 1}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::uint64_t plate_id = args.value("plate_id", workspace.store().active_plate_id());
            auto res = workspace.slice_result(plate_id);
            if (!res)
                throw ToolFailure("No slice result available for plate " + std::to_string(plate_id));
            return ToolResult::ok(slice_stats_to_json(*res, workspace.slice_result_is_current(*res)));
        }));

    catalog.add(make_mutate_tool(
        "gcode_export", "Slicing",
        "Copy the latest sliced G-code for a build plate to an absolute destination path.",
        {{"type", "object"},
         {"properties",
          {{"path", {{"type", "string"}}},
           {"plate_id", {{"type", "integer"}, {"minimum", 1}}},
           {"overwrite", {{"type", "boolean"}}}}},
         {"required", {"path"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const std::filesystem::path dst(args.at("path").get<std::string>());
            if (!dst.is_absolute())
                throw ToolFailure("Output path must be absolute.");
            if (std::filesystem::exists(dst) && !args.value("overwrite", false))
                throw ToolFailure("Output file already exists (pass overwrite: true to replace).");
            const std::uint64_t plate_id = args.value("plate_id", workspace.store().active_plate_id());
            auto res = workspace.slice_result(plate_id);
            if (!res || !res->success || !std::filesystem::is_regular_file(res->gcode_path))
                throw ToolFailure("No sliced G-code available for plate " + std::to_string(plate_id));
            std::error_code ec;
            std::filesystem::copy_file(res->gcode_path, dst,
                                       std::filesystem::copy_options::overwrite_existing, ec);
            if (ec)
                throw ToolFailure("Failed to export G-code: " + ec.message());
            return ToolResult::ok({{"path", dst.string()}, {"bytes", res->statistics.gcode_bytes}});
        }));

    catalog.add(make_mutate_tool(
        "calibration_generate", "Slicing",
        "Generate a native calibration test G-code (temperature_tower, flow_rate, pressure_advance_line, pressure_advance_tower, pressure_advance_pattern, retraction_tower, max_volumetric_speed, vfa_tower).",
        {{"type", "object"},
         {"properties",
          {{"kind", {{"type", "string"}, {"enum", {"temperature_tower", "max_volumetric_speed", "pressure_advance_line", "pressure_advance_tower", "pressure_advance_pattern", "flow_rate", "retraction_tower", "vfa_tower"}}}},
           {"start", {{"type", "number"}}},
           {"end", {{"type", "number"}}},
           {"step", {{"type", "number"}}}}},
         {"required", {"kind"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext& ctx) {
            ctx.begin_operation();
            std::lock_guard op_lock(workspace.operation_mutex());
            const std::string k = args.at("kind").get<std::string>();
            CalibrationKind kind = CalibrationKind::temperature_tower;
            if (k == "max_volumetric_speed") kind = CalibrationKind::max_volumetric_speed;
            else if (k == "pressure_advance_line") kind = CalibrationKind::pressure_advance_line;
            else if (k == "pressure_advance_tower") kind = CalibrationKind::pressure_advance_tower;
            else if (k == "pressure_advance_pattern") kind = CalibrationKind::pressure_advance_pattern;
            else if (k == "flow_rate") kind = CalibrationKind::flow_rate;
            else if (k == "retraction_tower") kind = CalibrationKind::retraction_tower;
            else if (k == "vfa_tower") kind = CalibrationKind::vfa_tower;

            CalibrationRequest req;
            req.profiles = workspace.settings().snapshot();
            calibration_default_params(req.profiles, kind, req.params);
            if (args.contains("start")) req.params.start = args.at("start").get<double>();
            if (args.contains("end")) req.params.end = args.at("end").get<double>();
            if (args.contains("step")) req.params.step = args.at("step").get<double>();
            req.gcode_path = workspace.next_output_path("mcp-calib-" + k, ".gcode");
            req.display_name = req.gcode_path.filename().string();

            std::atomic<bool> canceled{false};
            SliceResult res = detail::run_calibration(req, canceled, [&](const SliceProgress&) {
                if (ctx.cancelled())
                    canceled.store(true, std::memory_order_release);
            });
            if (!res.success)
                throw ToolFailure(res.error.empty() ? "Calibration generation failed." : res.error);
            workspace.output().set({res.gcode_path, req.display_name, res.statistics.gcode_bytes, false, res.used_filaments});
            return ToolResult::ok(slice_stats_to_json(res, true));
        },
        false, true, 120000));

    // --- Printers -------------------------------------------------------------------------------

    catalog.add(make_inspect_tool(
        "printer_discover", "Printers",
        "Run server-side LAN UDP discovery for FlashForge printers.",
        {{"type", "object"},
         {"properties", {{"timeout_ms", {{"type", "integer"}, {"minimum", 500}, {"maximum", 15000}}}}},
         {"additionalProperties", false}},
        [](const json& args, ToolContext&) {
            const int timeout_ms = args.value("timeout_ms", 3000);
            FlashforgeDiscoveryResult res = discover_flashforge_hosts(timeout_ms);
            json printers = json::array();
            for (const auto& p : res.printers) {
                printers.push_back({
                    {"name", p.name},
                    {"serial_number", p.serial_number},
                    {"endpoint", p.endpoint},
                });
            }
            return ToolResult::ok({{"ok", res.ok}, {"message", res.message}, {"printers", std::move(printers)}});
        },
        true));

    catalog.add(make_mutate_tool(
        "printer_configure", "Printers",
        "Configure the target printer host connection in the MCP workspace (credentials are never echoed back).",
        {{"type", "object"},
         {"properties",
          {{"host", {{"type", "string"}, {"enum", {"moonraker", "octoprint", "prusalink", "prusaconnect", "duet", "astrobox", "esp3d", "flashair", "flashforge"}}}},
           {"endpoint", {{"type", "string"}}},
           {"api_key", {{"type", "string"}}},
           {"serial_number", {{"type", "string"}}}}},
         {"required", {"host", "endpoint"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            auto host = parse_host_type(args.at("host").get<std::string>());
            if (!host)
                throw ToolFailure("Unsupported printer host type.");
            const auto norm = normalize_printer_endpoint(args.at("endpoint").get<std::string>(), *host);
            if (!norm.valid)
                throw ToolFailure(norm.error);
            PrinterConnection conn = workspace.printer_connection().snapshot();
            conn.host = *host;
            conn.endpoint = norm.endpoint;
            if (args.contains("api_key")) conn.api_key = args.at("api_key").get<std::string>();
            if (args.contains("serial_number")) conn.serial_number = args.at("serial_number").get<std::string>();
            workspace.printer_connection().set(conn);
            return ToolResult::ok({
                {"host", host_type_to_string(conn.host)},
                {"endpoint", conn.endpoint},
                {"has_api_key", !conn.api_key.empty()},
                {"serial_number", conn.serial_number},
            });
        }));

    catalog.add(make_inspect_tool(
        "printer_test", "Printers",
        "Test connectivity to the configured printer host.",
        {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
        [this](const json&, ToolContext&) {
            const PrinterConnection conn = workspace.printer_connection().snapshot();
            if (conn.endpoint.empty())
                throw ToolFailure("No printer configured. Call `printer_configure` first.");
            PrinterHostResult res = test_printer_host({conn.host, conn.endpoint, conn.api_key, conn.serial_number});
            return ToolResult::ok({{"ok", res.ok}, {"message", res.message}});
        },
        true));

    catalog.add(make_inspect_tool(
        "printer_status", "Printers",
        "Fetch live status (temperatures, progress, layer, state) from a configured FlashForge local API printer.",
        {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
        [this](const json&, ToolContext&) {
            const PrinterConnection conn = workspace.printer_connection().snapshot();
            if (conn.endpoint.empty() || conn.host != PrinterHostType::flashforge)
                throw ToolFailure("Live status currently requires a configured FlashForge local API printer.");
            FlashforgeOperationResult res = fetch_flashforge_status({conn.host, conn.endpoint, conn.api_key, conn.serial_number});
            if (!res.ok || !res.status)
                throw ToolFailure(res.message.empty() ? "Failed to read printer status." : res.message);
            const auto& s = *res.status;
            return ToolResult::ok({
                {"state", s.state},
                {"printer_name", s.printer_name},
                {"filename", s.filename},
                {"firmware_version", s.firmware_version},
                {"error_code", s.error_code},
                {"progress", s.progress},
                {"nozzle_temperature", s.nozzle_temperature},
                {"nozzle_target_temperature", s.nozzle_target_temperature},
                {"bed_temperature", s.bed_temperature},
                {"bed_target_temperature", s.bed_target_temperature},
                {"elapsed_seconds", s.elapsed_seconds},
                {"remaining_seconds", s.remaining_seconds},
                {"current_layer", s.current_layer},
                {"total_layers", s.total_layers},
                {"cooling_fan_speed", s.cooling_fan_speed},
            });
        },
        true));

    catalog.add(make_inspect_tool(
        "flashforge_slots", "Printers",
        "Read loaded IFS material slots and colors from a configured FlashForge local API printer.",
        {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}},
        [this](const json&, ToolContext&) {
            const PrinterConnection conn = workspace.printer_connection().snapshot();
            if (conn.endpoint.empty() || conn.host != PrinterHostType::flashforge)
                throw ToolFailure("Requires a configured FlashForge local API printer.");
            FlashforgePrepareResult res = prepare_flashforge_host(
                {conn.host, conn.endpoint, conn.api_key, conn.serial_number}, workspace.settings().snapshot());
            if (!res.ok)
                throw ToolFailure(res.message.empty() ? "Failed to read FlashForge material slots." : res.message);
            json slots = json::array();
            for (const auto& sl : res.slots) {
                slots.push_back({
                    {"slot_id", sl.slot_id},
                    {"has_filament", sl.has_filament},
                    {"material_name", sl.material_name},
                    {"material_color", sl.material_color},
                });
            }
            return ToolResult::ok({
                {"supports_material_station", res.supports_material_station},
                {"flow_calibration_supported", res.flow_calibration_supported},
                {"slots", std::move(slots)},
            });
        },
        true));

    catalog.add(make_mutate_tool(
        "printer_upload", "Printers",
        "Upload the latest sliced G-code (or an explicit G-code file path) to the configured printer.",
        {{"type", "object"},
         {"properties",
          {{"gcode_path", {{"type", "string"}}},
           {"upload_name", {{"type", "string"}}}}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext& ctx) {
            const PrinterConnection conn = workspace.printer_connection().snapshot();
            if (conn.endpoint.empty())
                throw ToolFailure("No printer configured. Call `printer_configure` first.");
            std::filesystem::path src;
            std::string name;
            if (args.contains("gcode_path")) {
                src = std::filesystem::path(args.at("gcode_path").get<std::string>());
                name = args.value("upload_name", src.filename().string());
            } else {
                const PrintableOutput out = workspace.output().snapshot();
                if (!out.valid())
                    throw ToolFailure("No sliced G-code available. Slice a plate or provide `gcode_path`.");
                src = out.path;
                name = args.value("upload_name", out.filename);
            }
            if (!std::filesystem::is_regular_file(src))
                throw ToolFailure("G-code file does not exist: " + src.string());
            std::atomic_bool canceled{false};
            PrinterHostResult res = upload_printer_file(
                {conn.host, conn.endpoint, conn.api_key, conn.serial_number}, src, name,
                [&](std::size_t, std::size_t) {
                    if (ctx.cancelled())
                        canceled.store(true, std::memory_order_release);
                },
                &canceled);
            if (!res.ok)
                throw ToolFailure(res.message.empty() ? "Printer upload failed." : res.message);
            return ToolResult::ok({{"ok", true}, {"message", res.message}, {"upload_name", name}});
        },
        true, true, 120000));

    catalog.add(make_mutate_tool(
        "printer_control", "Printers",
        "Send a print job control command (pause, resume, cancel) or temperature/fan target to a configured FlashForge printer.",
        {{"type", "object"},
         {"properties",
          {{"action", {{"type", "string"}, {"enum", {"pause", "resume", "cancel", "temperatures", "fan"}}}},
           {"nozzle_temperature", {{"type", "integer"}, {"minimum", 0}, {"maximum", 350}}},
           {"bed_temperature", {{"type", "integer"}, {"minimum", 0}, {"maximum", 150}}},
           {"fan_percent", {{"type", "integer"}, {"minimum", 0}, {"maximum", 100}}}}},
         {"required", {"action"}},
         {"additionalProperties", false}},
        [this](const json& args, ToolContext&) {
            const PrinterConnection conn = workspace.printer_connection().snapshot();
            if (conn.endpoint.empty() || conn.host != PrinterHostType::flashforge)
                throw ToolFailure("Requires a configured FlashForge local API printer.");
            const PrinterHostRequest req{conn.host, conn.endpoint, conn.api_key, conn.serial_number};
            const std::string action = args.at("action").get<std::string>();
            FlashforgeOperationResult res;
            if (action == "temperatures") {
                res = set_flashforge_temperatures(req, args.value("nozzle_temperature", 0),
                                                  args.value("bed_temperature", 0));
            } else if (action == "fan") {
                res = set_flashforge_fan(req, args.value("fan_percent", 0));
            } else {
                res = control_flashforge_job(req, action);
            }
            if (!res.ok)
                throw ToolFailure(res.message.empty() ? "Printer command failed." : res.message);
            return ToolResult::ok({{"ok", true}, {"action", action}, {"message", res.message}});
        },
        true));
}

WebMcpServer::WebMcpServer(WebMcpServerConfig config)
    : m_impl(std::make_unique<Impl>(std::move(config)))
{}

WebMcpServer::~WebMcpServer()
{
    stop();
}

bool WebMcpServer::start(std::string& error)
{
    if (running())
        return true;
    const boost::filesystem::path data_dir(m_impl->config.data_dir.string());
    if (!m_impl->config.token_override.empty()) {
        m_impl->token = m_impl->config.token_override;
    } else {
        m_impl->token = Slic3r::GUI::Mcp::load_or_create_token(data_dir, error);
        if (m_impl->token.empty())
            return false;
    }

    m_impl->http = std::make_unique<McpHttpServer>(
        m_impl->token,
        [impl = m_impl.get()](const PostRequest& req) -> PostReply {
            return impl->protocol->handle_post(req);
        });
    if (!m_impl->http->start(m_impl->config.port, error)) {
        m_impl->http.reset();
        return false;
    }

    if (m_impl->config.write_discovery_file) {
        const std::uint16_t bound = m_impl->http->port();
        json info = {
            {"url", "http://127.0.0.1:" + std::to_string(bound) + "/mcp"},
            {"port", bound},
            {"version", SLIC3R_VERSION},
            {"token", m_impl->token},
#ifndef _WIN32
            {"pid", static_cast<std::int64_t>(::getpid())},
#endif
        };
        std::string disc_err;
        Slic3r::GUI::Mcp::write_discovery(data_dir, info, disc_err);
    }
    return true;
}

void WebMcpServer::stop()
{
    if (!m_impl)
        return;
    m_impl->stopping.store(true, std::memory_order_release);
    m_impl->jobs.wake_all();
    m_impl->ui_invoker.shutdown();
    if (m_impl->http) {
        m_impl->http->stop(true);
        m_impl->http.reset();
    }
    if (m_impl->config.write_discovery_file) {
        const boost::filesystem::path data_dir(m_impl->config.data_dir.string());
        Slic3r::GUI::Mcp::remove_discovery(data_dir);
    }
}

bool WebMcpServer::running() const
{
    return m_impl && m_impl->http && m_impl->http->running();
}

std::uint16_t WebMcpServer::port() const
{
    return running() ? m_impl->http->port() : 0;
}

const std::string& WebMcpServer::token() const
{
    return m_impl->token;
}

std::filesystem::path WebMcpServer::token_file() const
{
    return std::filesystem::path(Slic3r::GUI::Mcp::mcp_dir(boost::filesystem::path(m_impl->config.data_dir.string())).string()) / "token";
}

std::filesystem::path WebMcpServer::discovery_file() const
{
    return std::filesystem::path(Slic3r::GUI::Mcp::discovery_path(boost::filesystem::path(m_impl->config.data_dir.string())).string());
}

WebMcpWorkspace& WebMcpServer::workspace()
{
    return m_impl->workspace;
}

} // namespace orca::web
