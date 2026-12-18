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

void MetricsRegistry::record_remediation(const std::string& runbook, const std::string& result) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++remediations_[{runbook, result}];
}

void MetricsRegistry::observe_recovery(double seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    recovery_sum_ += seconds;
    ++recovery_count_;
    recovery_last_ = seconds;
}

void MetricsRegistry::record_chaos(const std::string& fault, const std::string& result) {
    std::lock_guard<std::mutex> lock(mutex_);
    ++chaos_[{fault, result}];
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
    out << "fleet_http_requests_total " << http_requests_.load(std::memory_order_relaxed) << "\n\n";

    std::lock_guard<std::mutex> lock(mutex_);
    // Runbook names and results come from a fixed, validated charset
    // ([A-Za-z0-9_-]), so they need no label escaping.
    out << "# HELP fleet_remediations_total Self-healing remediations by runbook and result\n";
    out << "# TYPE fleet_remediations_total counter\n";
    for (const auto& [key, count] : remediations_) {
        out << "fleet_remediations_total{runbook=\"" << key.first << "\",result=\""
            << key.second << "\"} " << count << "\n";
    }
    out << "\n";

    out << "# HELP fleet_recovery_seconds Time from alert to healthy again, for incidents fixed by self-healing\n";
    out << "# TYPE fleet_recovery_seconds summary\n";
    out << "fleet_recovery_seconds_sum " << recovery_sum_ << "\n";
    out << "fleet_recovery_seconds_count " << recovery_count_ << "\n\n";

    out << "# HELP fleet_last_recovery_seconds Time to recovery of the most recent self-healed incident\n";
    out << "# TYPE fleet_last_recovery_seconds gauge\n";
    out << "fleet_last_recovery_seconds " << recovery_last_ << "\n";

    if (!chaos_.empty()) {
        out << "\n# HELP fleet_chaos_experiments_total Chaos experiments by fault and result\n";
        out << "# TYPE fleet_chaos_experiments_total counter\n";
        for (const auto& [key, count] : chaos_) {
            out << "fleet_chaos_experiments_total{fault=\"" << key.first << "\",result=\""
                << key.second << "\"} " << count << "\n";
        }
    }

    return out.str();
}
