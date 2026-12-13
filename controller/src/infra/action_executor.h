#pragma once

#include "app/config.h"
#include "core/runbook.h"

#include <cstddef>
#include <string>
#include <vector>

// Runs `argv` directly with fork/execvp: no shell, so arguments can't be
// reinterpreted. stdout and stderr are captured together (capped at
// max_output). On timeout the whole process group is killed.
ActionResult run_local_command(const std::vector<std::string>& argv, int timeout_sec,
                               size_t max_output = 64 * 1024);

// Executes runbook actions: Local via run_local_command, Ssh via the SSH
// executor with the controller's SSH settings (host key policy, key path).
class ActionExecutor {
public:
    explicit ActionExecutor(const Config& cfg) : cfg_(cfg) {}
    ActionResult run(const Runbook& rb, const Node& node) const;

private:
    const Config& cfg_;
};
