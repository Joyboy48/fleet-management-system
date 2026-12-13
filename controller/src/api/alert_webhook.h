#pragma once

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

// One alert from an Alertmanager webhook notification.
struct AlertNotice {
    std::string alertname;
    bool        firing = true;  // status == "firing" (else "resolved")
    std::string node;           // labels.node, if the rule sets it
    std::string instance;       // labels.instance, usually "host:port"
    std::string summary;        // annotations.summary
};

// Parses Alertmanager's webhook payload (version 4):
//   { "version": "4", "status": "firing", "alerts": [
//       { "status": "firing", "labels": { "alertname": "...", "instance": "..." },
//         "annotations": { "summary": "..." } } ] }
// Alerts without an alertname are dropped. Throws std::invalid_argument if
// the body has no "alerts" array.
std::vector<AlertNotice> parse_alertmanager_payload(const nlohmann::json& body);
