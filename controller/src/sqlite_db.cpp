#include "sqlite_db.h"
#include <sqlite3.h>
#include <iostream>
#include <mutex>

static sqlite3* db = nullptr;
static std::mutex db_mutex;

static int create_schema() {
    const char* sql = 
        "CREATE TABLE IF NOT EXISTS nodes ("
        "name TEXT PRIMARY KEY, "
        "ip TEXT NOT NULL, "
        "port INTEGER NOT NULL);";
    
    char* err_msg = nullptr;
    int rc = sqlite3_exec(db, sql, 0, 0, &err_msg);
    if (rc != SQLITE_OK) {
        std::cerr << "[DB ERROR] Failed to create schema: " << err_msg << "\n";
        sqlite3_free(err_msg);
        return rc;
    }
    return SQLITE_OK;
}

bool db_init(const std::string& db_path) {
    std::lock_guard<std::mutex> lock(db_mutex);
    if (db) return true; // Already initialized

    int rc = sqlite3_open(db_path.c_str(), &db);
    if (rc != SQLITE_OK) {
        std::cerr << "[DB ERROR] Cannot open database: " << sqlite3_errmsg(db) << "\n";
        return false;
    }

    if (create_schema() != SQLITE_OK) {
        sqlite3_close(db);
        db = nullptr;
        return false;
    }

    std::cout << "[INFO] SQLite database initialized at " << db_path << "\n";
    return true;
}

std::vector<Node> db_load_nodes() {
    std::lock_guard<std::mutex> lock(db_mutex);
    std::vector<Node> nodes;
    if (!db) return nodes;

    const char* sql = "SELECT name, ip, port FROM nodes;";
    sqlite3_stmt* stmt;
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[DB ERROR] Failed to prepare select statement: " << sqlite3_errmsg(db) << "\n";
        return nodes;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        Node n;
        n.name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        n.ip = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        n.port = sqlite3_column_int(stmt, 2);
        n.status = "UNKNOWN";
        n.last_status = "UNKNOWN";
        nodes.push_back(n);
    }

    sqlite3_finalize(stmt);
    std::cout << "[INFO] Loaded " << nodes.size() << " node(s) from SQLite database\n";
    return nodes;
}

bool db_insert_node(const Node& node) {
    std::lock_guard<std::mutex> lock(db_mutex);
    if (!db) return false;

    const char* sql = "INSERT INTO nodes (name, ip, port) VALUES (?, ?, ?);";
    sqlite3_stmt* stmt;
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[DB ERROR] Failed to prepare insert statement: " << sqlite3_errmsg(db) << "\n";
        return false;
    }

    sqlite3_bind_text(stmt, 1, node.name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, node.ip.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 3, node.port);

    bool success = true;
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        std::cerr << "[DB ERROR] Failed to insert node: " << sqlite3_errmsg(db) << "\n";
        success = false;
    }

    sqlite3_finalize(stmt);
    return success;
}

bool db_delete_node(const std::string& name) {
    std::lock_guard<std::mutex> lock(db_mutex);
    if (!db) return false;

    const char* sql = "DELETE FROM nodes WHERE name = ?;";
    sqlite3_stmt* stmt;
    
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        std::cerr << "[DB ERROR] Failed to prepare delete statement: " << sqlite3_errmsg(db) << "\n";
        return false;
    }

    sqlite3_bind_text(stmt, 1, name.c_str(), -1, SQLITE_TRANSIENT);

    bool success = true;
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        std::cerr << "[DB ERROR] Failed to delete node: " << sqlite3_errmsg(db) << "\n";
        success = false;
    }

    sqlite3_finalize(stmt);
    return success;
}
