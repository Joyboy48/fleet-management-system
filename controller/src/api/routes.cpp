#include "api/routes.h"

#include "api/auth_guard.h"
#include "app/config.h"
#include "core/node_registry.h"
#include "core/validation.h"
#include "infra/audit_logger.h"
#include "infra/metrics.h"
#include "infra/prometheus_targets.h"
#include "infra/ssh_executor.h"

#include "httplib.h"
#include <nlohmann/json.hpp>

#include <iostream>
#include <string>

using json = nlohmann::json;

namespace {

constexpr size_t kMaxBodyBytes    = 64 * 1024;
constexpr size_t kMaxCommandBytes = 4096;

// Remote output can contain invalid UTF-8; replace it rather than throw.
std::string dump(const json& j, int indent = -1) {
    return j.dump(indent, ' ', false, json::error_handler_t::replace);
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

bool authorize(AppContext& ctx, const httplib::Request& req, httplib::Response& res) {
    switch (ctx.auth.check(req.get_header_value("X-API-Key"), req.remote_addr)) {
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
    res.set_content(dump(resp), "application/json");
}

// ── GET /nodes ─────────────────────────────────────────────────────────────
void handle_list_nodes(AppContext& ctx, const httplib::Request&, httplib::Response& res) {
    json out = json::array();
    for (const auto& n : ctx.registry.snapshot()) {
        out.push_back({{"name", n.name}, {"ip", n.ip}, {"port", n.port}, {"status", to_string(n.status)}});
    }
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
    res.set_content(dump(resp), "application/json");
}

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
        res.set_header("Access-Control-Allow-Headers", "Content-Type, X-API-Key");
        res.set_header("Access-Control-Max-Age", "600");
        res.status = 204;
    });
}
