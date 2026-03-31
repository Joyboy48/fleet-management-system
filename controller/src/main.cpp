#include "httplib.h"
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
#include <mutex>
#include <thread>
#include <filesystem>
#include <csignal>
#include <atomic>
#include <regex>
#include <nlohmann/json.hpp>

using json = nlohmann::json;
namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Global state — protected by nodes_mutex
// ---------------------------------------------------------------------------
std::vector<Node> nodes;
std::mutex nodes_mutex;

// Path to the Prometheus targets file — resolved at startup relative to the
// project root so there are no hardcoded /home/joyboy/... paths.
std::string targets_file;
std::string nodes_file;
std::string audit_log_file;

// Global audit logger (initialized in main after path resolution)
static AuditLogger* g_audit = nullptr;

// Global metrics registry
static MetricsRegistry* g_metrics = nullptr;

// Simple shared-secret API key — set via environment variable FLEET_API_KEY.
// If unset, auth is disabled (local dev convenience).
static std::string api_key;

// Graceful shutdown flag
static std::atomic<bool> shutdown_requested{false};
static httplib::Server* g_server_ptr = nullptr;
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

// Validate a node name: only alphanumerics, hyphens, underscores allowed.
// This prevents shell injection when the name is used in docker commands.
static bool is_valid_node_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    static const std::regex pattern("^[a-zA-Z0-9_-]+$");
    return std::regex_match(name, pattern);
}

// SQLite integration replaced load_nodes_from_file() and save_nodes_to_file_locked()

// Add a target to Prometheus targets.json (deduplicates by ip:port).
static bool add_prometheus_target(const std::string& ip, int port) {
    std::ifstream in(targets_file);
    if (!in.is_open()) {
        std::cerr << "[ERROR] Cannot open targets file: " << targets_file << "\n";
        return false;
    }

    json data;
    try {
        data = json::parse(in);
    } catch (...) {
        data = json::array();
    }
    in.close();

    std::string target = ip + ":" + std::to_string(port);

    for (auto& t : data) {
        if (!t["targets"].empty() && t["targets"][0] == target) {
            std::cout << "[INFO] Target already in Prometheus: " << target << "\n";
            return false; // duplicate
        }
    }

    json new_target;
    new_target["targets"] = {target};
    new_target["labels"]  = {{"job", "node_exporter"}};
    data.push_back(new_target);

    std::string tmp = targets_file + ".tmp";
    {
        std::ofstream out(tmp);
        if (!out.is_open()) {
            std::cerr << "[ERROR] Cannot write targets file: " << targets_file << "\n";
            return false;
        }
        out << data.dump(4);
    }
    fs::rename(tmp, targets_file);
    std::cout << "[INFO] Added Prometheus target: " << target << "\n";
    return true;
}

// Remove a target from Prometheus targets.json.
static bool remove_prometheus_target(const std::string& ip, int port) {
    std::ifstream in(targets_file);
    if (!in.is_open()) return false;

    json data;
    try {
        data = json::parse(in);
    } catch (...) {
        return false;
    }
    in.close();

    std::string target = ip + ":" + std::to_string(port);
    bool found = false;

    for (auto it = data.begin(); it != data.end(); ) {
        if (!(*it)["targets"].empty() && (*it)["targets"][0] == target) {
            it = data.erase(it);
            found = true;
        } else {
            ++it;
        }
    }

    if (found) {
        std::string tmp = targets_file + ".tmp";
        std::ofstream out(tmp);
        if (out.is_open()) {
            out << data.dump(4);
            out.close();
            fs::rename(tmp, targets_file);
            std::cout << "[INFO] Removed Prometheus target: " << target << "\n";
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Auth middleware helper — returns false and sets 401 if key mismatch
// ---------------------------------------------------------------------------
static bool check_auth(const httplib::Request& req, httplib::Response& res) {
    if (api_key.empty()) return true; // auth disabled
    auto key = req.get_header_value("X-API-Key");
    if (key != api_key) {
        res.status = 401;
        res.set_content(R"({"error":"Unauthorized — invalid or missing X-API-Key"})",
                        "application/json");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// SIGTERM / SIGINT handler
// ---------------------------------------------------------------------------
static void handle_signal(int /*sig*/) {
    shutdown_requested = true;
    if (g_server_ptr) {
        g_server_ptr->stop();
    }
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main() {
    // Install signal handlers for graceful shutdown
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGINT,  handle_signal);

    // Optional API key from environment
    const char* env_key = std::getenv("FLEET_API_KEY");
    if (env_key && env_key[0] != '\0') {
        api_key = env_key;
        std::cout << "[INFO] API key authentication enabled.\n";
    } else {
        std::cout << "[WARN] FLEET_API_KEY not set — API authentication disabled.\n";
    }

    // Resolve paths relative to this binary (located in controller/)
    // Project structure: controller/ is one level below project root.
    targets_file   = resolve_path("../monitoring/targets.json");
    nodes_file     = resolve_path("../controller/data/nodes.db");
    audit_log_file = resolve_path("../controller/data/audit.log");

    // Fallback: if the parent directory does not exist, we are likely running locally in controller/
    if (!fs::exists(fs::path(nodes_file).parent_path())) {
        nodes_file     = resolve_path("data/nodes.db");
        audit_log_file = resolve_path("data/audit.log");
    }

    // Ensure the parent directory for nodes.json exists (first-run safety)
    fs::path nodes_dir = fs::path(nodes_file).parent_path();
    if (!nodes_dir.empty()) {
        std::error_code ec;
        fs::create_directories(nodes_dir, ec);
        if (ec) {
            std::cerr << "[WARN] Could not create nodes directory: " << ec.message() << "\n";
        }
    }

    std::cout << "[INFO] targets_file : " << targets_file << "\n";
    std::cout << "[INFO] nodes_file   : " << nodes_file   << "\n";

    // Resolve dashboard directory for static serving
    std::string dashboard_dir = resolve_path("../dashboard");
    if (!fs::exists(dashboard_dir)) {
        dashboard_dir = resolve_path("dashboard");
    }
    std::cout << "[INFO] dashboard_dir: " << dashboard_dir << "\n";

    // Initialize Audit Logger
    AuditLogger audit_logger(audit_log_file);
    g_audit = &audit_logger;
    std::cout << "[INFO] audit_log    : " << audit_log_file << "\n";

    // Initialize Metrics Registry
    MetricsRegistry metrics;
    g_metrics = &metrics;

    // Initialize SQLite DB and load nodes
    if (!db_init(nodes_file)) {
        std::cerr << "[FATAL] Failed to initialize SQLite database. Exiting.\n";
        return 1;
    }
    {
        std::lock_guard<std::mutex> lock(nodes_mutex);
        nodes = db_load_nodes();
    }

    // Start background health monitor thread
    std::thread monitor(start_health_monitor, std::ref(nodes), std::ref(nodes_mutex));
    monitor.detach();

    httplib::Server server;
    g_server_ptr = &server;

    // ------------------------------------------------------------------
    // POST /register — add a new node to the registry + Prometheus
    // ------------------------------------------------------------------
    server.Post("/register", [](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "http://localhost:8000");
        if (!check_auth(req, res)) return;
        if (g_metrics) g_metrics->increment_http_requests();
        try {
            auto body = json::parse(req.body);

            std::string name = body.value("name", "");
            std::string ip   = body.value("ip",   "");
            int port         = body.value("port", 0);

            // Optional SSH credentials for auto-starting the exporter
            std::string ssh_user = body.value("ssh_user", "");
            std::string ssh_pass = body.value("ssh_password", "");
            int ssh_port         = body.value("ssh_port", 22);

            // Validate name — must be alphanumeric/hyphens/underscores only
            if (!is_valid_node_name(name)) {
                res.status = 400;
                res.set_content(R"({"error":"name must be alphanumeric/hyphens/underscores, max 64 chars"})",
                                "application/json");
                return;
            }

            if (ip.empty() || port == 0) {
                res.status = 400;
                res.set_content(R"({"error":"name, ip, and port are required"})",
                                "application/json");
                return;
            }

            // Validate port range
            if (port < 1 || port > 65535) {
                res.status = 400;
                res.set_content(R"({"error":"port must be in range 1-65535"})",
                                "application/json");
                return;
            }

            // Check duplicates and secure an available port
            {
                std::lock_guard<std::mutex> lock(nodes_mutex);

                // Check if node name already exists
                for (auto& n : nodes) {
                    if (n.name == name) {
                        res.status = 409;
                        res.set_content(R"({"error":"node already registered"})",
                                        "application/json");
                        return;
                    }
                }

                // Auto-increment port if it's already in use by another node
                bool port_taken = true;
                while (port_taken) {
                    port_taken = false;
                    for (auto& n : nodes) {
                        if (n.port == port) {
                            port_taken = true;
                            port++;
                            if (port > 65535) {
                                res.status = 500;
                                res.set_content(R"({"error":"no available ports"})",
                                                "application/json");
                                return;
                            }
                            std::cout << "[INFO] Port collision detected, trying port " << port << " instead\n";
                            break;
                        }
                    }
                }

                // Persist to DB first, then add to in-memory registry.
                // db_insert_node may return false for two reasons:
                //   1. UNIQUE constraint — node already in DB but NOT in memory
                //      (e.g. controller restarted after a registration in a previous
                //       session). Recovery: load from DB into memory.
                //   2. A real DB error — return 500.
                Node new_node {name, ip, port, "UNKNOWN", "UNKNOWN"};
                if (!db_insert_node(new_node)) {
                    // Check if it's already in the DB (constraint violation / desync)
                    auto db_nodes = db_load_nodes();
                    bool found_in_db = false;
                    for (auto& dn : db_nodes) {
                        if (dn.name == name) {
                            // Recover: add to in-memory list so future calls work
                            nodes.push_back({dn.name, dn.ip, dn.port, "UNKNOWN", "UNKNOWN"});
                            found_in_db = true;
                            std::cout << "[INFO] Recovered node '" << name
                                      << "' from DB into memory (desync fix)\n";
                            break;
                        }
                    }
                    if (!found_in_db) {
                        res.status = 500;
                        res.set_content(R"({"error":"database insert failed"})", "application/json");
                        return;
                    }
                } else {
                    nodes.push_back(new_node);
                }
            }

            // Update Prometheus targets.json (outside lock — file I/O only)
            add_prometheus_target(ip, port);

            std::cout << "[INFO] Registered node: " << name
                      << " at " << ip << ":" << port << "\n";

            std::string ssh_output = "";
            if (!ssh_user.empty()) {
                std::cout << "[INFO] Auto-starting Exporter via SSH on " << ip << "...\n";
                // Node Exporter Docker command — port is already validated numeric
                std::string docker_cmd =
                    "FINAL_PORT=" + std::to_string(port) + "; "
                    "while ss -tln | grep -q \":$FINAL_PORT \"; do "
                    "  FINAL_PORT=$((FINAL_PORT + 1)); "
                    "done; "
                    "docker run -d --rm --name " + name +
                    " -p $FINAL_PORT:9100 quay.io/prometheus/node-exporter:v1.8.2"
                    " && echo \"Started on port $FINAL_PORT\"";
                try {
                    ssh_output = run_ssh_command(ip, ssh_user, ssh_pass, docker_cmd, ssh_port);
                    std::cout << "[SSH] Output received (" << ssh_output.size() << " bytes)\n";
                } catch (const std::exception& e) {
                    ssh_output = std::string("SSH Error: ") + e.what();
                    std::cerr << "[ERROR] Auto-start failed: " << e.what() << "\n";
                }
            }

            json resp = {
                {"status", "registered"},
                {"name",   name},
                {"ip",     ip},
                {"port",   port},
                {"ssh_auto_start", !ssh_user.empty()},
                {"ssh_output",     ssh_output}
            };
            res.set_content(resp.dump(), "application/json");

        } catch (const std::exception& e) {
            res.status = 400;
            json err = {{"error", std::string("Bad request: ") + e.what()}};
            res.set_content(err.dump(), "application/json");
        }
    });

    // ------------------------------------------------------------------
    // GET /nodes — return all nodes and their health status
    // ------------------------------------------------------------------
    server.Get("/nodes", [](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "http://localhost:8000");
        if (!check_auth(req, res)) return;
        if (g_metrics) g_metrics->increment_http_requests();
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
    // POST /command — execute a remote SSH command on a node
    // ------------------------------------------------------------------
    server.Post("/command", [](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "http://localhost:8000");
        if (!check_auth(req, res)) return;
        if (g_metrics) g_metrics->increment_http_requests();
        try {
            auto body = json::parse(req.body);

            std::string host    = body.value("host",     "");
            std::string user    = body.value("user",     "");
            std::string password= body.value("password", "");
            std::string command = body.value("command",  "");
            int ssh_port        = body.value("ssh_port", 22);

            std::string key_path = body.value("private_key_path", "");

            if (host.empty() || user.empty() || command.empty()) {
                res.status = 400;
                res.set_content(R"({"error":"host, user, and command are required"})",
                                "application/json");
                return;
            }

            std::string output = run_ssh_command(host, user, password, command, ssh_port, key_path);

            if (g_metrics) g_metrics->increment_ssh_commands();

            // Audit log
            if (g_audit) {
                auto caller = req.get_header_value("X-API-Key");
                g_audit->log_command(caller.empty() ? "anonymous" : caller, host, command, output);
            }

            json resp = {{"host", host}, {"command", command}, {"output", output}};
            res.set_content(resp.dump(), "application/json");

        } catch (const std::exception& e) {
            res.status = 400;
            json err = {{"error", std::string("Bad request: ") + e.what()}};
            res.set_content(err.dump(), "application/json");
        }
    });

    // ------------------------------------------------------------------
    // DELETE /nodes/:name — remove a node from the registry + Prometheus
    // Uses ([^/]+) instead of (.*) to prevent multi-segment name matching
    // ------------------------------------------------------------------
    server.Delete(R"(/nodes/([^/]+))", [](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "http://localhost:8000");
        if (!check_auth(req, res)) return;
        if (g_metrics) g_metrics->increment_http_requests();
        std::string name = req.matches[1];

        if (name.empty()) {
            res.status = 400;
            res.set_content(R"({"error":"node name is required"})", "application/json");
            return;
        }

        // Optional SSH parameters for auto-cleaning the Docker container
        std::string ssh_user = "";
        std::string ssh_pass = "";
        int ssh_port = 22;

        if (!req.body.empty()) {
            try {
                auto body = json::parse(req.body);
                ssh_user = body.value("ssh_user", "");
                ssh_pass = body.value("ssh_password", "");
                ssh_port = body.value("ssh_port", 22);
            } catch (...) {
                // Ignore parsing errors — SSH cleanup is optional
            }
        }

        bool found = false;
        std::string ip;
        int port = 0;

        // Remove from in-memory registry and persist (single lock)
        {
            std::lock_guard<std::mutex> lock(nodes_mutex);
            for (auto it = nodes.begin(); it != nodes.end(); ++it) {
                if (it->name == name) {
                    ip   = it->ip;
                    port = it->port;
                    if (!db_delete_node(name)) {
                        res.status = 500;
                        res.set_content(R"({"error":"database delete failed"})", "application/json");
                        return;
                    }
                    nodes.erase(it);
                    found = true;
                    break;
                }
            }
        }

        if (!found) {
            res.status = 404;
            res.set_content(R"({"error":"node not found"})", "application/json");
            return;
        }

        // Update Prometheus targets.json
        remove_prometheus_target(ip, port);

        std::cout << "[INFO] Removed node: " << name << " at " << ip << ":" << port << "\n";

        std::string ssh_output = "";
        if (!ssh_user.empty()) {
            std::cout << "[INFO] Auto-stopping Exporter container via SSH on " << ip << "...\n";
            // name is validated at registration — safe to use in docker command
            std::string docker_cmd = "docker stop " + name + " && docker rm " + name;
            try {
                ssh_output = run_ssh_command(ip, ssh_user, ssh_pass, docker_cmd, ssh_port);
                std::cout << "[SSH] Container stop output received (" << ssh_output.size() << " bytes)\n";
            } catch (const std::exception& e) {
                ssh_output = std::string("SSH Error: ") + e.what();
                std::cerr << "[ERROR] Auto-stop failed: " << e.what() << "\n";
            }
        }

        json resp = {
            {"status", "removed"},
            {"name",   name},
            {"ssh_cleanup", !ssh_user.empty()},
            {"ssh_output",  ssh_output}
        };
        res.set_content(resp.dump(), "application/json");
    });

    // ------------------------------------------------------------------
    // GET /metrics — Prometheus text format for controller self-monitoring
    // ------------------------------------------------------------------
    server.Get("/metrics", [](const httplib::Request&, httplib::Response& res) {
        if (!g_metrics) {
            res.status = 503;
            return;
        }
        res.set_content(g_metrics->render(), "text/plain; version=0.0.4; charset=utf-8");
    });

    // ------------------------------------------------------------------
    // GET /audit — return last 50 audit log entries
    // ------------------------------------------------------------------
    server.Get("/audit", [](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "http://localhost:8000");
        if (!check_auth(req, res)) return;
        if (!g_audit) {
            res.set_content("[]", "application/json");
            return;
        }
        res.set_content(g_audit->get_entries(50), "application/json");
    });

    // ------------------------------------------------------------------
    // GET /health — controller self-check
    // ------------------------------------------------------------------
    server.Get("/health", [](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "http://localhost:8000");
        json resp = {{"status", "ok"}, {"service", "fleet-controller"}};
        res.set_content(resp.dump(), "application/json");
    });

    // OPTIONS pre-flight for CORS (needed by the web dashboard)
    server.Options(".*", [](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "http://localhost:8000");
        res.set_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
        res.set_header("Access-Control-Allow-Headers", "Content-Type, X-API-Key");
        res.status = 204;
    });

    std::cout << "[INFO] Fleet Controller running on http://0.0.0.0:8000\n";
    std::cout << "[INFO] Endpoints:\n"
              << "        GET    /health\n"
              << "        GET    /nodes\n"
              << "        GET    /metrics\n"
              << "        GET    /audit\n"
              << "        POST   /register\n"
              << "        POST   /command\n"
              << "        DELETE /nodes/:name\n";

    // Serve the dashboard/ directory as static files at "/"
    // Must be registered AFTER all API routes so API takes priority.
    if (fs::exists(dashboard_dir)) {
        if (!server.set_mount_point("/", dashboard_dir)) {
            std::cerr << "[WARN] Failed to mount dashboard dir: " << dashboard_dir << "\n";
        } else {
            std::cout << "[INFO] Web Dashboard → http://localhost:8000/\n";
        }
    } else {
        std::cerr << "[WARN] Dashboard directory not found: " << dashboard_dir << "\n";
    }

    server.listen("0.0.0.0", 8000);
    std::cout << "[INFO] Fleet Controller stopped cleanly.\n";
    return 0;
}
