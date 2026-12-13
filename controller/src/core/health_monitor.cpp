#include "core/health_monitor.h"

#include "httplib.h"

#include <algorithm>
#include <ctime>
#include <future>
#include <iostream>
#include <unordered_map>

HealthProbe make_http_metrics_probe(std::chrono::seconds timeout) {
    return [timeout](const std::string& ip, int port) {
        httplib::Client cli(ip, port);
        cli.set_connection_timeout(timeout);
        cli.set_read_timeout(timeout);
        auto res = cli.Get("/metrics");
        return res && res->status == 200;
    };
}

static std::string timestamp() {
    std::time_t now = std::time(nullptr);
    struct tm tm_buf{};
    localtime_r(&now, &tm_buf);
    char buf[32];
    std::strftime(buf, sizeof(buf), "[%Y-%m-%d %H:%M:%S]", &tm_buf);
    return buf;
}

HealthMonitor::HealthMonitor(NodeRegistry& registry, HealthProbe probe,
                             std::chrono::milliseconds interval, size_t max_parallel)
    : registry_(registry),
      probe_(std::move(probe)),
      interval_(interval),
      max_parallel_(std::max<size_t>(1, max_parallel)) {}

HealthMonitor::~HealthMonitor() { stop(); }

void HealthMonitor::on_cycle(std::function<void(const NodeRegistry::Counts&)> cb) {
    on_cycle_ = std::move(cb);
}

void HealthMonitor::on_transition(std::function<void(const NodeRegistry::Transition&)> cb) {
    on_transition_ = std::move(cb);
}

void HealthMonitor::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (thread_.joinable()) return;
    stopping_ = false;
    thread_ = std::thread(&HealthMonitor::loop, this);
}

void HealthMonitor::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

std::vector<NodeRegistry::Transition> HealthMonitor::run_once() {
    // Distinct endpoints; several names could point at the same exporter.
    std::vector<std::pair<std::string, int>> endpoints;
    {
        std::unordered_map<std::string, bool> seen;
        for (const auto& n : registry_.snapshot()) {
            if (seen.emplace(endpoint_of(n), true).second) endpoints.emplace_back(n.ip, n.port);
        }
    }

    // Probe in parallel batches of max_parallel_.
    std::unordered_map<std::string, bool> results;
    for (size_t i = 0; i < endpoints.size(); i += max_parallel_) {
        size_t end = std::min(endpoints.size(), i + max_parallel_);
        std::vector<std::future<bool>> batch;
        batch.reserve(end - i);
        for (size_t j = i; j < end; ++j) {
            const auto& [ip, port] = endpoints[j];
            batch.push_back(std::async(std::launch::async, [this, ip = ip, port = port] {
                try {
                    return probe_(ip, port);
                } catch (...) {
                    return false;
                }
            }));
        }
        for (size_t j = i; j < end; ++j) {
            results[endpoint_of(endpoints[j].first, endpoints[j].second)] = batch[j - i].get();
        }
    }

    auto transitions = registry_.apply_health(results);
    for (const auto& t : transitions) {
        std::cout << timestamp() << " [HEALTH] " << t.name << ": "
                  << to_string(t.from) << " -> " << to_string(t.to) << "\n";
        if (on_transition_) on_transition_(t);
    }
    if (on_cycle_) on_cycle_(registry_.counts());
    return transitions;
}

void HealthMonitor::loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        lock.unlock();
        run_once();
        lock.lock();
        cv_.wait_for(lock, interval_, [this] { return stopping_; });
    }
}
