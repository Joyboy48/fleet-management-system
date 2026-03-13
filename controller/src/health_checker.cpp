#include "health_checker.h"
#include "httplib.h"
#include <iostream>
#include <thread>
#include <chrono>
#include <ctime>

// Returns true if the node's /metrics endpoint responds with HTTP 200
static bool check_node(const std::string& ip, int port) {
    httplib::Client cli(ip, port);
    cli.set_connection_timeout(3, 0);  // 3 second timeout — prevent blocking forever
    cli.set_read_timeout(3, 0);

    auto res = cli.Get("/metrics");
    return (res && res->status == 200);
}

// Returns a formatted timestamp string: "[YYYY-MM-DD HH:MM:SS]"
static std::string timestamp() {
    std::time_t now = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof(buf), "[%Y-%m-%d %H:%M:%S]", std::localtime(&now));
    return std::string(buf);
}

void start_health_monitor(std::vector<Node>& nodes, std::mutex& nodes_mutex) {
    while (true) {
        {
            // Perform health checks outside the lock to avoid blocking HTTP handlers
            // We re-acquire the lock only when writing results
            std::vector<std::pair<std::string, bool>> results;
            results.reserve(nodes.size());

            // Read node list snapshot (brief lock)
            std::vector<std::pair<std::string, int>> snapshot;
            {
                std::lock_guard<std::mutex> lock(nodes_mutex);
                for (auto& node : nodes) {
                    snapshot.push_back({node.ip, node.port});
                }
            }

            // Perform HTTP checks WITHOUT holding the lock
            for (auto& [ip, port] : snapshot) {
                results.push_back({ip + ":" + std::to_string(port), check_node(ip, port)});
            }

            // Write statuses back, logging only transitions
            std::lock_guard<std::mutex> lock(nodes_mutex);
            for (size_t i = 0; i < nodes.size() && i < results.size(); ++i) {
                std::string new_status = results[i].second ? "UP" : "DOWN";
                if (new_status != nodes[i].last_status) {
                    std::cout << timestamp()
                              << " [HEALTH] " << nodes[i].name
                              << " -> " << nodes[i].last_status
                              << " -> " << new_status << "\n";
                    nodes[i].last_status = new_status;
                }
                nodes[i].status = new_status;
            }
        }

        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
}
