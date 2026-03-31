#ifndef METRICS_H
#define METRICS_H

#include <atomic>
#include <string>

class MetricsRegistry {
public:
    MetricsRegistry() = default;

    // Increment counters (thread-safe via atomics)
    void increment_ssh_commands();
    void increment_http_requests();

    // Set gauge values (called from GET /nodes handler)
    void set_nodes(int total, int up);

    // Render all metrics in Prometheus text exposition format
    std::string render() const;

private:
    std::atomic<uint64_t> ssh_commands_{0};
    std::atomic<uint64_t> http_requests_{0};
    std::atomic<int>      nodes_total_{0};
    std::atomic<int>      nodes_up_{0};
};

#endif
