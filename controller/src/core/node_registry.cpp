#include "core/node_registry.h"

#include "infra/node_store.h"

#include <algorithm>

NodeRegistry::NodeRegistry(NodeStore& store) : store_(store) {}

size_t NodeRegistry::load_from_store() {
    std::vector<Node> loaded = store_.load_all();
    std::lock_guard<std::mutex> lock(mutex_);
    nodes_ = std::move(loaded);
    return nodes_.size();
}

NodeRegistry::AddResult NodeRegistry::add(const std::string& name, const std::string& ip, int port) {
    std::lock_guard<std::mutex> lock(mutex_);

    for (const auto& n : nodes_) {
        if (n.name == name) return {AddStatus::DuplicateName, n};
    }

    auto endpoint_taken = [&](int p) {
        return std::any_of(nodes_.begin(), nodes_.end(),
                           [&](const Node& n) { return n.ip == ip && n.port == p; });
    };
    while (endpoint_taken(port)) {
        if (++port > 65535) return {AddStatus::NoFreePort, {}};
    }

    Node node{name, ip, port, NodeStatus::Unknown};
    if (!store_.insert(node)) return {AddStatus::StoreError, node};
    nodes_.push_back(node);
    return {AddStatus::Added, node};
}

NodeRegistry::RemoveResult NodeRegistry::remove(const std::string& name) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::find_if(nodes_.begin(), nodes_.end(),
                           [&](const Node& n) { return n.name == name; });
    if (it == nodes_.end()) return {RemoveStatus::NotFound, {}};
    if (!store_.remove(name)) return {RemoveStatus::StoreError, *it};
    Node removed = *it;
    nodes_.erase(it);
    return {RemoveStatus::Removed, removed};
}

std::optional<Node> NodeRegistry::find(const std::string& name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& n : nodes_) {
        if (n.name == name) return n;
    }
    return std::nullopt;
}

std::optional<Node> NodeRegistry::find_by_ip(const std::string& ip) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& n : nodes_) {
        if (n.ip == ip) return n;
    }
    return std::nullopt;
}

std::optional<Node> NodeRegistry::find_by_endpoint(const std::string& endpoint) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& n : nodes_) {
        if (endpoint_of(n) == endpoint) return n;
    }
    return std::nullopt;
}

std::vector<Node> NodeRegistry::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return nodes_;
}

std::vector<NodeRegistry::Transition>
NodeRegistry::apply_health(const std::unordered_map<std::string, bool>& up_by_endpoint) {
    std::vector<Transition> transitions;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& n : nodes_) {
        auto it = up_by_endpoint.find(endpoint_of(n));
        if (it == up_by_endpoint.end()) continue;
        NodeStatus next = it->second ? NodeStatus::Up : NodeStatus::Down;
        if (next != n.status) {
            transitions.push_back({n.name, n.status, next});
            n.status = next;
        }
    }
    return transitions;
}

NodeRegistry::Counts NodeRegistry::counts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Counts c;
    c.total = static_cast<int>(nodes_.size());
    c.up = static_cast<int>(std::count_if(nodes_.begin(), nodes_.end(),
                                          [](const Node& n) { return n.status == NodeStatus::Up; }));
    return c;
}
