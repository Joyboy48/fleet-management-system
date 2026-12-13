#include "infra/prometheus_targets.h"

#include "core/node.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iostream>

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

json read_file(const std::string& path) {
    std::ifstream in(path);
    if (!in.is_open()) return json::array();
    try {
        json data = json::parse(in);
        return data.is_array() ? data : json::array();
    } catch (...) {
        return json::array();
    }
}

bool write_atomically(const std::string& path, const json& data) {
    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out.is_open()) {
            std::cerr << "[TARGETS] cannot write " << tmp << "\n";
            return false;
        }
        out << data.dump(4);
        if (!out.good()) return false;
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        std::cerr << "[TARGETS] cannot replace " << path << ": " << ec.message() << "\n";
        return false;
    }
    return true;
}

bool entry_is(const json& entry, const std::string& target) {
    return entry.is_object() && entry.contains("targets") && entry["targets"].is_array() &&
           !entry["targets"].empty() && entry["targets"][0] == target;
}

} // namespace

PrometheusTargets::PrometheusTargets(std::string path) : path_(std::move(path)) {}

bool PrometheusTargets::add(const std::string& ip, int port) {
    std::lock_guard<std::mutex> lock(mutex_);
    json data = read_file(path_);
    std::string target = endpoint_of(ip, port);
    for (const auto& e : data) {
        if (entry_is(e, target)) return false;
    }
    data.push_back({{"targets", {target}}, {"labels", {{"job", "node_exporter"}}}});
    return write_atomically(path_, data);
}

bool PrometheusTargets::remove(const std::string& ip, int port) {
    std::lock_guard<std::mutex> lock(mutex_);
    json data = read_file(path_);
    std::string target = endpoint_of(ip, port);
    size_t before = data.size();
    json kept = json::array();
    for (const auto& e : data) {
        if (!entry_is(e, target)) kept.push_back(e);
    }
    if (kept.size() == before) return false;
    return write_atomically(path_, kept);
}

std::vector<std::string> PrometheusTargets::list() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    for (const auto& e : read_file(path_)) {
        if (e.is_object() && e.contains("targets") && e["targets"].is_array()) {
            for (const auto& t : e["targets"]) {
                if (t.is_string()) out.push_back(t.get<std::string>());
            }
        }
    }
    return out;
}
