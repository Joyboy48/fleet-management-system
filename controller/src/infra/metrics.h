#ifndef METRICS_H
#define METRICS_H

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>

// Controller self-metrics in Prometheus text format. Thread-safe.
class MetricsRegistry {
public:
    MetricsRegistry() = default;

    void increment_ssh_commands();
    void increment_http_requests();
    void set_nodes(int total, int up);

    // Self-healing
    void record_remediation(const std::string& runbook, const std::string& result);
    void observe_recovery(double seconds);   // alert first seen -> healthy again

    // Chaos
    void record_chaos(const std::string& fault, const std::string& result);

    std::string render() const;

private:
    std::atomic<uint64_t> ssh_commands_{0};
    std::atomic<uint64_t> http_requests_{0};
    std::atomic<int>      nodes_total_{0};
    std::atomic<int>      nodes_up_{0};

    mutable std::mutex mutex_;
    std::map<std::pair<std::string, std::string>, uint64_t> remediations_;  // (runbook, result)
    double   recovery_sum_   = 0;
    uint64_t recovery_count_ = 0;
    double   recovery_last_  = 0;
    std::map<std::pair<std::string, std::string>, uint64_t> chaos_;  // (fault, result)
};

#endif
