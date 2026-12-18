#pragma once

#include "core/node_registry.h"
#include "core/remediation_engine.h"
#include "core/runbook.h"

#include <atomic>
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

// Chaos engineering: break a node on purpose, then check a hypothesis about
// how the fleet reacts. Faults are defined by the operator in a config file
// (like runbooks); the API only picks which fault runs, never what it runs.

enum class Hypothesis {
    Heals,          // the node goes down and self-healing brings it back within N s
    StaysHealthy,   // the node keeps passing health checks while the fault runs
};
const char* to_string(Hypothesis h);

struct ChaosFault {
    std::string name;
    std::string description;
    std::string inject;     // SSH command; {{node}} {{ip}} {{port}} allowed
    std::string revert;     // optional; always run at the end (also on abort)
    std::string ssh_user;
    int         ssh_port     = 22;
    int         duration_sec = 30;   // how long the fault lasts (node side reverts itself)
    Hypothesis  hypothesis   = Hypothesis::Heals;
    int         within_sec   = 30;   // Heals: deadline to be healthy again
};

struct ChaosConfig {
    std::vector<ChaosFault>  faults;
    std::vector<std::string> targets;      // node names allowed to be broken
    bool                     all_targets = false;  // "*"

    const ChaosFault* find(const std::string& name) const;
    bool is_target(const std::string& node) const;
};

enum class ExperimentState { Pending, Running, Passed, Failed, Aborted };
const char* to_string(ExperimentState s);
bool is_finished(ExperimentState s);

struct Experiment {
    using TimePoint = std::chrono::system_clock::time_point;
    struct Event {
        double      at;     // seconds after injection (negative = before)
        std::string what;
    };

    std::string     id;            // "x-000001"
    std::string     gameday_id;    // empty for a single experiment
    std::string     fault;
    std::string     node;          // empty until a target is picked
    Hypothesis      hypothesis = Hypothesis::Heals;
    ExperimentState state      = ExperimentState::Pending;
    std::string     verdict;       // why it passed / failed

    TimePoint                created_at{};
    std::optional<TimePoint> started_at, finished_at;
    std::optional<double>    detected_after;  // seconds after injection
    std::optional<double>    fixed_after;
    std::optional<double>    healthy_after;
    std::string              remediation_id;
    std::vector<Event>       timeline;
};

struct GameDay {
    std::string              id;      // "g-0001"
    std::vector<std::string> experiment_ids;
    bool                     finished = false;
    int passed = 0, failed = 0, aborted = 0;
    double avg_heal_seconds = 0;      // over passed Heals experiments
};

class ChaosEngine {
public:
    using Clock    = std::chrono::system_clock;
    using NowFn    = std::function<Clock::time_point()>;
    using SleepFn  = std::function<void(std::chrono::milliseconds)>;
    using Executor = std::function<ActionResult(const Runbook&, const Node&)>;
    using Listener = std::function<void(const Experiment&)>;

    ChaosEngine(NodeRegistry& registry, RemediationEngine& remediation, ChaosConfig config,
                Executor executor, NowFn now = [] { return Clock::now(); },
                SleepFn sleep = [](std::chrono::milliseconds d) { std::this_thread::sleep_for(d); });
    ~ChaosEngine();

    ChaosEngine(const ChaosEngine&) = delete;
    ChaosEngine& operator=(const ChaosEngine&) = delete;

    void on_change(Listener cb);   // called outside the lock on every change
    void start();
    void stop();                   // aborts what is running (and reverts it)

    enum class Status { Started, Busy, UnknownFault, NotATarget, NodeNotUp, NoHealthyTarget };
    struct StartResult {
        Status      status = Status::Busy;
        std::string id;       // experiment or game day id
        std::string reason;
    };
    // Queue one experiment. Empty node = pick the least recently disturbed
    // healthy target when it starts.
    StartResult run(const std::string& fault, const std::string& node = "");
    // Queue every fault once, each on the least recently disturbed target.
    StartResult gameday();
    // Stop the running experiment (its revert still runs) and drop the queue.
    bool abort();

    // Runs the next queued experiment to completion. The worker loop uses
    // this; tests call it directly.
    bool run_next();

    std::vector<Experiment>   recent(size_t limit) const;   // newest first
    std::optional<Experiment> get(const std::string& id) const;
    std::optional<GameDay>    last_gameday() const;
    bool                      busy() const;
    const ChaosConfig&        config() const { return config_; }

    static constexpr size_t kMaxHistory = 200;
    static constexpr std::chrono::milliseconds kPoll{250};
    static constexpr double kMaxCooldownWait = 600;   // seconds

private:
    Experiment& create_locked(const std::string& fault, const std::string& node, const std::string& gameday);
    Experiment* find_locked(const std::string& id);
    std::optional<Node> pick_target_locked() const;
    void execute(const std::string& id);
    void finish_gameday_locked(const std::string& gameday_id);
    void update(const std::string& id, const std::function<void(Experiment&)>& fn);
    ActionResult ssh(const ChaosFault& f, const std::string& command, const Node& node);
    void worker_loop();

    NodeRegistry&      registry_;
    RemediationEngine& remediation_;
    ChaosConfig        config_;
    Executor           executor_;
    NowFn              now_;
    SleepFn            sleep_;
    Listener           listener_;

    mutable std::mutex      mutex_;
    std::deque<Experiment>  history_;     // oldest first
    std::deque<std::string> queue_;       // pending experiment ids
    std::string             running_;     // id of the running experiment
    std::map<std::string, Clock::time_point> last_disturbed_;  // node -> last experiment
    std::deque<GameDay>     gamedays_;
    uint64_t                next_id_ = 1, next_gameday_ = 1;
    std::atomic<bool>       abort_{false};

    std::thread             worker_;
    std::condition_variable cv_;
    bool                    stopping_ = false;
};
