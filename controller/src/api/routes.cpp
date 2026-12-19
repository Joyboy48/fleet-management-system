#include "api/routes.h"

#include "api/alert_webhook.h"
#include "api/auth_guard.h"
#include "api/json_views.h"
#include "app/config.h"
#include "core/chaos.h"
#include "core/node_registry.h"
#include "core/remediation_engine.h"
#include "core/validation.h"
#include "infra/audit_logger.h"
#include "infra/event_bus.h"
#include "infra/metrics.h"
#include "infra/prometheus_targets.h"
#include "infra/ssh_executor.h"

#include "httplib.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

using json = nlohmann::json;

namespace {

constexpr size_t kMaxBodyBytes    = 64 * 1024;
constexpr size_t kMaxCommandBytes = 4096;
// Each open stream holds an httplib worker thread while it waits. That can't
// starve the REST API: the pool starts at max(8, cores-1) threads and grows on
// demand to 4x that (CPPHTTPLIB_THREAD_POOL_MAX_COUNT) whenever none is idle,
// so 8 streams leave at least 24 workers for everything else.
constexpr size_t kMaxEventStreams = 8;
constexpr std::chrono::seconds kKeepAlive{15};

std::string dump(const json& j, int indent = -1) { return dump_json(j, indent); }

void publish(AppContext& ctx, const char* type, const json& data) {
    if (ctx.events) ctx.events->publish(type, dump(data));
}

void json_error(httplib::Response& res, int status, const std::string& msg) {
    res.status = status;
    res.set_content(dump(json{{"error", msg}}), "application/json");
}

const char* const kPasswordDisabled =
    "SSH password auth is disabled on this controller; use SSH keys";

SshRequest make_ssh_request(const Config& cfg, const std::string& host, const std::string& user,
                            const std::string& command, int port, const std::string& password) {
    SshRequest r;
    r.host                 = host;
    r.user                 = user;
    r.command              = command;
    r.port                 = port;
    r.password             = password;
    r.private_key_path     = cfg.ssh_key_path;
    r.known_hosts_path     = cfg.ssh_known_hosts;
    r.accept_new_host_keys = (cfg.ssh_host_key_policy == "accept-new");
    r.allow_password       = cfg.allow_ssh_password;
    r.timeout_sec          = cfg.ssh_timeout_sec;
    return r;
}

// Validates optional SSH fields shared by /register and DELETE /nodes.
// Returns an error message, or "" if they're fine (or absent).
std::string check_ssh_fields(const Config& cfg, const std::string& user,
                             const std::string& password, int port) {
    if (user.empty()) return "";
    if (!is_valid_ssh_user(user)) return "invalid ssh_user";
    if (!is_valid_port(port)) return "ssh_port must be in range 1-65535";
    if (!password.empty() && !cfg.allow_ssh_password) return kPasswordDisabled;
    return "";
}

// The key comes from X-API-Key, or from "Authorization: Bearer <key>"
// (Alertmanager can send the latter, but not custom headers).
std::string presented_key(const httplib::Request& req) {
    std::string key = req.get_header_value("X-API-Key");
    if (!key.empty()) return key;
    const std::string auth = req.get_header_value("Authorization");
    const std::string prefix = "Bearer ";
    return auth.compare(0, prefix.size(), prefix) == 0 ? auth.substr(prefix.size()) : "";
}

bool authorize(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    switch (ctx.auth.check(presented_key(req), req.remote_addr)) {
        case AuthGuard::Decision::Allowed:
            return true;
        case AuthGuard::Decision::LockedOut:
            res.set_header("Retry-After", "60");
            json_error(res, 429, "Too many failed authentication attempts. Try again later.");
            return false;
        case AuthGuard::Decision::Unauthorized:
        default:
            ctx.audit.log_event("unknown", req.remote_addr, "auth_failed",
                                req.method + " " + req.path, "denied");
            json_error(res, 401, "Unauthorized: invalid or missing X-API-Key");
            return false;
    }
}

// Wraps a handler with request counting and authentication.
template <typename Handler>
auto protect(AppContext& ctx, Handler handler) {
    return [&ctx, handler](const httplib::Request& req, httplib::Response& res) {
        ctx.metrics.increment_http_requests();
        if (!authorize(ctx, req, res)) return;
        try {
            handler(req, res);
        } catch (const json::exception& e) {
            json_error(res, 400, std::string("Bad request: ") + e.what());
        }
    };
}

// ── POST /register ─────────────────────────────────────────────────────────
void handle_register(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    auto body = json::parse(req.body);
    std::string name     = body.value("name", "");
    std::string ip       = body.value("ip", "");
    int         port     = body.value("port", 0);
    std::string ssh_user = body.value("ssh_user", "");
    std::string ssh_pass = body.value("ssh_password", "");
    int         ssh_port = body.value("ssh_port", 22);

    if (!is_valid_node_name(name)) {
        return json_error(res, 400, "name must be alphanumeric/hyphens/underscores, max 64 chars");
    }
    if (!is_valid_host(ip)) return json_error(res, 400, "ip must be a valid hostname or IP address");
    if (!is_valid_port(port)) return json_error(res, 400, "port must be in range 1-65535");
    if (auto err = check_ssh_fields(ctx.cfg, ssh_user, ssh_pass, ssh_port); !err.empty()) {
        return json_error(res, 400, err);
    }

    auto added = ctx.registry.add(name, ip, port);
    switch (added.status) {
        case NodeRegistry::AddStatus::DuplicateName: return json_error(res, 409, "node already registered");
        case NodeRegistry::AddStatus::NoFreePort:    return json_error(res, 409, "no free port on that host");
        case NodeRegistry::AddStatus::StoreError:    return json_error(res, 500, "database insert failed");
        case NodeRegistry::AddStatus::Added:         break;
    }
    const Node& node = added.node;
    ctx.targets.add(node.ip, node.port);
    std::cout << "[INFO] Registered node: " << node.name << " at " << endpoint_of(node) << "\n";

    json resp = {
        {"status", "registered"},
        {"name", node.name},
        {"ip", node.ip},
        {"port", node.port},
        {"ssh_auto_start", !ssh_user.empty()},
    };

    if (!ssh_user.empty()) {
        // name and port are validated, so they're safe inside this command
        std::string docker_cmd =
            "FINAL_PORT=" + std::to_string(node.port) + "; "
            "while ss -tln | grep -q \":$FINAL_PORT \"; do FINAL_PORT=$((FINAL_PORT + 1)); done; "
            "docker run -d --rm --name " + node.name +
            " -p $FINAL_PORT:9100 quay.io/prometheus/node-exporter:v1.8.2"
            " && echo \"Started on port $FINAL_PORT\"";
        SshResult r = run_ssh_command(make_ssh_request(ctx.cfg, node.ip, ssh_user, docker_cmd, ssh_port, ssh_pass));
        ctx.metrics.increment_ssh_commands();
        resp["ssh_ok"]          = r.ok;
        resp["ssh_exit_status"] = r.exit_status;
        resp["ssh_output"]      = ssh_result_to_text(r);
    }

    ctx.audit.log_event(ctx.auth.actor_id(), req.remote_addr, "register", node.name, "success",
                        endpoint_of(node));
    publish(ctx, "node", {{"kind", "registered"}, {"node", to_json(node)}});
    res.set_content(dump(resp), "application/json");
}

// ── GET /nodes ─────────────────────────────────────────────────────────────
void handle_list_nodes(AppContext& ctx, const httplib::Request&, httplib::Response& res) {
    json out = json::array();
    for (const auto& n : ctx.registry.snapshot()) out.push_back(to_json(n));
    res.set_content(dump(out, 4), "application/json");
}

// ── POST /command ──────────────────────────────────────────────────────────
// Only registered nodes can be targeted, so the controller can't be used to
// reach machines outside the fleet.
void handle_command(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    auto body = json::parse(req.body);
    std::string node_name = body.value("node", "");
    std::string host      = body.value("host", "");
    std::string user      = body.value("user", "");
    std::string password  = body.value("password", "");
    std::string command   = body.value("command", "");
    int         ssh_port  = body.value("ssh_port", 22);

    if ((node_name.empty() && host.empty()) || user.empty() || command.empty()) {
        return json_error(res, 400, "node (or host), user, and command are required");
    }
    if (body.contains("private_key_path")) {
        return json_error(res, 400, "private_key_path is no longer accepted; configure FLEET_SSH_KEY on the controller");
    }
    if (!is_valid_ssh_user(user))          return json_error(res, 400, "invalid user");
    if (!is_valid_port(ssh_port))          return json_error(res, 400, "ssh_port must be in range 1-65535");
    if (command.size() > kMaxCommandBytes) return json_error(res, 400, "command too long (max 4096 bytes)");
    if (!password.empty() && !ctx.cfg.allow_ssh_password) return json_error(res, 400, kPasswordDisabled);

    auto target = node_name.empty() ? ctx.registry.find_by_ip(host) : ctx.registry.find(node_name);
    if (!target) {
        ctx.audit.log_event(ctx.auth.actor_id(), req.remote_addr, "command",
                            node_name.empty() ? host : node_name, "denied",
                            "target is not a registered node: " + command);
        return json_error(res, 403, "target is not a registered fleet node");
    }

    SshResult r = run_ssh_command(make_ssh_request(ctx.cfg, target->ip, user, command, ssh_port, password));
    ctx.metrics.increment_ssh_commands();
    ctx.audit.log_event(ctx.auth.actor_id(), req.remote_addr, "command",
                        target->name + " (" + user + "@" + target->ip + ")",
                        r.ok ? "success" : "failure",
                        r.ok ? command : command + " | error: " + r.error,
                        r.exit_status);
    // For the live view: who ran what where, never the output.
    publish(ctx, "command", {{"node", target->name}, {"user", user}, {"command", command.substr(0, 200)},
                             {"ok", r.ok}, {"exit_status", r.exit_status}});

    json resp = {
        {"node", target->name},
        {"host", target->ip},
        {"command", command},
        {"ok", r.ok},
        {"exit_status", r.exit_status},
        {"stdout", r.stdout_data},
        {"stderr", r.stderr_data},
        {"truncated", r.truncated},
        {"output", ssh_result_to_text(r)},   // combined, for older clients
    };
    if (!r.ok) {
        resp["error"] = r.error;
        res.status = r.timed_out ? 504 : 502;
    }
    res.set_content(dump(resp), "application/json");
}

// ── DELETE /nodes/:name ────────────────────────────────────────────────────
void handle_delete_node(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    std::string name = req.matches[1];
    if (!is_valid_node_name(name)) return json_error(res, 400, "invalid node name");

    std::string ssh_user, ssh_pass;
    int ssh_port = 22;
    if (!req.body.empty()) {
        auto body = json::parse(req.body);
        ssh_user = body.value("ssh_user", "");
        ssh_pass = body.value("ssh_password", "");
        ssh_port = body.value("ssh_port", 22);
    }
    if (auto err = check_ssh_fields(ctx.cfg, ssh_user, ssh_pass, ssh_port); !err.empty()) {
        return json_error(res, 400, err);
    }

    auto removed = ctx.registry.remove(name);
    switch (removed.status) {
        case NodeRegistry::RemoveStatus::NotFound:   return json_error(res, 404, "node not found");
        case NodeRegistry::RemoveStatus::StoreError: return json_error(res, 500, "database delete failed");
        case NodeRegistry::RemoveStatus::Removed:    break;
    }
    const Node& node = removed.node;
    ctx.targets.remove(node.ip, node.port);
    std::cout << "[INFO] Removed node: " << node.name << " at " << endpoint_of(node) << "\n";

    json resp = {{"status", "removed"}, {"name", node.name}, {"ssh_cleanup", !ssh_user.empty()}};
    if (!ssh_user.empty()) {
        // name is validated, so it's safe inside this command
        std::string docker_cmd = "docker stop " + node.name + " && docker rm " + node.name;
        SshResult r = run_ssh_command(make_ssh_request(ctx.cfg, node.ip, ssh_user, docker_cmd, ssh_port, ssh_pass));
        ctx.metrics.increment_ssh_commands();
        resp["ssh_ok"]     = r.ok;
        resp["ssh_output"] = ssh_result_to_text(r);
    }

    ctx.audit.log_event(ctx.auth.actor_id(), req.remote_addr, "delete", node.name, "success",
                        endpoint_of(node));
    publish(ctx, "node", {{"kind", "removed"}, {"node", to_json(node)}});
    res.set_content(dump(resp), "application/json");
}

// ── Self-healing ───────────────────────────────────────────────────────────

// POST /alerts/webhook: Alertmanager notifications -> remediation signals.
// Always answers 200 for a well-formed payload (even if every alert is
// ignored); otherwise Alertmanager would keep retrying.
void handle_alert_webhook(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    std::vector<AlertNotice> notices;
    try {
        notices = parse_alertmanager_payload(json::parse(req.body));
    } catch (const std::invalid_argument& e) {
        return json_error(res, 400, e.what());
    }

    json created = json::array(), ignored = json::array();
    int resolved = 0;
    for (const auto& n : notices) {
        // Prefer an explicit `node` label; fall back to matching `instance` (ip:port).
        std::optional<Node> node;
        if (!n.node.empty()) node = ctx.registry.find(n.node);
        if (!node && !n.instance.empty()) node = ctx.registry.find_by_endpoint(n.instance);
        if (!node) {
            ignored.push_back({{"alert", n.alertname}, {"instance", n.instance},
                               {"reason", "no registered node matches this alert"}});
            continue;
        }
        auto outcome = ctx.remediation.handle({n.alertname, node->name, n.firing, "alertmanager", n.summary});
        switch (outcome.kind) {
            case RemediationEngine::Outcome::Kind::Created:  created.push_back(outcome.remediation_id); break;
            case RemediationEngine::Outcome::Kind::Resolved: ++resolved; break;
            case RemediationEngine::Outcome::Kind::Ignored:
                ignored.push_back({{"alert", n.alertname}, {"node", node->name}, {"reason", outcome.reason}});
                break;
        }
    }
    res.set_content(dump(json{{"received", notices.size()}, {"created", created},
                              {"resolved", resolved}, {"ignored", ignored}}),
                    "application/json");
}

// GET /remediations?limit=N
void handle_list_remediations(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    size_t limit = 50;
    if (req.has_param("limit")) {
        try {
            limit = std::clamp<size_t>(std::stoul(req.get_param_value("limit")), 1, RemediationEngine::kMaxHistory);
        } catch (...) {
            return json_error(res, 400, "limit must be a positive integer");
        }
    }
    auto s = ctx.remediation.summary();
    json items = json::array();
    for (const auto& r : ctx.remediation.recent(limit)) items.push_back(to_json(r));
    res.set_content(dump(json{{"summary", to_json(s)}, {"items", items}}), "application/json");

}

// POST /remediations/:id/approve  |  /reject
void handle_decision(AppContext& ctx, const httplib::Request& req, httplib::Response& res, bool approve) {
    const std::string id = req.matches[1];
    std::string reason;
    if (!approve && !req.body.empty()) reason = json::parse(req.body).value("reason", "");

    auto d = approve ? ctx.remediation.approve(id, ctx.auth.actor_id())
                     : ctx.remediation.reject(id, ctx.auth.actor_id(), reason.substr(0, 200));
    switch (d) {
        case RemediationEngine::Decision::NotFound:   return json_error(res, 404, "remediation not found");
        case RemediationEngine::Decision::NotPending: return json_error(res, 409, "remediation is not waiting for approval");
        case RemediationEngine::Decision::Ok:         break;
    }
    res.set_content(dump(to_json(*ctx.remediation.get(id))), "application/json");
}

// GET /runbooks
void handle_list_runbooks(AppContext& ctx, const httplib::Request&, httplib::Response& res) {
    json out = json::array();
    for (const auto& rb : ctx.remediation.runbooks().runbooks) {
        json j = {
            {"name", rb.name}, {"alert", rb.alert}, {"description", rb.description},
            {"mode", to_string(rb.mode)}, {"executor", to_string(rb.executor)},
            {"timeout_seconds", rb.timeout_sec}, {"cooldown_seconds", rb.cooldown_sec},
            {"max_attempts_per_hour", rb.max_attempts_per_hour},
        };
        if (rb.executor == ExecutorKind::Local) j["argv"] = rb.argv;
        else { j["command"] = rb.command; j["ssh_user"] = rb.ssh_user; }
        out.push_back(j);
    }
    res.set_content(dump(json{{"global_max_per_hour", ctx.remediation.runbooks().global_max_per_hour},
                              {"runbooks", out}}, 2),
                    "application/json");
}

// ── Chaos ────────────────────────────────────────────────────────────────────

bool chaos_enabled(AppContext& ctx, httplib::Response& res) {
    if (ctx.chaos) return true;
    json_error(res, 403, "chaos mode is disabled (start the controller with FLEET_CHAOS=1)");
    return false;
}

void send_start_result(httplib::Response& res, const ChaosEngine::StartResult& r) {
    switch (r.status) {
        case ChaosEngine::Status::Started:
            res.status = 202;
            res.set_content(dump(json{{"id", r.id}}), "application/json");
            return;
        case ChaosEngine::Status::Busy:            return json_error(res, 409, r.reason);
        case ChaosEngine::Status::UnknownFault:    return json_error(res, 400, r.reason);
        case ChaosEngine::Status::NotATarget:      return json_error(res, 403, r.reason);
        case ChaosEngine::Status::NodeNotUp:       return json_error(res, 409, r.reason);
        case ChaosEngine::Status::NoHealthyTarget: return json_error(res, 409, r.reason);
    }
}

// GET /chaos: config, what is running, recent experiments, last game day.
void handle_chaos_status(AppContext& ctx, const httplib::Request&, httplib::Response& res) {
    if (!ctx.chaos) {
        res.set_content(dump(json{{"enabled", false}}), "application/json");
        return;
    }
    const ChaosConfig& cfg = ctx.chaos->config();
    json faults = json::array();
    for (const auto& f : cfg.faults) {
        faults.push_back({{"name", f.name}, {"description", f.description},
                          {"hypothesis", to_string(f.hypothesis)},
                          {"duration_seconds", f.duration_sec}, {"within_seconds", f.within_sec}});
    }
    json experiments = json::array();
    for (const auto& e : ctx.chaos->recent(20)) experiments.push_back(to_json(e));
    json gameday = nullptr;
    if (auto g = ctx.chaos->last_gameday()) gameday = to_json(*g);

    res.set_content(dump(json{{"enabled", true},
                              {"targets", cfg.all_targets ? json("*") : json(cfg.targets)},
                              {"faults", faults},
                              {"busy", ctx.chaos->busy()},
                              {"experiments", experiments},
                              {"gameday", gameday}}),
                    "application/json");
}

// POST /chaos/experiments {"fault": "...", "node": "..." (optional)}
void handle_chaos_run(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    if (!chaos_enabled(ctx, res)) return;
    auto body = req.body.empty() ? json::object() : json::parse(req.body);
    const std::string fault = body.value("fault", "");
    const std::string node  = body.value("node", "");
    if (!node.empty() && !is_valid_node_name(node)) return json_error(res, 400, "invalid node name");
    auto r = ctx.chaos->run(fault, node);
    ctx.audit.log_event(ctx.auth.actor_id(), req.remote_addr, "chaos:start", node.empty() ? "auto" : node,
                        r.status == ChaosEngine::Status::Started ? "success" : "refused",
                        "fault=" + fault + (r.id.empty() ? " " + r.reason : " id=" + r.id));
    send_start_result(res, r);
}

// ── GET /events ──────────────────────────────────────────────────────────────
// Server-Sent Events: node, probe, remediation, chaos and command events as
// they happen, in the same JSON shapes as the REST API. Authenticated like
// every other route (X-API-Key), so clients read it with fetch() streaming
// rather than EventSource, which can't send headers. Resumes from
// Last-Event-ID (or ?since=); an "resync" event means events were missed and
// the client should re-fetch its snapshot.
void handle_events(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    if (!ctx.events) return json_error(res, 404, "event stream is not enabled");
    if (!ctx.events->try_subscribe(kMaxEventStreams)) {
        res.set_header("Retry-After", "5");
        return json_error(res, 503, "too many open event streams");
    }

    uint64_t after = ctx.events->last_id();
    std::string resume = req.get_header_value("Last-Event-ID");
    if (resume.empty() && req.has_param("since")) resume = req.get_param_value("since");
    if (!resume.empty()) {
        try {
            size_t idx = 0;
            uint64_t v = std::stoull(resume, &idx);
            if (idx == resume.size()) after = v;
        } catch (...) {
            // Unparseable: start from now.
        }
    }

    res.set_header("Cache-Control", "no-cache");
    res.set_header("X-Accel-Buffering", "no");   // don't let a proxy buffer the stream

    struct Cursor {
        uint64_t after;
        bool     greeted = false;
    };
    auto cursor = std::make_shared<Cursor>(Cursor{after});
    EventBus* bus = ctx.events;
    res.set_chunked_content_provider(
        "text/event-stream",
        [bus, cursor](size_t, httplib::DataSink& sink) {
            std::string out;
            if (!cursor->greeted) {
                cursor->greeted = true;
                out = "retry: 3000\n" +
                      format_sse({0, "hello", dump(json{{"last_id", bus->last_id()}})});
                return sink.write(out.data(), out.size());
            }
            auto batch = bus->wait(cursor->after, kKeepAlive);
            if (batch.closed) {
                sink.done();
                return true;
            }
            if (batch.gap) out += format_sse({0, "resync", "{}"});
            for (const auto& e : batch.events) out += format_sse(e);
            cursor->after = batch.last_id;
            if (out.empty()) out = ": keep-alive\n\n";   // also detects a client that went away
            return sink.write(out.data(), out.size());
        },
        [bus](bool) { bus->unsubscribe(); });
}

// ── GET /ui/config ───────────────────────────────────────────────────────────
// What the dashboard needs to know about its surroundings.
void handle_ui_config(AppContext& ctx, const httplib::Request&, httplib::Response& res) {
    res.set_content(dump(json{{"prometheus_url", ctx.cfg.prometheus_url},
                              {"grafana_url", ctx.cfg.grafana_url},
                              {"health_interval_seconds", ctx.cfg.health_interval_sec},
                              {"chaos_enabled", ctx.chaos != nullptr},
                              {"events", ctx.events != nullptr}}),
                    "application/json");
}

}  // namespace (reopened below)
namespace {
} // namespace

void register_routes(httplib::Server& server, AppContext& ctx) {
    server.set_payload_max_length(kMaxBodyBytes);

    // CORS + security headers on every response, including static files
    server.set_post_routing_handler([&ctx](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", ctx.cfg.cors_origin);
        res.set_header("Vary", "Origin");
        res.set_header("X-Content-Type-Options", "nosniff");
        res.set_header("X-Frame-Options", "DENY");
        res.set_header("Referrer-Policy", "no-referrer");
    });

    server.Post("/register", protect(ctx, [&ctx](auto& req, auto& res) { handle_register(ctx, req, res); }));
    server.Get("/nodes", protect(ctx, [&ctx](auto& req, auto& res) { handle_list_nodes(ctx, req, res); }));
    server.Post("/command", protect(ctx, [&ctx](auto& req, auto& res) { handle_command(ctx, req, res); }));
    server.Delete(R"(/nodes/([^/]+))",
                  protect(ctx, [&ctx](auto& req, auto& res) { handle_delete_node(ctx, req, res); }));
    server.Get("/audit", protect(ctx, [&ctx](auto&, auto& res) {
        res.set_content(ctx.audit.get_entries(50), "application/json");
    }));

    // Self-healing
    server.Post("/alerts/webhook",
                protect(ctx, [&ctx](auto& req, auto& res) { handle_alert_webhook(ctx, req, res); }));
    server.Get("/remediations",
               protect(ctx, [&ctx](auto& req, auto& res) { handle_list_remediations(ctx, req, res); }));
    server.Post(R"(/remediations/([A-Za-z0-9-]+)/approve)",
                protect(ctx, [&ctx](auto& req, auto& res) { handle_decision(ctx, req, res, true); }));
    server.Post(R"(/remediations/([A-Za-z0-9-]+)/reject)",
                protect(ctx, [&ctx](auto& req, auto& res) { handle_decision(ctx, req, res, false); }));
    // Chaos (403 unless the controller runs with FLEET_CHAOS=1)
    server.Get("/chaos", protect(ctx, [&ctx](auto& req, auto& res) { handle_chaos_status(ctx, req, res); }));
    server.Post("/chaos/experiments", protect(ctx, [&ctx](auto& req, auto& res) { handle_chaos_run(ctx, req, res); }));
    server.Post("/chaos/gameday", protect(ctx, [&ctx](auto& req, auto& res) {
        if (!chaos_enabled(ctx, res)) return;
        auto r = ctx.chaos->gameday();
        ctx.audit.log_event(ctx.auth.actor_id(), req.remote_addr, "chaos:gameday", "fleet",
                            r.status == ChaosEngine::Status::Started ? "success" : "refused",
                            r.id.empty() ? r.reason : "id=" + r.id);
        send_start_result(res, r);
    }));
    server.Post("/chaos/abort", protect(ctx, [&ctx](auto& req, auto& res) {
        if (!chaos_enabled(ctx, res)) return;
        const bool aborted = ctx.chaos->abort();
        ctx.audit.log_event(ctx.auth.actor_id(), req.remote_addr, "chaos:abort", "fleet",
                            aborted ? "success" : "nothing running");
        res.set_content(dump(json{{"aborted", aborted}}), "application/json");
    }));

    server.Get("/runbooks",
               protect(ctx, [&ctx](auto& req, auto& res) { handle_list_runbooks(ctx, req, res); }));

    // Live view
    server.Get("/events", protect(ctx, [&ctx](auto& req, auto& res) { handle_events(ctx, req, res); }));
    server.Get("/ui/config", protect(ctx, [&ctx](auto& req, auto& res) { handle_ui_config(ctx, req, res); }));

    // Public: Prometheus scrapes this; counters only, no secrets.
    server.Get("/metrics", [&ctx](const httplib::Request&, httplib::Response& res) {
        res.set_content(ctx.metrics.render(), "text/plain; version=0.0.4; charset=utf-8");
    });

    // Public liveness check.
    server.Get("/health", [&ctx](const httplib::Request&, httplib::Response& res) {
        json resp = {{"status", "ok"},
                     {"service", "fleet-controller"},
                     {"auth", ctx.auth.enabled() ? "enabled" : "disabled"}};
        res.set_content(dump(resp), "application/json");
    });

    // CORS pre-flight
    server.Options(".*", [](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
        res.set_header("Access-Control-Allow-Headers", "Content-Type, X-API-Key, Last-Event-ID");
        res.set_header("Access-Control-Max-Age", "600");
        res.status = 204;
    });
}
