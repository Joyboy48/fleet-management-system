#pragma once

#include <string>

// Input validation for anything that can reach a shell, a file or SSH.

// 1-64 chars of [A-Za-z0-9_-]. Node names are used in docker commands.
bool is_valid_node_name(const std::string& name);

// Hostname, IPv4 or IPv6 literal: [A-Za-z0-9.:-], max 253, no leading '-'.
bool is_valid_host(const std::string& host);

// POSIX-style user name: starts with a letter or '_', max 32 chars.
bool is_valid_ssh_user(const std::string& user);

bool is_valid_port(int port);
