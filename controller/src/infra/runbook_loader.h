#pragma once

#include "core/runbook.h"

#include <string>

// Loads runbooks from a JSON file:
//
// {
//   "global_max_per_hour": 20,
//   "defaults": { "mode": "approve", "timeout_seconds": 60,
//                 "cooldown_seconds": 300, "max_attempts_per_hour": 3 },
//   "runbooks": [
//     { "name": "restart-exporter", "alert": "NodeDown", "mode": "auto",
//       "executor": "local", "argv": ["docker", "restart", "{{node}}"] },
//     { "name": "clean-disk", "alert": "DiskAlmostFull",
//       "executor": "ssh", "ssh_user": "fleet", "command": "..." }
//   ]
// }
//
// Everything is validated up front; a bad file is an error, not a warning,
// because a half-loaded runbook set would silently not heal things.
bool load_runbooks_from_json(const std::string& json_text, RunbookSet& out, std::string& error);
bool load_runbooks_from_file(const std::string& path, RunbookSet& out, std::string& error);
