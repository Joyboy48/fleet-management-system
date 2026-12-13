#include "httplib.h"
#include "config.h"
#include "ssh_executor.h"
#include "health_checker.h"
#include "sqlite_db.h"
#include "audit_logger.h"
#include "metrics.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>
#include <thread>
#include <chrono>
#include <filesystem>
#include <csignal>
#include <atomic>
#include <regex>
#include <unistd.h>
#include <nlohmann/json.hpp>

using json = nlohmann::json;
namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Global state: nodes is protected by nodes_mutex
// ---------------------------------------------------------------------------
std::vector<Node> nodes;
std::mutex nodes_mutex;

// Resolved at startup relative to the binary, so there are no hardcoded paths.
std::string targets_file;
std::string nodes_file;
std::string audit_log_file;

static Config g_cfg;
static AuditLogger* g_audit = nullptr;
static MetricsRegistry* g_metrics = nullptr;

static std::atomic<bool> shutdown_requested{false};
static httplib::Server* g_server_ptr = nullptr;

static constexpr size_t kMaxBodyBytes    = 64 * 1024;
static constexpr size_t kMaxCommandBytes = 4096;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Resolve a path relative to the directory this binary lives in.
static std::string resolve_path(const std::string& rel) {
    char exe_buf[4096] = {};
    ssize_t len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (len < 0) return rel;
    fs::path exe_dir = fs::path(std::string(exe_buf, len)).parent_path();
    return (exe_dir / rel).string();
}

// Node names end up in docker commands, so keep them to a safe charset.
static bool is_valid_node_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    static const std::regex pattern("^[a-zA-Z0-9_-]+$");
    return std::regex_match(name, pattern);
}

// Hostname, IPv4 or IPv6 literal. No spaces, no shell metacharacters.
static bool is_valid_host(const std::string& host) {
    if (host.empty() || host.size() > 253) return false;
    static const std::regex pattern("^[A-Za-z0-9.:-]+$");
    return std::regex_match(host, pattern) && host[0] != '-';
}

static bool is_valid_ssh_user(const std::string& user) {
    if (user.empty() || user.size() > 32) return false;
    static const std::regex pattern("^[A-Za-z_][A-Za-z0-9_.-]*$");
    return std::regex_match(user, pattern);
}

static void json_error(httplib::Response& res, int status, const std::string& msg) {
    res.status = status;
    res.set_content(json{{"error", msg}}.dump(), "application/json");
}

// Compare without an early exit, so response time doesn't leak how many
// leading characters of a guessed key were right.
static bool constant_time_equals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

// Identifier for the audit log. Never write the key itself.
static std::string actor_id() {
    if (g_cfg.api_key.empty()) return "anonymous (auth disabled)";
    return "api-key:..." + g_cfg.api_key.substr(g_cfg.api_key.size() - 4);
}

static SshRequest make_ssh_request(const std::string& host, const std::string& user,
                                   const std::string& command, int port,
                                   const std::string& password) {
    SshRequest r;
    r.host                 = host;
    r.user                 = user;
    r.command              = command;
    r.port                 = port;
    r.password             = password;
    r.private_key_path     = g_cfg.ssh_key_path;
    r.known_hosts_path     = g_cfg.ssh_known_hosts;
    r.accept_new_host_keys = (g_cfg.ssh_host_key_policy == "accept-new");
    r.allow_password       = g_cfg.allow_ssh_password;
    r.timeout_sec          = g_cfg.ssh_timeout_sec;
    return r;
}

// ---------------------------------------------------------------------------
// Brute-force protection: at most kMaxAuthFailures bad keys per client IP
// per kAuthWindow. After that, requests get 429 until the window passes.
// ---------------------------------------------------------------------------
static constexpr int  kMaxAuthFailures = 10;
static constexpr auto kAuthWindow      = std::chrono::seconds(60);

struct FailureWindow {
    int count = 0;
    std::chrono::steady_clock::time_point start;
};
static std::unordered_map<std::string, FailureWindow> g_auth_failures;
static std::mutex g_auth_failures_mutex;

static bool is_locked_out(const std::string& ip) {
    std::lock_guard<std::mutex> lock(g_auth_failures_mutex);
    auto it = g_auth_failures.find(ip);
    if (it == g_auth_failures.end()) return false;
    if (std::chrono::steady_clock::now() - it->second.start > kAuthWindow) {
        g_auth_failures.erase(it);
        return false;
    }
    return it->second.count >= kMaxAuthFailures;
}

static void record_auth_failure(const std::string& ip) {
    std::lock_guard<std::mutex> lock(g_auth_failures_mutex);
    auto now = std::chrono::steady_clock::now();
    // Keep the map bounded: drop expired windows when it grows.
    if (g_auth_failures.size() > 10000) {
        for (auto it = g_auth_failures.begin(); it != g_auth_failures.end(); ) {
            it = (now - it->second.start > kAuthWindow) ? g_auth_failures.erase(it) : std::next(it);
        }
    }
    auto& w = g_auth_failures[ip];
    if (w.count == 0 || now - w.start > kAuthWindow) {
        w.count = 0;
        w.start = now;
    }
    ++w.count;
}

// Returns false (and fills the response) if the request isn't authorized.
static bool check_auth(const httplib::Request& req, httplib::Response& res) {
    if (g_cfg.api_key.empty()) return true; // only possible with FLEET_ALLOW_NO_AUTH=1

    if (is_locked_out(req.remote_addr)) {
        res.set_header("Retry-After", "60");
        json_error(res, 429, "Too many failed authentication attempts. Try again later.");
        return false;
    }
    if (!constant_time_equals(req.get_header_value("X-API-Key"), g_cfg.api_key)) {
        record_auth_failure(req.remote_addr);
        if (g_audit) {
            g_audit->log_event("unknown", req.remote_addr, "auth_failed",
                               req.method + " " + req.path, "denied");
        }
        json_error(res, 401, "Unauthorized: invalid or missing X-API-Key");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Prometheus file_sd targets
// ---------------------------------------------------------------------------
static std::mutex targets_mutex; // serialises read-modify-write of targets.json

static bool write_targets_atomically(const json& data) {
    std::string tmp = targets_file + ".tmp";
    {
        std::ofstream out(tmp);
        if (!out.is_open()) {
            std::cerr << "[ERROR] Cannot write targets file: " << targets_file << "\n";
            return false;
        }
        out << data.dump(4);
    }
    std::error_code ec;
    fs::rename(tmp, targets_file, ec);
    if (ec) {
        std::cerr << "[ERROR] Cannot replace targets file: " << ec.message() << "\n";
        return false;
    }
    return true;
}

static json read_targets() {
    std::ifstream in(targets_file);
    if (!in.is_open()) return json::array();
    try {
        json data = json::parse(in);
        return data.is_array() ? data : json::array();
    } catch (...) {
        return json::array();
    }
}

static bool target_matches(const json& entry, const std::string& target) {
    return entry.contains("targets") && entry["targets"].is_array() &&
           !entry["targets"].empty() && entry["targets"][0] == target;
}

static bool add_prometheus_target(const std::string& ip, int port) {
    std::lock_guard<std::mutex> lock(targets_mutex);
    json data = read_targets();
    std::string target = ip + ":" + std::to_string(port);
    for (auto& t : data) {
        if (target_matches(t, target)) return false; // already present
    }
    data.push_back({{"targets", {target}}, {"labels", {{"job", "node_exporter"}}}});
    if (!write_targets_atomically(data)) return false;
    std::cout << "[INFO] Added Prometheus target: " << target << "\n";
    return true;
}

static bool remove_prometheus_target(const std::string& ip, int port) {
    std::lock_guard<std::mutex> lock(targets_mutex);
    json data = read_targets();
    std::string target = ip + ":" + std::to_string(port);
    bool found = false;
    for (auto it = data.begin(); it != data.end(); ) {
        if (target_matches(*it, target)) {
            it = data.erase(it);
            found = true;
        } else {
            ++it;
        }
    }
    if (!found || !write_targets_atomically(data)) return false;
    std::cout << "[INFO] Removed Prometheus target: " << target << "\n";
    return true;
}

// ---------------------------------------------------------------------------
// SIGTERM / SIGINT handler
// ---------------------------------------------------------------------------
static void handle_signal(int /*sig*/) {
    shutdown_requested = true;
    if (g_server_ptr) g_server_ptr->stop();
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main() {
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGINT,  handle_signal);
    std::signal(SIGPIPE, SIG_IGN); // a client hanging up must not kill the server

    std::string cfg_error;
    if (!load_config_from_env(g_cfg, cfg_error)) {
        std::cerr << "[FATAL] " << cfg_error << "\n";
        return 1;
    }
    if (g_cfg.api_key.empty()) {
        std::cout << "[WARN] FLEET_ALLOW_NO_AUTH=1: API authentication is DISABLED. "
                     "Do not use this outside local development.\n";
        if (g_cfg.bind_addr != "127.0.0.1" && g_cfg.bind_addr != "localhost" && g_cfg.bind_addr != "::1") {
            std::cerr << "[FATAL] Refusing to listen on " << g_cfg.bind_addr
                      << " with authentication disabled.\n";
            return 1;
        }
    } else {
        std::cout << "[INFO] API key authentication enabled.\n";
    }
    if (g_cfg.allow_ssh_password) {
        std::cout << "[WARN] FLEET_ALLOW_SSH_PASSWORD=1: SSH password auth is enabled.\n";
    }
    std::cout << "[INFO] SSH host key policy: " << g_cfg.ssh_host_key_policy << "\n";

    // Project structure: controller/ is one level below the project root.
    targets_file   = resolve_path("../monitoring/targets.json");
    nodes_file     = resolve_path("../controller/data/nodes.db");
    audit_log_file = resolve_path("../controller/data/audit.log");

    // Fallback when running from inside controller/
    if (!fs::exists(fs::path(nodes_file).parent_path())) {
        nodes_file     = resolve_path("data/nodes.db");
        audit_log_file = resolve_path("data/audit.log");
    }

    fs::path nodes_dir = fs::path(nodes_file).parent_path();
    if (!nodes_dir.empty()) {
        std::error_code ec;
        fs::create_directories(nodes_dir, ec);
        if (ec) std::cerr << "[WARN] Could not create data directory: " << ec.message() << "\n";
    }

    std::cout << "[INFO] targets_file : " << targets_file << "\n";
    std::cout << "[INFO] nodes_file   : " << nodes_file   << "\n";

    std::string dashboard_dir = resolve_path("../dashboard");
    if (!fs::exists(dashboard_dir)) dashboard_dir = resolve_path("dashboard");
    std::cout << "[INFO] dashboard_dir: " << dashboard_dir << "\n";

    AuditLogger audit_logger(audit_log_file);
    g_audit = &audit_logger;
    std::cout << "[INFO] audit_log    : " << audit_log_file << "\n";

    MetricsRegistry metrics;
    g_metrics = &metrics;

    if (!db_init(nodes_file)) {
        std::cerr << "[FATAL] Failed to initialize SQLite database. Exiting.\n";
        return 1;
    }
    {
        std::lock_guard<std::mutex> lock(nodes_mutex);
        nodes = db_load_nodes();
    }

    std::thread monitor(start_health_monitor, std::ref(nodes), std::ref(nodes_mutex));
    monitor.detach();

    httplib::Server server;
    g_server_ptr = &server;
    server.set_payload_max_length(kMaxBodyBytes);

    // CORS + security headers on every response
    server.set_post_routing_handler([](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", g_cfg.cors_origin);
        res.set_header("Vary", "Origin");
        res.set_header("X-Content-Type-Options", "nosniff");
        res.set_header("X-Frame-Options", "DENY");
        res.set_header("Referrer-Policy", "no-referrer");
    });

    // ------------------------------------------------------------------
    // POST /register: add a node to the registry + Prometheus
    // ------------------------------------------------------------------
    server.Post("/register", [](const httplib::Request& req, httplib::Response& res) {
        if (g_metrics) g_metrics->increment_http_requests();
        if (!check_auth(req, res)) return;
        try {
            auto body = json::parse(req.body);

            std::string name = body.value("name", "");
            std::string ip   = body.value("ip",   "");
            int port         = body.value("port", 0);

            // Optional SSH details for auto-starting the exporter
            std::string ssh_user = body.value("ssh_user", "");
            std::string ssh_pass = body.value("ssh_password", "");
            int ssh_port         = body.value("ssh_port", 22);

            if (!is_valid_node_name(name)) {
                return json_error(res, 400, "name must be alphanumeric/hyphens/underscores, max 64 chars");
            }
            if (!is_valid_host(ip)) {
                return json_error(res, 400, "ip must be a valid hostname or IP address");
            }
            if (port < 1 || port > 65535) {
                return json_error(res, 400, "port must be in range 1-65535");
            }
            if (!ssh_user.empty()) {
                if (!is_valid_ssh_user(ssh_user)) return json_error(res, 400, "invalid ssh_user");
                if (ssh_port < 1 || ssh_port > 65535) return json_error(res, 400, "ssh_port must be in range 1-65535");
                if (!ssh_pass.empty() && !g_cfg.allow_ssh_password) {
                    return json_error(res, 400, "SSH password auth is disabled on this controller; use SSH keys");
                }
            }

            {
                std::lock_guard<std::mutex> lock(nodes_mutex);

                for (auto& n : nodes) {
                    if (n.name == name) return json_error(res, 409, "node already registered");
                }

                // Auto-increment the port if another node already uses it
                bool port_taken = true;
                while (port_taken) {
                    port_taken = false;
                    for (auto& n : nodes) {
                        if (n.port == port) {
                            port_taken = true;
                            if (++port > 65535) return json_error(res, 500, "no available ports");
                            std::cout << "[INFO] Port collision detected, trying port " << port << " instead\n";
                            break;
                        }
                    }
                }

                // db_insert_node can fail because the node is already in the DB
                // but not in memory (desync after a restart): recover in that case.
                Node new_node {name, ip, port, "UNKNOWN", "UNKNOWN"};
                if (!db_insert_node(new_node)) {
                    bool found_in_db = false;
                    for (auto& dn : db_load_nodes()) {
                        if (dn.name == name) {
                            nodes.push_back({dn.name, dn.ip, dn.port, "UNKNOWN", "UNKNOWN"});
                            found_in_db = true;
                            std::cout << "[INFO] Recovered node '" << name << "' from DB into memory\n";
                            break;
                        }
                    }
                    if (!found_in_db) return json_error(res, 500, "database insert failed");
                } else {
                    nodes.push_back(new_node);
                }
            }

            add_prometheus_target(ip, port);
            std::cout << "[INFO] Registered node: " << name << " at " << ip << ":" << port << "\n";

            json resp = {
                {"status", "registered"},
                {"name",   name},
                {"ip",     ip},
                {"port",   port},
                {"ssh_auto_start", !ssh_user.empty()}
            };

            if (!ssh_user.empty()) {
                // name and port are validated above, so they are safe in this command
                std::string docker_cmd =
                    "FINAL_PORT=" + std::to_string(port) + "; "
                    "while ss -tln | grep -q \":$FINAL_PORT \"; do "
                    "  FINAL_PORT=$((FINAL_PORT + 1)); "
                    "done; "
                    "docker run -d --rm --name " + name +
                    " -p $FINAL_PORT:9100 quay.io/prometheus/node-exporter:v1.8.2"
                    " && echo \"Started on port $FINAL_PORT\"";
                SshResult r = run_ssh_command(make_ssh_request(ip, ssh_user, docker_cmd, ssh_port, ssh_pass));
                if (g_metrics) g_metrics->increment_ssh_commands();
                resp["ssh_ok"]          = r.ok;
                resp["ssh_exit_status"] = r.exit_status;
                resp["ssh_output"]      = ssh_result_to_text(r);
            }

            if (g_audit) {
                g_audit->log_event(actor_id(), req.remote_addr, "register", name, "success",
                                   ip + ":" + std::to_string(port));
            }
            res.set_content(resp.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");

        } catch (const std::exception& e) {
            json_error(res, 400, std::string("Bad request: ") + e.what());
        }
    });

    // ------------------------------------------------------------------
    // GET /nodes: all nodes and their health status
    // ------------------------------------------------------------------
    server.Get("/nodes", [](const httplib::Request& req, httplib::Response& res) {
        if (g_metrics) g_metrics->increment_http_requests();
        if (!check_auth(req, res)) return;
        json response = json::array();
        int total = 0, up = 0;
        {
            std::lock_guard<std::mutex> lock(nodes_mutex);
            for (auto& node : nodes) {
                response.push_back({
                    {"name",   node.name},
                    {"ip",     node.ip},
                    {"port",   node.port},
                    {"status", node.status}
                });
                ++total;
                if (node.status == "UP") ++up;
            }
        }
        if (g_metrics) g_metrics->set_nodes(total, up);
        res.set_content(response.dump(4), "application/json");
    });

    // ------------------------------------------------------------------
    // POST /command: run a command over SSH on a REGISTERED node
    //
    // Body: { "node": "node1" }  or  { "host": "<ip of a registered node>" }
    //       plus "user", "command", optional "ssh_port" and "password".
    // Arbitrary hosts are refused, so the controller can't be used to pivot
    // into machines that aren't part of the fleet.
    // ------------------------------------------------------------------
    server.Post("/command", [](const httplib::Request& req, httplib::Response& res) {
        if (g_metrics) g_metrics->increment_http_requests();
        if (!check_auth(req, res)) return;
        try {
            auto body = json::parse(req.body);

            std::string node_name = body.value("node",     "");
            std::string host      = body.value("host",     "");
            std::string user      = body.value("user",     "");
            std::string password  = body.value("password", "");
            std::string command   = body.value("command",  "");
            int ssh_port          = body.value("ssh_port", 22);

            if ((node_name.empty() && host.empty()) || user.empty() || command.empty()) {
                return json_error(res, 400, "node (or host), user, and command are required");
            }
            if (body.contains("private_key_path")) {
                return json_error(res, 400, "private_key_path is no longer accepted; "
                                            "configure FLEET_SSH_KEY on the controller");
            }
            if (!is_valid_ssh_user(user))           return json_error(res, 400, "invalid user");
            if (ssh_port < 1 || ssh_port > 65535)   return json_error(res, 400, "ssh_port must be in range 1-65535");
            if (command.size() > kMaxCommandBytes)  return json_error(res, 400, "command too long (max 4096 bytes)");
            if (!password.empty() && !g_cfg.allow_ssh_password) {
                return json_error(res, 400, "SSH password auth is disabled on this controller; use SSH keys");
            }

            // Resolve the target against the registry
            std::string target_host, target_name;
            {
                std::lock_guard<std::mutex> lock(nodes_mutex);
                for (auto& n : nodes) {
                    if ((!node_name.empty() && n.name == node_name) ||
                        (node_name.empty() && n.ip == host)) {
                        target_host = n.ip;
                        target_name = n.name;
                        break;
                    }
                }
            }
            if (target_host.empty()) {
                if (g_audit) {
                    g_audit->log_event(actor_id(), req.remote_addr, "command",
                                       node_name.empty() ? host : node_name, "denied",
                                       "target is not a registered node: " + command);
                }
                return json_error(res, 403, "target is not a registered fleet node");
            }

            SshResult r = run_ssh_command(make_ssh_request(target_host, user, command, ssh_port, password));
            if (g_metrics) g_metrics->increment_ssh_commands();

            if (g_audit) {
                g_audit->log_event(actor_id(), req.remote_addr, "command",
                                   target_name + " (" + user + "@" + target_host + ")",
                                   r.ok ? "success" : "failure",
                                   r.ok ? command : command + " | error: " + r.error,
                                   r.exit_status);
            }

            json resp = {
                {"node",        target_name},
                {"host",        target_host},
                {"command",     command},
                {"ok",          r.ok},
                {"exit_status", r.exit_status},
                {"stdout",      r.stdout_data},
                {"stderr",      r.stderr_data},
                {"truncated",   r.truncated},
                {"output",      ssh_result_to_text(r)} // combined, for older clients
            };
            if (!r.ok) {
                resp["error"] = r.error;
                res.status = r.timed_out ? 504 : 502;
            }
            res.set_content(resp.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");

        } catch (const std::exception& e) {
            json_error(res, 400, std::string("Bad request: ") + e.what());
        }
    });

    // ------------------------------------------------------------------
    // DELETE /nodes/:name: remove a node from the registry + Prometheus
    // ------------------------------------------------------------------
    server.Delete(R"(/nodes/([^/]+))", [](const httplib::Request& req, httplib::Response& res) {
        if (g_metrics) g_metrics->increment_http_requests();
        if (!check_auth(req, res)) return;
        std::string name = req.matches[1];
        if (!is_valid_node_name(name)) return json_error(res, 400, "invalid node name");

        // Optional SSH details for stopping the exporter container
        std::string ssh_user, ssh_pass;
        int ssh_port = 22;
        if (!req.body.empty()) {
            try {
                auto body = json::parse(req.body);
                ssh_user = body.value("ssh_user", "");
                ssh_pass = body.value("ssh_password", "");
                ssh_port = body.value("ssh_port", 22);
            } catch (...) {
                return json_error(res, 400, "invalid JSON body");
            }
        }
        if (!ssh_user.empty()) {
            if (!is_valid_ssh_user(ssh_user)) return json_error(res, 400, "invalid ssh_user");
            if (ssh_port < 1 || ssh_port > 65535) return json_error(res, 400, "ssh_port must be in range 1-65535");
            if (!ssh_pass.empty() && !g_cfg.allow_ssh_password) {
                return json_error(res, 400, "SSH password auth is disabled on this controller; use SSH keys");
            }
        }

        bool found = false;
        std::string ip;
        int port = 0;
        {
            std::lock_guard<std::mutex> lock(nodes_mutex);
            for (auto it = nodes.begin(); it != nodes.end(); ++it) {
                if (it->name == name) {
                    ip   = it->ip;
                    port = it->port;
                    if (!db_delete_node(name)) return json_error(res, 500, "database delete failed");
                    nodes.erase(it);
                    found = true;
                    break;
                }
            }
        }
        if (!found) return json_error(res, 404, "node not found");

        remove_prometheus_target(ip, port);
        std::cout << "[INFO] Removed node: " << name << " at " << ip << ":" << port << "\n";

        json resp = {
            {"status",      "removed"},
            {"name",        name},
            {"ssh_cleanup", !ssh_user.empty()}
        };
        if (!ssh_user.empty()) {
            // name is validated, so it's safe in this command
            std::string docker_cmd = "docker stop " + name + " && docker rm " + name;
            SshResult r = run_ssh_command(make_ssh_request(ip, ssh_user, docker_cmd, ssh_port, ssh_pass));
            if (g_metrics) g_metrics->increment_ssh_commands();
            resp["ssh_ok"]     = r.ok;
            resp["ssh_output"] = ssh_result_to_text(r);
        }

        if (g_audit) {
            g_audit->log_event(actor_id(), req.remote_addr, "delete", name, "success",
                               ip + ":" + std::to_string(port));
        }
        res.set_content(resp.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
    });

    // ------------------------------------------------------------------
    // GET /metrics: Prometheus text format (unauthenticated so Prometheus
    // can scrape it; contains counters only, no secrets)
    // ------------------------------------------------------------------
    server.Get("/metrics", [](const httplib::Request&, httplib::Response& res) {
        if (!g_metrics) {
            res.status = 503;
            return;
        }
        res.set_content(g_metrics->render(), "text/plain; version=0.0.4; charset=utf-8");
    });

    // ------------------------------------------------------------------
    // GET /audit: last 50 audit log entries
    // ------------------------------------------------------------------
    server.Get("/audit", [](const httplib::Request& req, httplib::Response& res) {
        if (!check_auth(req, res)) return;
        res.set_content(g_audit ? g_audit->get_entries(50) : "[]", "application/json");
    });

    // ------------------------------------------------------------------
    // GET /health: controller liveness (unauthenticated)
    // ------------------------------------------------------------------
    server.Get("/health", [](const httplib::Request&, httplib::Response& res) {
        json resp = {{"status", "ok"}, {"service", "fleet-controller"},
                     {"auth", g_cfg.api_key.empty() ? "disabled" : "enabled"}};
        res.set_content(resp.dump(), "application/json");
    });

    // CORS pre-flight
    server.Options(".*", [](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
        res.set_header("Access-Control-Allow-Headers", "Content-Type, X-API-Key");
        res.set_header("Access-Control-Max-Age", "600");
        res.status = 204;
    });

    // Serve the dashboard/ directory at "/" (after API routes, so they win)
    if (fs::exists(dashboard_dir)) {
        if (!server.set_mount_point("/", dashboard_dir)) {
            std::cerr << "[WARN] Failed to mount dashboard dir: " << dashboard_dir << "\n";
        }
    } else {
        std::cerr << "[WARN] Dashboard directory not found: " << dashboard_dir << "\n";
    }

    std::cout << "[INFO] Fleet Controller listening on http://" << g_cfg.bind_addr << ":" << g_cfg.port << "\n"
              << "[INFO] Endpoints:\n"
              << "        GET    /health        (public)\n"
              << "        GET    /metrics       (public)\n"
              << "        GET    /nodes\n"
              << "        GET    /audit\n"
              << "        POST   /register\n"
              << "        POST   /command\n"
              << "        DELETE /nodes/:name\n";

    if (!server.listen(g_cfg.bind_addr, g_cfg.port)) {
        if (!shutdown_requested) {
            std::cerr << "[FATAL] Could not listen on " << g_cfg.bind_addr << ":" << g_cfg.port << "\n";
            return 1;
        }
    }
    std::cout << "[INFO] Fleet Controller stopped cleanly.\n";
    return 0;
}
