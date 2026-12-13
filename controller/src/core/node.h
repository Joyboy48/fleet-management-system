#pragma once

#include <string>

enum class NodeStatus { Unknown, Up, Down };

inline const char* to_string(NodeStatus s) {
    switch (s) {
        case NodeStatus::Up:   return "UP";
        case NodeStatus::Down: return "DOWN";
        default:               return "UNKNOWN";
    }
}

struct Node {
    std::string name;
    std::string ip;
    int         port = 0;
    NodeStatus  status = NodeStatus::Unknown;
};

// The exporter address, also used as the Prometheus target.
inline std::string endpoint_of(const std::string& ip, int port) {
    return ip + ":" + std::to_string(port);
}
inline std::string endpoint_of(const Node& n) { return endpoint_of(n.ip, n.port); }
