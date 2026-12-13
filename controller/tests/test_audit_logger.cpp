#include "infra/audit_logger.h"
#include "test_util.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <thread>
#include <vector>

using json = nlohmann::json;

TEST(AuditLogger, WritesStructuredEntries) {
    TempDir dir;
    AuditLogger log(dir.file("audit.log"));
    log.log_event("api-key:...abcd", "10.0.0.5", "command", "node1", "success", "uptime", 0);

    json entries = json::parse(log.get_entries(10));
    ASSERT_EQ(entries.size(), 1u);
    const auto& e = entries[0];
    EXPECT_EQ(e["actor"], "api-key:...abcd");
    EXPECT_EQ(e["remote_addr"], "10.0.0.5");
    EXPECT_EQ(e["action"], "command");
    EXPECT_EQ(e["target"], "node1");
    EXPECT_EQ(e["result"], "success");
    EXPECT_EQ(e["details"], "uptime");
    EXPECT_EQ(e["exit_status"], 0);
    EXPECT_TRUE(e.contains("timestamp"));
}

TEST(AuditLogger, OmitsUnknownExitStatus) {
    TempDir dir;
    AuditLogger log(dir.file("audit.log"));
    log.log_event("a", "ip", "register", "n", "success");
    EXPECT_FALSE(json::parse(log.get_entries(1))[0].contains("exit_status"));
}

TEST(AuditLogger, ReturnsOnlyTheLastN) {
    TempDir dir;
    AuditLogger log(dir.file("audit.log"));
    for (int i = 0; i < 20; ++i) log.log_event("a", "ip", "command", "n" + std::to_string(i), "success");
    json entries = json::parse(log.get_entries(5));
    ASSERT_EQ(entries.size(), 5u);
    EXPECT_EQ(entries[0]["target"], "n15");
    EXPECT_EQ(entries[4]["target"], "n19");
}

TEST(AuditLogger, TruncatesLongDetails) {
    TempDir dir;
    AuditLogger log(dir.file("audit.log"));
    log.log_event("a", "ip", "command", "n", "success", std::string(5000, 'x'));
    EXPECT_EQ(json::parse(log.get_entries(1))[0]["details"].get<std::string>().size(), 512u);
}

TEST(AuditLogger, SurvivesInvalidUtf8FromRemoteOutput) {
    TempDir dir;
    AuditLogger log(dir.file("audit.log"));
    log.log_event("a", "ip", "command", "n", "success", std::string("bad \xff\xfe bytes"));
    EXPECT_EQ(json::parse(log.get_entries(1)).size(), 1u);
}

TEST(AuditLogger, MissingFileGivesEmptyList) {
    TempDir dir;
    AuditLogger log(dir.file("does-not-exist.log"));
    EXPECT_EQ(json::parse(log.get_entries(10)).size(), 0u);
}

TEST(AuditLogger, ConcurrentWritesProduceValidLines) {
    TempDir dir;
    AuditLogger log(dir.file("audit.log"));
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 50; ++i) log.log_event("a", "ip", "command", "n", "success", "x");
        });
    }
    for (auto& th : threads) th.join();
    EXPECT_EQ(json::parse(log.get_entries(1000)).size(), 200u);   // no torn lines
}
