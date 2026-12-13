#include "core/runbook.h"

#include <array>

const char* to_string(RemediationMode m) {
    switch (m) {
        case RemediationMode::Auto:    return "auto";
        case RemediationMode::Approve: return "approve";
        case RemediationMode::DryRun:  return "dry-run";
    }
    return "unknown";
}

const char* to_string(ExecutorKind k) {
    switch (k) {
        case ExecutorKind::Local: return "local";
        case ExecutorKind::Ssh:   return "ssh";
    }
    return "unknown";
}

const Runbook* RunbookSet::for_alert(const std::string& alert) const {
    for (const auto& rb : runbooks) {
        if (rb.alert == alert) return &rb;
    }
    return nullptr;
}

namespace {
const std::array<const char*, 3> kPlaceholders = {"node", "ip", "port"};

std::string value_for(const std::string& key, const Node& node) {
    if (key == "node") return node.name;
    if (key == "ip")   return node.ip;
    if (key == "port") return std::to_string(node.port);
    return "";
}
} // namespace

std::string find_unknown_placeholder(const std::string& tmpl) {
    size_t pos = 0;
    while ((pos = tmpl.find("{{", pos)) != std::string::npos) {
        size_t end = tmpl.find("}}", pos + 2);
        if (end == std::string::npos) return tmpl.substr(pos);
        std::string key = tmpl.substr(pos + 2, end - pos - 2);
        bool known = false;
        for (const char* p : kPlaceholders) known = known || key == p;
        if (!known) return "{{" + key + "}}";
        pos = end + 2;
    }
    return "";
}

std::string render_template(const std::string& tmpl, const Node& node) {
    std::string out;
    out.reserve(tmpl.size());
    size_t pos = 0;
    while (true) {
        size_t start = tmpl.find("{{", pos);
        if (start == std::string::npos) break;
        size_t end = tmpl.find("}}", start + 2);
        if (end == std::string::npos) break;
        out.append(tmpl, pos, start - pos);
        out += value_for(tmpl.substr(start + 2, end - start - 2), node);
        pos = end + 2;
    }
    out.append(tmpl, pos, std::string::npos);
    return out;
}

std::string describe_action(const Runbook& rb, const Node& node) {
    if (rb.executor == ExecutorKind::Local) {
        std::string s = "local:";
        for (const auto& a : rb.argv) s += " " + render_template(a, node);
        return s;
    }
    return "ssh " + rb.ssh_user + "@" + node.ip + ": " + render_template(rb.command, node);
}
