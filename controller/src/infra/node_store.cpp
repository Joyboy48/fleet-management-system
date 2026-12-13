#include "infra/node_store.h"

#include <sqlite3.h>

#include <iostream>

namespace {

// Migration N brings the schema from version N to N+1. Append only.
// v0 -> v1 uses IF NOT EXISTS so databases created before versioning
// (which already have the table) upgrade cleanly.
const char* const kMigrations[] = {
    "CREATE TABLE IF NOT EXISTS nodes ("
    "  name TEXT PRIMARY KEY,"
    "  ip   TEXT NOT NULL,"
    "  port INTEGER NOT NULL"
    ");",
};

struct Statement {
    sqlite3_stmt* stmt = nullptr;
    ~Statement() { sqlite3_finalize(stmt); }
};

} // namespace

static_assert(sizeof(kMigrations) / sizeof(kMigrations[0]) == NodeStore::kLatestSchemaVersion,
              "kLatestSchemaVersion must match the number of migrations");

NodeStore::~NodeStore() { close(); }

void NodeStore::close() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool NodeStore::exec(const char* sql, std::string& error) {
    char* msg = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
        error = msg ? msg : "unknown SQLite error";
        sqlite3_free(msg);
        return false;
    }
    return true;
}

bool NodeStore::open(const std::string& path, std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (db_) return true;

    if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
        error = std::string("cannot open database: ") + sqlite3_errmsg(db_);
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    sqlite3_busy_timeout(db_, 2000);
    exec("PRAGMA journal_mode=WAL;", error); // best effort; not available for :memory:
    error.clear();

    if (!migrate(error)) {
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    return true;
}

static int read_user_version(sqlite3* db) {
    Statement s;
    if (sqlite3_prepare_v2(db, "PRAGMA user_version;", -1, &s.stmt, nullptr) != SQLITE_OK) return -1;
    return sqlite3_step(s.stmt) == SQLITE_ROW ? sqlite3_column_int(s.stmt, 0) : -1;
}

bool NodeStore::migrate(std::string& error) {
    int version = read_user_version(db_);
    if (version < 0) {
        error = "cannot read schema version";
        return false;
    }
    if (version > kLatestSchemaVersion) {
        error = "database schema v" + std::to_string(version) +
                " is newer than this controller supports (v" +
                std::to_string(kLatestSchemaVersion) + ")";
        return false;
    }
    for (int v = version; v < kLatestSchemaVersion; ++v) {
        std::string bump = "PRAGMA user_version = " + std::to_string(v + 1) + ";";
        if (!exec("BEGIN;", error)) return false;
        if (!exec(kMigrations[v], error) || !exec(bump.c_str(), error)) {
            std::string ignored;
            exec("ROLLBACK;", ignored);
            error = "migration to v" + std::to_string(v + 1) + " failed: " + error;
            return false;
        }
        if (!exec("COMMIT;", error)) return false;
        std::cout << "[DB] Migrated schema to v" << (v + 1) << "\n";
    }
    return true;
}

int NodeStore::schema_version() {
    std::lock_guard<std::mutex> lock(mutex_);
    return db_ ? read_user_version(db_) : -1;
}

std::vector<Node> NodeStore::load_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Node> nodes;
    if (!db_) return nodes;

    Statement s;
    if (sqlite3_prepare_v2(db_, "SELECT name, ip, port FROM nodes ORDER BY name;", -1, &s.stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[DB] select failed: " << sqlite3_errmsg(db_) << "\n";
        return nodes;
    }
    while (sqlite3_step(s.stmt) == SQLITE_ROW) {
        Node n;
        n.name = reinterpret_cast<const char*>(sqlite3_column_text(s.stmt, 0));
        n.ip   = reinterpret_cast<const char*>(sqlite3_column_text(s.stmt, 1));
        n.port = sqlite3_column_int(s.stmt, 2);
        nodes.push_back(std::move(n));
    }
    return nodes;
}

bool NodeStore::insert(const Node& node) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    Statement s;
    if (sqlite3_prepare_v2(db_, "INSERT INTO nodes (name, ip, port) VALUES (?, ?, ?);", -1, &s.stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[DB] insert prepare failed: " << sqlite3_errmsg(db_) << "\n";
        return false;
    }
    sqlite3_bind_text(s.stmt, 1, node.name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s.stmt, 2, node.ip.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(s.stmt, 3, node.port);
    if (sqlite3_step(s.stmt) != SQLITE_DONE) {
        std::cerr << "[DB] insert failed: " << sqlite3_errmsg(db_) << "\n";
        return false;
    }
    return true;
}

bool NodeStore::remove(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!db_) return false;

    Statement s;
    if (sqlite3_prepare_v2(db_, "DELETE FROM nodes WHERE name = ?;", -1, &s.stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[DB] delete prepare failed: " << sqlite3_errmsg(db_) << "\n";
        return false;
    }
    sqlite3_bind_text(s.stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(s.stmt) != SQLITE_DONE) {
        std::cerr << "[DB] delete failed: " << sqlite3_errmsg(db_) << "\n";
        return false;
    }
    return true;
}
