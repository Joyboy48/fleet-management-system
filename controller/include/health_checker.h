#ifndef HEALTH_CHECKER_H
#define HEALTH_CHECKER_H

#include <vector>
#include <string>
#include <mutex>

struct Node {
    std::string name;
    std::string ip;
    int port;
    std::string status     = "UNKNOWN";
    std::string last_status = "UNKNOWN";  // track transitions
};

void start_health_monitor(std::vector<Node>& nodes, std::mutex& nodes_mutex);

#endif
