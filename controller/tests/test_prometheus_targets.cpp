#include "infra/prometheus_targets.h"
#include "test_util.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <thread>
#include <vector>

using json = nlohmann::json;

TEST(PrometheusTargets, AddCreatesFileInFileSdFormat) {
    TempDir dir;
    PrometheusTargets t(dir.file("targets.json"));
    EXPECT_TRUE(t.add("10.0.0.1", 9100));

    json data = json::parse(read_all(t.path()));
    ASSERT_TRUE(data.is_array());
    ASSERT_EQ(data.size(), 1u);
    EXPECT_EQ(data[0]["targets"][0], "10.0.0.1:9100");
    EXPECT_EQ(data[0]["labels"]["job"], "node_exporter");
}

TEST(PrometheusTargets, AddIsIdempotent) {
    TempDir dir;
    PrometheusTargets t(dir.file("targets.json"));
    EXPECT_TRUE(t.add("h", 1));
    EXPECT_FALSE(t.add("h", 1));
    EXPECT_EQ(t.list().size(), 1u);
}

TEST(PrometheusTargets, RemoveKeepsOtherEntries) {
    TempDir dir;
    PrometheusTargets t(dir.file("targets.json"));
    t.add("a", 1);
    t.add("b", 2);
    EXPECT_TRUE(t.remove("a", 1));
    EXPECT_FALSE(t.remove("a", 1));
    EXPECT_EQ(t.list(), std::vector<std::string>{"b:2"});
}

TEST(PrometheusTargets, PreservesHandWrittenEntries) {
    TempDir dir;
    std::string path = dir.file("targets.json");
    write_all(path, R"([{"targets":["static:9100"],"labels":{"job":"node_exporter","team":"db"}}])");
    PrometheusTargets t(path);
    t.add("new", 9100);
    json data = json::parse(read_all(path));
    ASSERT_EQ(data.size(), 2u);
    EXPECT_EQ(data[0]["labels"]["team"], "db");
}

TEST(PrometheusTargets, RecoversFromCorruptFile) {
    TempDir dir;
    std::string path = dir.file("targets.json");
    write_all(path, "{not json");
    PrometheusTargets t(path);
    EXPECT_TRUE(t.add("h", 1));
    EXPECT_EQ(t.list(), std::vector<std::string>{"h:1"});
}

TEST(PrometheusTargets, NoTempFileLeftBehind) {
    TempDir dir;
    PrometheusTargets t(dir.file("targets.json"));
    t.add("h", 1);
    EXPECT_FALSE(std::filesystem::exists(dir.file("targets.json.tmp")));
}

TEST(PrometheusTargets, ConcurrentAddsLoseNothing) {
    TempDir dir;
    PrometheusTargets t(dir.file("targets.json"));
    std::vector<std::thread> threads;
    for (int th = 0; th < 4; ++th) {
        threads.emplace_back([&, th] {
            for (int i = 0; i < 25; ++i) t.add("h" + std::to_string(th), 9000 + i);
        });
    }
    for (auto& x : threads) x.join();
    EXPECT_EQ(t.list().size(), 100u);
}
