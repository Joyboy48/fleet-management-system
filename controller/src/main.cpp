#include "httplib.h"
#include "ssh_executor.h"
#include "health_checker.h"
#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <mutex>
#include <thread>
#include <filesystem>
#include <nlohmann/json.hpp>

using json = nlohmann::json;
namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Global state — protected by nodes_mutex
// ---------------------------------------------------------------------------
std::vector<Node> nodes;
std::mutex nodes_mutex;

// Path to the Prometheus targets file — resolved at startup relative to the
// project root so there are no more hardcoded /home/joyboy/... paths.
std::string targets_file;
std::string nodes_file;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Resolve a path relative to the directory this binary lives in.
static std::string resolve_path(const std::string& rel) {
    // argv[0] is stored before main() processes it; use /proc/self/exe instead.
    char exe_buf[4096] = {};
    ssize_t len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (len < 0) return rel;
    fs::path exe_dir = fs::path(std::string(exe_buf, len)).parent_path();
    return (exe_dir / rel).string();
}

// Load nodes from the JSON file on disk into the global vector.
static void load_nodes_from_file() {
    std::ifstream f(nodes_file);
    if (!f.is_open()) {
        std::cerr << "[WARN] Cannot open nodes file: " << nodes_file
                  << " — using empty node list\n";
        return;
    }
    try {
        json data = json::parse(f);
        std::lock_guard<std::mutex> lock(nodes_mutex);
        nodes.clear();
        for (auto& n : data) {
            nodes.push_back({
                n.value("name", ""),
                n.value("ip", ""),
                n.value("port", 0),
                "UNKNOWN",
                "UNKNOWN"
            });
        }
        std::cout << "[INFO] Loaded " << nodes.size()
                  << " node(s) from " << nodes_file << "\n";
    } catch (const std::exception& e) {
        std::cerr << "[ERROR] Failed to parse " << nodes_file << ": " << e.what() << "\n";
    }
}

// Persist the current nodes vector back to nodes.json.
static void save_nodes_to_file() {
    json data = json::array();
    for (auto& node : nodes) {
        data.push_back({
            {"name", node.name},
            {"ip",   node.ip},
            {"port", node.port}
        });
    }
    std::ofstream f(nodes_file);
    if (f.is_open()) f << data.dump(4);
}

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

    std::ofstream out(targets_file);
    if (!out.is_open()) {
        std::cerr << "[ERROR] Cannot write targets file: " << targets_file << "\n";
        return false;
    }
    out << data.dump(4);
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
        std::ofstream out(targets_file);
        if (out.is_open()) {
            out << data.dump(4);
            std::cout << "[INFO] Removed Prometheus target: " << target << "\n";
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------
int main() {
    // Resolve paths relative to this binary (located in controller/)
    // Project structure: controller/ is one level below project root.
    targets_file = resolve_path("../monitoring/targets.json");
    nodes_file   = resolve_path("../controller/data/nodes.json");

    // Fallback: if the binary is run from controller/ directly
    if (!fs::exists(nodes_file)) {
        nodes_file = resolve_path("data/nodes.json");
    }

    std::cout << "[INFO] targets_file : " << targets_file << "\n";
    std::cout << "[INFO] nodes_file   : " << nodes_file   << "\n";

    // Resolve dashboard directory for static serving
    std::string dashboard_dir = resolve_path("../dashboard");
    if (!fs::exists(dashboard_dir)) {
        dashboard_dir = resolve_path("dashboard");
    }
    std::cout << "[INFO] dashboard_dir: " << dashboard_dir << "\n";

    // Load initial node list from file
    load_nodes_from_file();

    // Start background health monitor thread
    std::thread monitor(start_health_monitor, std::ref(nodes), std::ref(nodes_mutex));
    monitor.detach();

    httplib::Server server;

    // ------------------------------------------------------------------
    // POST /register — add a new node to the registry + Prometheus
    // ------------------------------------------------------------------
    server.Post("/register", [](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        try {
            auto body = json::parse(req.body);

            std::string name = body.value("name", "");
            std::string ip   = body.value("ip", "");
            int port         = body.value("port", 0);
            
            // Optional SSH credentials for auto-starting the exporter
            std::string ssh_user = body.value("ssh_user", "");
            std::string ssh_pass = body.value("ssh_password", "");
            int ssh_port         = body.value("ssh_port", 22);

            if (name.empty() || ip.empty() || port == 0) {
                res.status = 400;
                res.set_content(R"({"error":"name, ip, and port are required"})",
                                "application/json");
                return;
            }

            // Check duplicates and secure an available port
            {
                std::lock_guard<std::mutex> lock(nodes_mutex);
                
                // First check if node name already exists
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
                            port++; // Try the next port
                            std::cout << "[INFO] Port collision detected, trying port " << port << " instead\n";
                            break;
                        }
                    }
                }
                
                // Add to in-memory registry with the guaranteed unique port
                nodes.push_back({name, ip, port, "UNKNOWN", "UNKNOWN"});
            }

            // Persist to nodes.json
            {
                std::lock_guard<std::mutex> lock(nodes_mutex);
                save_nodes_to_file();
            }

            // Update Prometheus targets.json
            add_prometheus_target(ip, port);

            std::cout << "[INFO] Registered node: " << name
                      << " at " << ip << ":" << port << "\n";

            std::string ssh_output = "";
            if (!ssh_user.empty()) {
                std::cout << "[INFO] Auto-starting Exporter via SSH on " << ip << "...\n";
                // Node Exporter Docker command
                std::string docker_cmd = "FINAL_PORT=" + std::to_string(port) + "; "
                                         "while ss -tln | grep -q \":$FINAL_PORT \"; do "
                                         "  FINAL_PORT=$((FINAL_PORT + 1)); "
                                         "done; "
                                         "docker run -d --rm --name " + name + 
                                         " -p $FINAL_PORT:9100 quay.io/prometheus/node-exporter:v1.8.2 && echo \"Started on port $FINAL_PORT\"";
                try {
                    ssh_output = run_ssh_command(ip, ssh_user, ssh_pass, docker_cmd, ssh_port);
                    std::cout << "[SSH] " << ssh_output << "\n";
                } catch (const std::exception& e) {
                    ssh_output = std::string("SSH Error: ") + e.what();
                    std::cerr << "[ERROR] Auto-start failed: " << ssh_output << "\n";
                }
            }

            json resp = {
                {"status", "registered"}, 
                {"name", name},
                {"ip", ip}, 
                {"port", port},
                {"ssh_auto_start", !ssh_user.empty()},
                {"ssh_output", ssh_output}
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
    server.Get("/nodes", [](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        json response = json::array();
        {
            std::lock_guard<std::mutex> lock(nodes_mutex);
            for (auto& node : nodes) {
                response.push_back({
                    {"name",   node.name},
                    {"ip",     node.ip},
                    {"port",   node.port},
                    {"status", node.status}
                });
            }
        }
        res.set_content(response.dump(4), "application/json");
    });

    // ------------------------------------------------------------------
    // POST /command — execute a remote SSH command on a node
    // ------------------------------------------------------------------
    server.Post("/command", [](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        try {
            auto body = json::parse(req.body);

            std::string host    = body.value("host",     "");
            std::string user    = body.value("user",     "");
            std::string password= body.value("password", "");
            std::string command = body.value("command",  "");
            int ssh_port        = body.value("ssh_port", 22);

            if (host.empty() || user.empty() || command.empty()) {
                res.status = 400;
                res.set_content(R"({"error":"host, user, and command are required"})",
                                "application/json");
                return;
            }

            std::string output = run_ssh_command(host, user, password, command, ssh_port);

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
    // ------------------------------------------------------------------
    server.Delete(R"(/nodes/(.*))", [](const httplib::Request& req, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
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
                // Ignore parsing errors, SSH clean is optional
            }
        }

        bool found = false;
        std::string ip;
        int port = 0;

        // Remove from in-memory registry
        {
            std::lock_guard<std::mutex> lock(nodes_mutex);
            for (auto it = nodes.begin(); it != nodes.end(); ++it) {
                if (it->name == name) {
                    ip = it->ip;
                    port = it->port;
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

        // Persist the removal to nodes.json
        {
            std::lock_guard<std::mutex> lock(nodes_mutex);
            save_nodes_to_file();
        }

        // Update Prometheus targets.json so Grafana drops the metrics
        remove_prometheus_target(ip, port);

        std::cout << "[INFO] Removed node: " << name << " at " << ip << ":" << port << "\n";
        
        std::string ssh_output = "";
        if (!ssh_user.empty()) {
            std::cout << "[INFO] Auto-stopping Exporter container via SSH on " << ip << "...\n";
            std::string docker_cmd = "docker stop " + name + " && docker rm " + name;
            try {
                ssh_output = run_ssh_command(ip, ssh_user, ssh_pass, docker_cmd, ssh_port);
                std::cout << "[SSH] " << ssh_output << "\n";
            } catch (const std::exception& e) {
                ssh_output = std::string("SSH Error: ") + e.what();
                std::cerr << "[ERROR] Auto-stop failed: " << ssh_output << "\n";
            }
        }

        json resp = {
            {"status", "removed"},
            {"name", name},
            {"ssh_cleanup", !ssh_user.empty()},
            {"ssh_output", ssh_output}
        };
        res.set_content(resp.dump(), "application/json");
    });

    // ------------------------------------------------------------------
    // GET /health — controller self-check
    // ------------------------------------------------------------------
    server.Get("/health", [](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        json resp = {{"status", "ok"}, {"service", "fleet-controller"}};
        res.set_content(resp.dump(), "application/json");
    });

    // OPTIONS pre-flight for CORS (needed by the web dashboard)
    server.Options(".*", [](const httplib::Request&, httplib::Response& res) {
        res.set_header("Access-Control-Allow-Origin", "*");
        res.set_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS");
        res.set_header("Access-Control-Allow-Headers", "Content-Type");
        res.status = 204;
    });

    std::cout << "[INFO] Fleet Controller running on http://0.0.0.0:8000\n";
    std::cout << "[INFO] Endpoints:\n"
              << "        GET  /           (Web Dashboard)\n"
              << "        GET  /health\n"
              << "        GET  /nodes\n"
              << "        POST /register\n"
              << "        POST /command\n";

    // Serve the dashboard/ directory as static files at "/"
    // This means http://localhost:8000/ → dashboard/index.html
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
    return 0;
}
