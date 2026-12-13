#include "core/validation.h"

#include <regex>

bool is_valid_node_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    static const std::regex pattern("^[A-Za-z0-9_-]+$");
    return std::regex_match(name, pattern);
}

bool is_valid_host(const std::string& host) {
    if (host.empty() || host.size() > 253 || host[0] == '-') return false;
    static const std::regex pattern("^[A-Za-z0-9.:-]+$");
    return std::regex_match(host, pattern);
}

bool is_valid_ssh_user(const std::string& user) {
    if (user.empty() || user.size() > 32) return false;
    static const std::regex pattern("^[A-Za-z_][A-Za-z0-9_.-]*$");
    return std::regex_match(user, pattern);
}

bool is_valid_port(int port) {
    return port >= 1 && port <= 65535;
}
