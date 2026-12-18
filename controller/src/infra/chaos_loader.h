#pragma once

#include "core/chaos.h"

#include <string>

// Loads chaos experiments, e.g.:
//
// {
//   "targets": ["node1", "node2"],          // or ["*"]
//   "faults": [
//     { "name": "kill-exporter", "ssh_user": "fleet",
//       "inject": "fleet-chaos kill-exporter",
//       "hypothesis": "heals", "within_seconds": 15 },
//     { "name": "cpu-burn", "ssh_user": "fleet",
//       "inject": "fleet-chaos cpu-burn {{duration}}", "revert": "fleet-chaos revert",
//       "duration_seconds": 20, "hypothesis": "stays-healthy" }
//   ]
// }
//
// {{duration}} is replaced with duration_seconds; {{node}} {{ip}} {{port}}
// are filled in per node at run time. Any error rejects the whole file.
bool load_chaos_from_json(const std::string& json_text, ChaosConfig& out, std::string& error);
bool load_chaos_from_file(const std::string& path, ChaosConfig& out, std::string& error);
