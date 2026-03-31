#ifndef SQLITE_DB_H
#define SQLITE_DB_H

#include "health_checker.h" // For Node struct
#include <string>
#include <vector>

bool db_init(const std::string& db_path);
std::vector<Node> db_load_nodes();
bool db_insert_node(const Node& node);
bool db_delete_node(const std::string& name);

#endif
