#include "infra/node_store.h"
#include "test_util.h"

#include <gtest/gtest.h>
#include <sqlite3.h>

TEST(NodeStore, InsertLoadRemove) {
    NodeStore s;
    std::string err;
    ASSERT_TRUE(s.open(":memory:", err)) << err;

    EXPECT_TRUE(s.insert({"b", "10.0.0.2", 9100}));
    EXPECT_TRUE(s.insert({"a", "10.0.0.1", 9100}));
    auto nodes = s.load_all();
    ASSERT_EQ(nodes.size(), 2u);
    EXPECT_EQ(nodes[0].name, "a");   // ordered by name
    EXPECT_EQ(nodes[1].ip, "10.0.0.2");

    EXPECT_TRUE(s.remove("a"));
    EXPECT_EQ(s.load_all().size(), 1u);
}

TEST(NodeStore, DuplicateNameIsRejected) {
    NodeStore s;
    std::string err;
    ASSERT_TRUE(s.open(":memory:", err));
    EXPECT_TRUE(s.insert({"a", "10.0.0.1", 9100}));
    EXPECT_FALSE(s.insert({"a", "10.0.0.9", 9200}));
}

TEST(NodeStore, PersistsAcrossReopen) {
    TempDir dir;
    std::string path = dir.file("nodes.db"), err;
    {
        NodeStore s;
        ASSERT_TRUE(s.open(path, err)) << err;
        s.insert({"web1", "10.1.1.1", 9100});
    }
    NodeStore s;
    ASSERT_TRUE(s.open(path, err)) << err;
    auto nodes = s.load_all();
    ASSERT_EQ(nodes.size(), 1u);
    EXPECT_EQ(nodes[0].name, "web1");
    EXPECT_EQ(nodes[0].port, 9100);
}

TEST(NodeStore, NewDatabaseIsAtLatestSchemaVersion) {
    NodeStore s;
    std::string err;
    ASSERT_TRUE(s.open(":memory:", err));
    EXPECT_EQ(s.schema_version(), NodeStore::kLatestSchemaVersion);
}

TEST(NodeStore, UpgradesPreVersioningDatabase) {
    // A database created by the old controller: table exists, user_version 0.
    TempDir dir;
    std::string path = dir.file("legacy.db");
    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &raw), SQLITE_OK);
    sqlite3_exec(raw,
                 "CREATE TABLE nodes (name TEXT PRIMARY KEY, ip TEXT NOT NULL, port INTEGER NOT NULL);"
                 "INSERT INTO nodes VALUES ('old1', 'localhost', 9101);",
                 nullptr, nullptr, nullptr);
    sqlite3_close(raw);

    NodeStore s;
    std::string err;
    ASSERT_TRUE(s.open(path, err)) << err;
    EXPECT_EQ(s.schema_version(), NodeStore::kLatestSchemaVersion);
    auto nodes = s.load_all();
    ASSERT_EQ(nodes.size(), 1u);
    EXPECT_EQ(nodes[0].name, "old1");
}

TEST(NodeStore, RefusesNewerSchemaThanSupported) {
    TempDir dir;
    std::string path = dir.file("future.db");
    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open(path.c_str(), &raw), SQLITE_OK);
    sqlite3_exec(raw, "PRAGMA user_version = 99;", nullptr, nullptr, nullptr);
    sqlite3_close(raw);

    NodeStore s;
    std::string err;
    EXPECT_FALSE(s.open(path, err));
    EXPECT_NE(err.find("newer"), std::string::npos) << err;
}

TEST(NodeStore, OperationsFailCleanlyWhenClosed) {
    NodeStore s;
    EXPECT_FALSE(s.insert({"a", "h", 1}));
    EXPECT_FALSE(s.remove("a"));
    EXPECT_TRUE(s.load_all().empty());
}
