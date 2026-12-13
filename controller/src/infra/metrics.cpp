#include "infra/metrics.h"
#include <sstream>

void MetricsRegistry::increment_ssh_commands() {
    ssh_commands_.fetch_add(1, std::memory_order_relaxed);
}

void MetricsRegistry::increment_http_requests() {
    http_requests_.fetch_add(1, std::memory_order_relaxed);
}

void MetricsRegistry::set_nodes(int total, int up) {
    nodes_total_.store(total, std::memory_order_relaxed);
    nodes_up_.store(up, std::memory_order_relaxed);
}

std::string MetricsRegistry::render() const {
    std::ostringstream out;

    out << "# HELP fleet_nodes_total Total number of registered nodes\n";
    out << "# TYPE fleet_nodes_total gauge\n";
    out << "fleet_nodes_total " << nodes_total_.load(std::memory_order_relaxed) << "\n\n";

    out << "# HELP fleet_nodes_up Number of nodes currently reporting UP status\n";
    out << "# TYPE fleet_nodes_up gauge\n";
    out << "fleet_nodes_up " << nodes_up_.load(std::memory_order_relaxed) << "\n\n";

    out << "# HELP fleet_ssh_commands_total Total SSH commands executed since startup\n";
    out << "# TYPE fleet_ssh_commands_total counter\n";
    out << "fleet_ssh_commands_total " << ssh_commands_.load(std::memory_order_relaxed) << "\n\n";

    out << "# HELP fleet_http_requests_total Total HTTP requests handled since startup\n";
    out << "# TYPE fleet_http_requests_total counter\n";
    out << "fleet_http_requests_total " << http_requests_.load(std::memory_order_relaxed) << "\n";

    return out.str();
}
