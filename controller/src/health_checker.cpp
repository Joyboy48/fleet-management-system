#include "health_checker.h"
#include "httplib.h"
#include <iostream>
#include <thread>
#include <chrono>
#include <ctime>
#include <map>

// Returns true if the node's /metrics endpoint responds with HTTP 200
static bool check_node(const std::string& ip, int port) {
    httplib::Client cli(ip, port);
    cli.set_connection_timeout(3, 0);  // 3-second timeout — prevent blocking forever
    cli.set_read_timeout(3, 0);

    auto res = cli.Get("/metrics");
    return (res && res->status == 200);
}

// Returns a formatted timestamp string: "[YYYY-MM-DD HH:MM:SS]"
// Uses localtime_r (POSIX) which is thread-safe, unlike std::localtime.
static std::string timestamp() {
    std::time_t now = std::time(nullptr);
    struct tm tm_buf{};
    localtime_r(&now, &tm_buf);   // thread-safe variant
    char buf[32];
    std::strftime(buf, sizeof(buf), "[%Y-%m-%d %H:%M:%S]", &tm_buf);
    return std::string(buf);
}

void start_health_monitor(std::vector<Node>& nodes, std::mutex& nodes_mutex) {
    while (true) {
        // Snapshot keyed by "ip:port" so status write-back stays correct even
        // if nodes are added/removed during the HTTP check phase.
        std::map<std::string, std::string> snapshot; // key → name

        {
            std::lock_guard<std::mutex> lock(nodes_mutex);
            for (auto& node : nodes) {
                std::string key = node.ip + ":" + std::to_string(node.port);
                snapshot[key] = node.name;
            }
        }

        // Perform HTTP checks WITHOUT holding the lock
        std::map<std::string, bool> results;
        for (auto& [key, name] : snapshot) {
            // Parse ip and port back from the key
            auto sep = key.rfind(':');
            std::string ip   = key.substr(0, sep);
            int         port = std::stoi(key.substr(sep + 1));
            results[key] = check_node(ip, port);
        }

        // Write statuses back, keyed by "ip:port" — safe even if nodes list changed
        {
            std::lock_guard<std::mutex> lock(nodes_mutex);
            for (auto& node : nodes) {
                std::string key = node.ip + ":" + std::to_string(node.port);
                auto it = results.find(key);
                if (it == results.end()) continue; // node was added after snapshot

                std::string new_status = it->second ? "UP" : "DOWN";
                if (new_status != node.last_status) {
                    std::cout << timestamp()
                              << " [HEALTH] " << node.name
                              << " → " << node.last_status
                              << " → " << new_status << "\n";
                    node.last_status = new_status;
                }
                node.status = new_status;
            }
        }

        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
}
