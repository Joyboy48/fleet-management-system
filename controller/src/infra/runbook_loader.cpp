#include "infra/runbook_loader.h"

#include "core/validation.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <set>
#include <sstream>

using json = nlohmann::json;

namespace {

bool parse_mode(const std::string& s, RemediationMode& out) {
    if (s == "auto")    { out = RemediationMode::Auto;    return true; }
    if (s == "approve") { out = RemediationMode::Approve; return true; }
    if (s == "dry-run") { out = RemediationMode::DryRun;  return true; }
    return false;
}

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

bool check_template(const std::string& tmpl, std::string& error) {
    std::string bad = find_unknown_placeholder(tmpl);
    if (!bad.empty()) {
        error = "unknown placeholder " + bad + " (allowed: {{node}}, {{ip}}, {{port}})";
        return false;
    }
    return true;
}

bool parse_runbook(const json& j, const Runbook& defaults, Runbook& rb, std::string& error) {
    if (!j.is_object()) {
        error = "runbook must be an object";
        return false;
    }
    rb = defaults;
    rb.name        = j.value("name", "");
    rb.alert       = j.value("alert", "");
    rb.description = j.value("description", "");

    if (!is_valid_node_name(rb.name)) {   // same safe charset: used as a metric label
        error = "name must be 1-64 chars of [A-Za-z0-9_-]";
        return false;
    }
    if (rb.alert.empty()) {
        error = "alert is required";
        return false;
    }
    if (j.contains("mode") && !parse_mode(j.value("mode", ""), rb.mode)) {
        error = "mode must be auto, approve or dry-run";
        return false;
    }

    std::string executor = j.value("executor", "");
    if (executor == "local") {
        rb.executor = ExecutorKind::Local;
        if (!j.contains("argv") || !j["argv"].is_array() || j["argv"].empty()) {
            error = "local executor needs a non-empty argv array (it is exec'd without a shell)";
            return false;
        }
        rb.argv.clear();
        for (const auto& a : j["argv"]) {
            if (!a.is_string()) {
                error = "argv entries must be strings";
                return false;
            }
            if (!check_template(a.get<std::string>(), error)) return false;
            rb.argv.push_back(a.get<std::string>());
        }
    } else if (executor == "ssh") {
        rb.executor = ExecutorKind::Ssh;
        rb.command  = j.value("command", "");
        rb.ssh_user = j.value("ssh_user", "");
        if (rb.command.empty()) {
            error = "ssh executor needs a command";
            return false;
        }
        if (!is_valid_ssh_user(rb.ssh_user)) {
            error = "ssh executor needs a valid ssh_user";
            return false;
        }
        if (!check_template(rb.command, error)) return false;
        if (!read_int(j, "ssh_port", 1, 65535, rb.ssh_port, error)) return false;
    } else {
        error = "executor must be 'local' or 'ssh'";
        return false;
    }

    return read_int(j, "timeout_seconds", 1, 3600, rb.timeout_sec, error) &&
           read_int(j, "cooldown_seconds", 0, 86400, rb.cooldown_sec, error) &&
           read_int(j, "max_attempts_per_hour", 1, 100, rb.max_attempts_per_hour, error);
}

} // namespace

bool load_runbooks_from_json(const std::string& json_text, RunbookSet& out, std::string& error) {
    json root;
    try {
        root = json::parse(json_text);
    } catch (const json::exception& e) {
        error = std::string("invalid JSON: ") + e.what();
        return false;
    }
    if (!root.is_object() || !root.contains("runbooks") || !root["runbooks"].is_array()) {
        error = "expected an object with a \"runbooks\" array";
        return false;
    }

    RunbookSet set;
    if (!read_int(root, "global_max_per_hour", 1, 10000, set.global_max_per_hour, error)) return false;

    Runbook defaults;
    if (root.contains("defaults")) {
        const auto& d = root["defaults"];
        if (!d.is_object()) {
            error = "defaults must be an object";
            return false;
        }
        if (d.contains("mode") && !parse_mode(d.value("mode", ""), defaults.mode)) {
            error = "defaults.mode must be auto, approve or dry-run";
            return false;
        }
        if (!read_int(d, "timeout_seconds", 1, 3600, defaults.timeout_sec, error) ||
            !read_int(d, "cooldown_seconds", 0, 86400, defaults.cooldown_sec, error) ||
            !read_int(d, "max_attempts_per_hour", 1, 100, defaults.max_attempts_per_hour, error)) {
            error = "defaults: " + error;
            return false;
        }
    }

    std::set<std::string> names, alerts;
    size_t index = 0;
    for (const auto& j : root["runbooks"]) {
        Runbook rb;
        std::string err;
        if (!parse_runbook(j, defaults, rb, err)) {
            error = "runbooks[" + std::to_string(index) + "]: " + err;
            return false;
        }
        if (!names.insert(rb.name).second) {
            error = "duplicate runbook name: " + rb.name;
            return false;
        }
        if (!alerts.insert(rb.alert).second) {
            error = "more than one runbook for alert " + rb.alert;
            return false;
        }
        set.runbooks.push_back(std::move(rb));
        ++index;
    }

    out = std::move(set);
    return true;
}

bool load_runbooks_from_file(const std::string& path, RunbookSet& out, std::string& error) {
    std::ifstream in(path);
    if (!in.is_open()) {
        error = "cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    if (!load_runbooks_from_json(ss.str(), out, error)) {
        error = path + ": " + error;
        return false;
    }
    return true;
}
