#include "api/alert_webhook.h"

#include <stdexcept>

namespace {
std::string string_at(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object() || !obj.contains(key) || !obj[key].is_string()) return "";
    return obj[key].get<std::string>();
}
} // namespace

std::vector<AlertNotice> parse_alertmanager_payload(const nlohmann::json& body) {
    if (!body.is_object() || !body.contains("alerts") || !body["alerts"].is_array()) {
        throw std::invalid_argument("expected an Alertmanager payload with an \"alerts\" array");
    }
    std::vector<AlertNotice> out;
    for (const auto& a : body["alerts"]) {
        if (!a.is_object()) continue;
        const auto labels      = a.value("labels", nlohmann::json::object());
        const auto annotations = a.value("annotations", nlohmann::json::object());

        AlertNotice n;
        n.alertname = string_at(labels, "alertname");
        if (n.alertname.empty()) continue;
        n.firing   = string_at(a, "status") != "resolved";
        n.node     = string_at(labels, "node");
        n.instance = string_at(labels, "instance");
        n.summary  = string_at(annotations, "summary");
        out.push_back(std::move(n));
    }
    return out;
}
