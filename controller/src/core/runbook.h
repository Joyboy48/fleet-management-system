#pragma once

#include "core/node.h"

#include <string>
#include <vector>

// How a runbook is allowed to act when its alert fires.
enum class RemediationMode {
    Auto,     // run immediately (subject to guardrails)
    Approve,  // wait for a human to approve via the API / dashboard
    DryRun,   // record what would have run, run nothing
};

// Where the action runs.
enum class ExecutorKind {
    Local,  // on the controller host, argv exec'd directly (no shell)
    Ssh,    // on the node over SSH (host key verified, key auth)
};

const char* to_string(RemediationMode m);
const char* to_string(ExecutorKind k);

// A fix for one alert, defined by the operator on the controller. Alerts
// only choose WHICH runbook runs; they never supply commands.
struct Runbook {
    std::string     name;
    std::string     alert;          // alertname this runbook handles
    std::string     description;
    RemediationMode mode     = RemediationMode::Approve;
    ExecutorKind    executor = ExecutorKind::Ssh;

    std::vector<std::string> argv; // Local: program + args, templated
    std::string command;            // Ssh: shell command, templated
    std::string ssh_user;
    int         ssh_port = 22;

    int timeout_sec           = 60;
    int cooldown_sec          = 300;  // min gap between runs for the same node
    int max_attempts_per_hour = 3;    // then stop and leave it to a human
};

struct RunbookSet {
    std::vector<Runbook> runbooks;
    int global_max_per_hour = 20;     // circuit breaker across the whole fleet

    const Runbook* for_alert(const std::string& alert) const;
};

// Result of running a runbook's action.
struct ActionResult {
    bool        ok          = false;  // ran and exited 0
    int         exit_status = -1;
    bool        timed_out   = false;
    std::string output;               // stdout + stderr, capped
    std::string error;                // why it couldn't run / failed
};

// Placeholders allowed in argv / command. Values come from the registry,
// where they were validated, so they contain no shell metacharacters.
//   {{node}}  node name     {{ip}}  node host     {{port}}  exporter port
std::string render_template(const std::string& tmpl, const Node& node);

// Empty string if every {{...}} in `tmpl` is a known placeholder,
// otherwise the first unknown one.
std::string find_unknown_placeholder(const std::string& tmpl);

// Human-readable description of what the runbook will run on `node`.
std::string describe_action(const Runbook& rb, const Node& node);
