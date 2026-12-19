#pragma once

// JSON shapes shared by the REST API and the /events stream, so a client
// can apply an event exactly like the matching REST response.

#include "core/chaos.h"
#include "core/node.h"
#include "core/remediation_engine.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>

std::string iso8601(const std::chrono::system_clock::time_point& tp);

nlohmann::json to_json(const Node& n);
nlohmann::json to_json(const Remediation& r);
nlohmann::json to_json(const RemediationEngine::Summary& s);
nlohmann::json to_json(const Experiment& e);
nlohmann::json to_json(const GameDay& g);

// Serialises without throwing: remote output can contain invalid UTF-8.
std::string dump_json(const nlohmann::json& j, int indent = -1);
