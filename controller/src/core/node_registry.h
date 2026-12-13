#pragma once

#include "core/node.h"

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class NodeStore;

// The in-memory set of fleet nodes, written through to a NodeStore.
// Thread-safe: every public method takes the internal lock.
class NodeRegistry {
public:
    explicit NodeRegistry(NodeStore& store);

    NodeRegistry(const NodeRegistry&) = delete;
    NodeRegistry& operator=(const NodeRegistry&) = delete;

    // Replaces the in-memory set with what the store holds. Returns the count.
    size_t load_from_store();

    enum class AddStatus { Added, DuplicateName, NoFreePort, StoreError };
    struct AddResult {
        AddStatus status;
        Node      node;   // as stored; port may differ from the request
    };
    // If another node already uses ip:port, the port is bumped to the next
    // free one on that same host.
    AddResult add(const std::string& name, const std::string& ip, int port);

    enum class RemoveStatus { Removed, NotFound, StoreError };
    struct RemoveResult {
        RemoveStatus status;
        Node         node;   // the removed node (when Removed)
    };
    RemoveResult remove(const std::string& name);

    std::optional<Node> find(const std::string& name) const;
    std::optional<Node> find_by_ip(const std::string& ip) const;
    std::optional<Node> find_by_endpoint(const std::string& endpoint) const;  // "ip:port"
    std::vector<Node>   snapshot() const;

    struct Transition {
        std::string name;
        NodeStatus  from;
        NodeStatus  to;
    };
    // Applies probe results keyed by endpoint ("ip:port"). Nodes without a
    // result (added after the probe started) are left alone.
    std::vector<Transition> apply_health(const std::unordered_map<std::string, bool>& up_by_endpoint);

    struct Counts {
        int total = 0;
        int up    = 0;
    };
    Counts counts() const;

private:
    NodeStore&         store_;
    mutable std::mutex mutex_;
    std::vector<Node>  nodes_;
};
