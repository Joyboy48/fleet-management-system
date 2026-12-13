#include "core/health_monitor.h"
#include "infra/node_store.h"

#include <gtest/gtest.h>

#include <atomic>
#include <mutex>
#include <set>
#include <thread>

using namespace std::chrono_literals;

namespace {
struct MonitorFixture : ::testing::Test {
    NodeStore store;
    std::unique_ptr<NodeRegistry> reg;
    void SetUp() override {
        std::string err;
        ASSERT_TRUE(store.open(":memory:", err)) << err;
        reg = std::make_unique<NodeRegistry>(store);
    }
};
} // namespace

TEST_F(MonitorFixture, MarksNodesUpAndDown) {
    reg->add("up", "10.0.0.1", 9100);
    reg->add("down", "10.0.0.2", 9100);
    HealthMonitor m(*reg, [](const std::string& ip, int) { return ip == "10.0.0.1"; });

    auto transitions = m.run_once();
    EXPECT_EQ(transitions.size(), 2u);
    EXPECT_EQ(reg->find("up")->status, NodeStatus::Up);
    EXPECT_EQ(reg->find("down")->status, NodeStatus::Down);
    EXPECT_TRUE(m.run_once().empty());   // stable: no new transitions
}

TEST_F(MonitorFixture, ProbeExceptionCountsAsDown) {
    reg->add("n", "10.0.0.1", 9100);
    HealthMonitor m(*reg, [](const std::string&, int) -> bool { throw std::runtime_error("boom"); });
    m.run_once();
    EXPECT_EQ(reg->find("n")->status, NodeStatus::Down);
}

TEST_F(MonitorFixture, ProbesRunInParallel) {
    for (int i = 0; i < 8; ++i) reg->add("n" + std::to_string(i), "10.0.0." + std::to_string(i), 9100);
    HealthMonitor m(*reg, [](const std::string&, int) {
        std::this_thread::sleep_for(200ms);
        return true;
    }, 1s, 8);

    auto start = std::chrono::steady_clock::now();
    m.run_once();
    auto elapsed = std::chrono::steady_clock::now() - start;
    // Sequential would take 8 x 200ms = 1.6s.
    EXPECT_LT(elapsed, 800ms);
    EXPECT_EQ(reg->counts().up, 8);
}

TEST_F(MonitorFixture, ParallelismIsBounded) {
    for (int i = 0; i < 10; ++i) reg->add("n" + std::to_string(i), "10.0.0." + std::to_string(i), 9100);
    std::atomic<int> in_flight{0}, peak{0};
    HealthMonitor m(*reg, [&](const std::string&, int) {
        int now = ++in_flight;
        int p = peak.load();
        while (now > p && !peak.compare_exchange_weak(p, now)) {}
        std::this_thread::sleep_for(50ms);
        --in_flight;
        return true;
    }, 1s, 3);
    m.run_once();
    EXPECT_LE(peak.load(), 3);
    EXPECT_EQ(reg->counts().up, 10);
}

TEST_F(MonitorFixture, ProbesEachEndpointOnce) {
    reg->add("a", "10.0.0.1", 9100);
    reg->add("b", "10.0.0.2", 9100);
    std::mutex mu;
    std::multiset<std::string> probed;
    HealthMonitor m(*reg, [&](const std::string& ip, int) {
        std::lock_guard<std::mutex> lock(mu);
        probed.insert(ip);
        return true;
    });
    m.run_once();
    EXPECT_EQ(probed.count("10.0.0.1"), 1u);
    EXPECT_EQ(probed.count("10.0.0.2"), 1u);
}

TEST_F(MonitorFixture, OnCycleReceivesCounts) {
    reg->add("a", "10.0.0.1", 9100);
    reg->add("b", "10.0.0.2", 9100);
    HealthMonitor m(*reg, [](const std::string& ip, int) { return ip == "10.0.0.2"; });
    NodeRegistry::Counts seen;
    m.on_cycle([&](const NodeRegistry::Counts& c) { seen = c; });
    m.run_once();
    EXPECT_EQ(seen.total, 2);
    EXPECT_EQ(seen.up, 1);
}

TEST_F(MonitorFixture, BackgroundLoopRunsAndStopsPromptly) {
    reg->add("a", "10.0.0.1", 9100);
    std::atomic<int> probes{0};
    HealthMonitor m(*reg, [&](const std::string&, int) { ++probes; return true; }, 20ms);
    m.start();
    std::this_thread::sleep_for(150ms);
    auto start = std::chrono::steady_clock::now();
    m.stop();
    // stop() must wake the loop instead of waiting out the interval
    EXPECT_LT(std::chrono::steady_clock::now() - start, 500ms);
    EXPECT_GE(probes.load(), 2);
    EXPECT_EQ(reg->find("a")->status, NodeStatus::Up);
}

TEST_F(MonitorFixture, StopWithoutStartIsSafe) {
    HealthMonitor m(*reg, [](const std::string&, int) { return true; });
    m.stop();
    SUCCEED();
}
