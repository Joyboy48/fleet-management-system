#include "infra/chaos_loader.h"

#include "core/runbook.h"
#include "core/validation.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <set>
#include <sstream>

using json = nlohmann::json;

namespace {

bool read_int(const json& obj, const char* key, int min, int max, int& out, std::string& error) {
    if (!obj.contains(key)) return true;   // keep default
    const auto& v = obj[key];
    if (!v.is_number_integer() || v.get<long long>() < min || v.get<long long>() > max) {
        error = std::string(key) + " must be an integer in " + std::to_string(min) + "-" + std::to_string(max);
        return false;
    }
    out = v.get<int>();
    return true;
}

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    for (size_t pos = s.find(from); pos != std::string::npos; pos = s.find(from, pos + to.size())) {
        s.replace(pos, from.size(), to);
    }
    return s;
}

bool parse_command(const json& j, const char* key, bool required, int duration, std::string& out,
                   std::string& error) {
    if (!j.contains(key)) {
        if (required) error = std::string(key) + " is required";
        return !required;
    }
    if (!j[key].is_string() || j[key].get<std::string>().empty()) {
        error = std::string(key) + " must be a non-empty string";
        return false;
    }
    out = replace_all(j[key].get<std::string>(), "{{duration}}", std::to_string(duration));
    std::string bad = find_unknown_placeholder(out);
    if (!bad.empty()) {
        error = std::string(key) + ": unknown placeholder " + bad +
                " (allowed: {{node}}, {{ip}}, {{port}}, {{duration}})";
        return false;
    }
    return true;
}

bool parse_fault(const json& j, ChaosFault& f, std::string& error) {
    if (!j.is_object()) {
        error = "fault must be an object";
        return false;
    }
    f.name        = j.value("name", "");
    f.description = j.value("description", "");
    f.ssh_user    = j.value("ssh_user", "");
    if (!is_valid_node_name(f.name)) {   // safe charset: used as a metric label
        error = "name must be 1-64 chars of [A-Za-z0-9_-]";
        return false;
    }
    if (!is_valid_ssh_user(f.ssh_user)) {
        error = "a valid ssh_user is required";
        return false;
    }

    std::string hyp = j.value("hypothesis", "heals");
    if (hyp == "heals") {
        f.hypothesis = Hypothesis::Heals;
    } else if (hyp == "stays-healthy") {
        f.hypothesis = Hypothesis::StaysHealthy;
    } else {
        error = "hypothesis must be heals or stays-healthy";
        return false;
    }

    return read_int(j, "ssh_port", 1, 65535, f.ssh_port, error) &&
           read_int(j, "duration_seconds", 1, 600, f.duration_sec, error) &&
           read_int(j, "within_seconds", 1, 600, f.within_sec, error) &&
           parse_command(j, "inject", true, f.duration_sec, f.inject, error) &&
           parse_command(j, "revert", false, f.duration_sec, f.revert, error);
}

} // namespace

bool load_chaos_from_json(const std::string& json_text, ChaosConfig& out, std::string& error) {
    json root;
    try {
        root = json::parse(json_text);
    } catch (const json::exception& e) {
        error = std::string("invalid JSON: ") + e.what();
        return false;
    }
    if (!root.is_object() || !root.contains("faults") || !root["faults"].is_array()) {
        error = "expected an object with a \"faults\" array";
        return false;
    }

    ChaosConfig cfg;
    // Targets are an explicit opt-in: no list, no chaos.
    if (!root.contains("targets") || !root["targets"].is_array() || root["targets"].empty()) {
        error = "targets must be a non-empty array of node names (or [\"*\"] for every node)";
        return false;
    }
    for (const auto& t : root["targets"]) {
        if (!t.is_string()) {
            error = "targets entries must be strings";
            return false;
        }
        const std::string name = t.get<std::string>();
        if (name == "*") {
            cfg.all_targets = true;
        } else if (is_valid_node_name(name)) {
            cfg.targets.push_back(name);
        } else {
            error = "invalid target: " + name;
            return false;
        }
    }

    std::set<std::string> names;
    size_t index = 0;
    for (const auto& j : root["faults"]) {
        ChaosFault f;
        std::string err;
        if (!parse_fault(j, f, err)) {
            error = "faults[" + std::to_string(index) + "]: " + err;
            return false;
        }
        if (!names.insert(f.name).second) {
            error = "duplicate fault name: " + f.name;
            return false;
        }
        cfg.faults.push_back(std::move(f));
        ++index;
    }
    if (cfg.faults.empty()) {
        error = "faults must not be empty";
        return false;
    }

    out = std::move(cfg);
    return true;
}

bool load_chaos_from_file(const std::string& path, ChaosConfig& out, std::string& error) {
    std::ifstream in(path);
    if (!in.is_open()) {
        error = "cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    if (!load_chaos_from_json(ss.str(), out, error)) {
        error = path + ": " + error;
        return false;
    }
    return true;
}
