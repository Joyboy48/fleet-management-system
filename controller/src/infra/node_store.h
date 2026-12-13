#pragma once

#include "core/node.h"

#include <mutex>
#include <string>
#include <vector>

struct sqlite3;

// SQLite persistence for the node registry. Thread-safe.
//
// Schema changes are versioned with PRAGMA user_version: each migration runs
// once, in order, inside a transaction.
class NodeStore {
public:
    NodeStore() = default;
    ~NodeStore();

    NodeStore(const NodeStore&) = delete;
    NodeStore& operator=(const NodeStore&) = delete;

    // Opens (creating if needed) and migrates the database. ":memory:" works.
    bool open(const std::string& path, std::string& error);
    void close();

    std::vector<Node> load_all();
    bool insert(const Node& node);
    bool remove(const std::string& name);

    int schema_version();
    static constexpr int kLatestSchemaVersion = 1;

private:
    bool migrate(std::string& error);
    bool exec(const char* sql, std::string& error);

    sqlite3*   db_ = nullptr;
    std::mutex mutex_;
};
