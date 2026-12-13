#pragma once

#include "core/node_registry.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

// Returns true if the node at ip:port is healthy.
using HealthProbe = std::function<bool(const std::string& ip, int port)>;

// Default probe: GET http://ip:port/metrics must answer 200 within `timeout`.
HealthProbe make_http_metrics_probe(std::chrono::seconds timeout = std::chrono::seconds(3));

// Periodically probes every registered node and records UP/DOWN.
// Probes run in parallel (bounded by max_parallel) and outside the registry
// lock, so a slow node never blocks API requests or other probes.
class HealthMonitor {
public:
    HealthMonitor(NodeRegistry& registry, HealthProbe probe,
                  std::chrono::milliseconds interval = std::chrono::seconds(5),
                  size_t max_parallel = 16);
    ~HealthMonitor();

    HealthMonitor(const HealthMonitor&) = delete;
    HealthMonitor& operator=(const HealthMonitor&) = delete;

    // Called after every cycle with the fresh counts (e.g. to update metrics).
    void on_cycle(std::function<void(const NodeRegistry::Counts&)> cb);

    // Called once per UP/DOWN change (e.g. to trigger self-healing).
    void on_transition(std::function<void(const NodeRegistry::Transition&)> cb);

    void start();
    void stop();      // wakes the loop immediately and joins the thread

    // One probe cycle, synchronously. Used by the loop and by tests.
    std::vector<NodeRegistry::Transition> run_once();

private:
    void loop();

    NodeRegistry&             registry_;
    HealthProbe               probe_;
    std::chrono::milliseconds interval_;
    size_t                    max_parallel_;
    std::function<void(const NodeRegistry::Counts&)> on_cycle_;
    std::function<void(const NodeRegistry::Transition&)> on_transition_;

    std::thread             thread_;
    std::mutex              mutex_;
    std::condition_variable cv_;
    bool                    stopping_ = false;
};
