#pragma once

#include "core/node_registry.h"
#include "core/runbook.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Something is wrong (or fixed) on a node.
struct Signal {
    std::string alert;      // e.g. "NodeDown", "DiskAlmostFull"
    std::string node;       // registered node name
    bool        firing = true;
    std::string source;     // "health-monitor" | "alertmanager"
    std::string summary;
};

enum class RemediationState {
    PendingApproval, Queued, Running, Succeeded, Failed, DryRun, Skipped, Rejected,
};
const char* to_string(RemediationState s);
bool is_active(RemediationState s);     // PendingApproval / Queued / Running
bool is_terminal(RemediationState s);

struct Remediation {
    using TimePoint = std::chrono::system_clock::time_point;

    std::string      id;
    std::string      runbook;
    std::string      alert;
    std::string      node;
    std::string      source;
    RemediationMode  mode  = RemediationMode::Auto;
    RemediationState state = RemediationState::Queued;
    std::string      action;        // what runs / would run
    std::string      reason;        // why skipped / rejected / failed
    std::string      decided_by;    // approver or rejecter

    TimePoint created_at{};
    std::optional<TimePoint> started_at, finished_at, recovered_at;
    std::optional<double>    recovery_seconds;  // alert first seen -> node healthy again

    int         exit_status = -1;
    std::string output;
};

// Turns signals into remediations, with guardrails:
//   * one active remediation per (runbook, node)
//   * cooldown between runs for the same (runbook, node)
//   * max attempts per hour per (runbook, node), then stop: needs a human
//   * global circuit breaker: max executions per hour across the fleet
// Actions run on one worker thread, so the API never blocks on them.
class RemediationEngine {
public:
    using Clock    = std::chrono::system_clock;
    using NowFn    = std::function<Clock::time_point()>;
    using Executor = std::function<ActionResult(const Runbook&, const Node&)>;

    enum class Change {
        StateChanged,  // emitted once per state transition
        Recovered,     // emitted once, when a SUCCEEDED fix is followed by recovery
    };
    using Listener = std::function<void(const Remediation&, Change)>;

    RemediationEngine(NodeRegistry& registry, RunbookSet runbooks, Executor executor,
                      NowFn now = [] { return Clock::now(); });
    ~RemediationEngine();

    RemediationEngine(const RemediationEngine&) = delete;
    RemediationEngine& operator=(const RemediationEngine&) = delete;

    // Called (outside the engine lock) whenever a remediation changes state.
    void on_change(Listener cb);

    void start();   // worker thread
    void stop();

    struct Outcome {
        enum class Kind { Created, Ignored, Resolved } kind = Kind::Ignored;
        std::string remediation_id;  // when Created
        std::string reason;          // when Ignored
    };
    Outcome handle(const Signal& signal);

    enum class Decision { Ok, NotFound, NotPending };
    Decision approve(const std::string& id, const std::string& actor);
    Decision reject(const std::string& id, const std::string& actor, const std::string& reason = "");

    // Runs the next queued remediation, if any. The worker loop uses this;
    // tests call it directly without start().
    bool run_next();

    std::vector<Remediation>   recent(size_t limit) const;  // newest first
    std::optional<Remediation> get(const std::string& id) const;
    const RunbookSet&          runbooks() const { return runbooks_; }

    // Seconds until no runbook is in cooldown for this node (0 = a fix could run now).
    double cooldown_remaining(const std::string& node) const;

    struct Summary {
        int total = 0, succeeded = 0, failed = 0, pending_approval = 0;
        int skipped = 0, dry_run = 0, rejected = 0;
        int recoveries = 0;
        double avg_recovery_seconds  = 0;
        double last_recovery_seconds = 0;
    };
    Summary summary() const;

    static constexpr size_t kMaxHistory = 500;

private:
    struct Incident {
        Clock::time_point opened_at;
        std::string       remediation_id;  // latest one created for it
    };

    Remediation& create_locked(const Runbook& rb, const Signal& s, const Node& node,
                               RemediationState state, const std::string& reason);
    Remediation* find_locked(const std::string& id);
    std::optional<std::string> guardrail_locked(const Runbook& rb, const std::string& node,
                                                Clock::time_point now) const;
    void trim_history_locked();
    void count_recovery_locked(double seconds);
    void notify(const std::vector<std::pair<Remediation, Change>>& changed);
    void worker_loop();

    NodeRegistry& registry_;
    RunbookSet    runbooks_;
    Executor      executor_;
    NowFn         now_;
    Listener      listener_;

    mutable std::mutex       mutex_;
    std::deque<Remediation>  history_;          // oldest first
    std::deque<std::string>  queue_;            // ids waiting to run
    std::map<std::string, Incident> incidents_; // key: alert|node
    std::vector<double>      recoveries_;
    uint64_t                 next_id_ = 1;

    std::thread             worker_;
    std::condition_variable cv_;
    bool                    stopping_ = false;
};
