#include "core/chaos.h"

#include <algorithm>
#include <cstdio>
#include <set>

using namespace std::chrono;

const char* to_string(Hypothesis h) {
    return h == Hypothesis::Heals ? "heals" : "stays-healthy";
}

const char* to_string(ExperimentState s) {
    switch (s) {
        case ExperimentState::Pending: return "pending";
        case ExperimentState::Running: return "running";
        case ExperimentState::Passed:  return "passed";
        case ExperimentState::Failed:  return "failed";
        case ExperimentState::Aborted: return "aborted";
    }
    return "unknown";
}

bool is_finished(ExperimentState s) {
    return s == ExperimentState::Passed || s == ExperimentState::Failed || s == ExperimentState::Aborted;
}

const ChaosFault* ChaosConfig::find(const std::string& name) const {
    for (const auto& f : faults) {
        if (f.name == name) return &f;
    }
    return nullptr;
}

bool ChaosConfig::is_target(const std::string& node) const {
    return all_targets || std::find(targets.begin(), targets.end(), node) != targets.end();
}

namespace {

std::string make_id(const char* prefix, uint64_t n, int width) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s-%0*llu", prefix, width, static_cast<unsigned long long>(n));
    return buf;
}

std::string secs(double s) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1fs", s);
    return buf;
}

} // namespace

ChaosEngine::ChaosEngine(NodeRegistry& registry, RemediationEngine& remediation, ChaosConfig config,
                         Executor executor, NowFn now, SleepFn sleep)
    : registry_(registry),
      remediation_(remediation),
      config_(std::move(config)),
      executor_(std::move(executor)),
      now_(std::move(now)),
      sleep_(std::move(sleep)) {}

ChaosEngine::~ChaosEngine() { stop(); }

void ChaosEngine::on_change(Listener cb) { listener_ = std::move(cb); }

void ChaosEngine::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_.joinable()) return;
    stopping_ = false;
    worker_ = std::thread(&ChaosEngine::worker_loop, this);
}

void ChaosEngine::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    abort_ = true;   // the running experiment ends quickly and still reverts
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void ChaosEngine::worker_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        if (stopping_) return;
        lock.unlock();
        run_next();
        lock.lock();
    }
}

Experiment& ChaosEngine::create_locked(const std::string& fault, const std::string& node,
                                       const std::string& gameday) {
    Experiment e;
    e.id         = make_id("x", next_id_++, 6);
    e.gameday_id = gameday;
    e.fault      = fault;
    e.node       = node;
    e.hypothesis = config_.find(fault)->hypothesis;
    e.created_at = now_();
    while (history_.size() >= kMaxHistory && is_finished(history_.front().state)) history_.pop_front();
    history_.push_back(std::move(e));
    return history_.back();
}

Experiment* ChaosEngine::find_locked(const std::string& id) {
    for (auto& e : history_) {
        if (e.id == id) return &e;
    }
    return nullptr;
}

// The healthy target that was disturbed longest ago, by an experiment or by
// a remediation, preferring nodes outside any remediation cooldown (a fault
// there would only show the cooldown, not whether self-healing works). If
// every target is cooling down, the one that is free soonest.
std::optional<Node> ChaosEngine::pick_target_locked() const {
    const auto rems = remediation_.recent(RemediationEngine::kMaxHistory);
    std::optional<Node> best;
    Clock::time_point best_t{};
    double best_cool = 0;
    for (const auto& n : registry_.snapshot()) {
        if (!config_.is_target(n.name) || n.status != NodeStatus::Up) continue;
        Clock::time_point t = Clock::time_point::min();
        if (auto it = last_disturbed_.find(n.name); it != last_disturbed_.end()) t = std::max(t, it->second);
        for (const auto& r : rems) {   // newest first
            if (r.node == n.name) {
                t = std::max(t, r.created_at);
                break;
            }
        }
        const double cool = remediation_.cooldown_remaining(n.name);
        const bool better = !best || (cool <= 0 && best_cool > 0) ||
                            (cool <= 0 && best_cool <= 0 && t < best_t) ||
                            (cool > 0 && best_cool > 0 && cool < best_cool);
        if (better) {
            best      = n;
            best_t    = t;
            best_cool = cool;
        }
    }
    return best;
}

ChaosEngine::StartResult ChaosEngine::run(const std::string& fault, const std::string& node) {
    StartResult out;
    Experiment copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_.empty() || !queue_.empty()) {
            out.reason = "an experiment is already running";
            return out;
        }
        if (!config_.find(fault)) {
            out.status = Status::UnknownFault;
            out.reason = "unknown fault: " + fault;
            return out;
        }
        if (!node.empty()) {
            if (!config_.is_target(node)) {
                out.status = Status::NotATarget;
                out.reason = node + " is not a chaos target";
                return out;
            }
            auto n = registry_.find(node);
            if (!n) {
                out.status = Status::NotATarget;
                out.reason = "node is not registered: " + node;
                return out;
            }
            if (n->status != NodeStatus::Up) {
                out.status = Status::NodeNotUp;
                out.reason = "steady state not met: " + node + " is " + to_string(n->status);
                return out;
            }
        } else if (!pick_target_locked()) {
            out.status = Status::NoHealthyTarget;
            out.reason = "no healthy chaos target";
            return out;
        }
        abort_ = false;
        Experiment& e = create_locked(fault, node, "");
        queue_.push_back(e.id);
        copy       = e;
        out.status = Status::Started;
        out.id     = e.id;
    }
    cv_.notify_all();
    if (listener_) listener_(copy);
    return out;
}

ChaosEngine::StartResult ChaosEngine::gameday() {
    StartResult out;
    std::vector<Experiment> created;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_.empty() || !queue_.empty()) {
            out.reason = "an experiment is already running";
            return out;
        }
        if (config_.faults.empty()) {
            out.status = Status::UnknownFault;
            out.reason = "no faults configured";
            return out;
        }
        if (!pick_target_locked()) {
            out.status = Status::NoHealthyTarget;
            out.reason = "no healthy chaos target";
            return out;
        }
        abort_ = false;
        GameDay g;
        g.id = make_id("g", next_gameday_++, 4);
        for (const auto& f : config_.faults) {
            Experiment& e = create_locked(f.name, "", g.id);
            queue_.push_back(e.id);
            g.experiment_ids.push_back(e.id);
            created.push_back(e);
        }
        gamedays_.push_back(g);
        if (gamedays_.size() > 20) gamedays_.pop_front();
        out.status = Status::Started;
        out.id     = g.id;
    }
    cv_.notify_all();
    if (listener_) {
        for (const auto& e : created) listener_(e);
    }
    return out;
}

bool ChaosEngine::abort() {
    std::vector<Experiment> changed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_.empty() && queue_.empty()) return false;
        abort_ = true;
        for (const auto& id : queue_) {
            if (Experiment* e = find_locked(id)) {
                e->state       = ExperimentState::Aborted;
                e->verdict     = "aborted before it started";
                e->finished_at = now_();
                changed.push_back(*e);
            }
        }
        queue_.clear();
        for (const auto& e : changed) finish_gameday_locked(e.gameday_id);
    }
    if (listener_) {
        for (const auto& e : changed) listener_(e);
    }
    return true;
}

bool ChaosEngine::run_next() {
    std::string id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return false;
        id = queue_.front();
        queue_.pop_front();
        Experiment* e = find_locked(id);
        if (!e || e->state != ExperimentState::Pending) return true;
        running_ = id;
    }
    execute(id);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_.clear();
    }
    return true;
}

void ChaosEngine::update(const std::string& id, const std::function<void(Experiment&)>& fn) {
    Experiment copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Experiment* e = find_locked(id);
        if (!e) return;
        fn(*e);
        copy = *e;
    }
    if (listener_) listener_(copy);
}

ActionResult ChaosEngine::ssh(const ChaosFault& f, const std::string& command, const Node& node) {
    Runbook rb;
    rb.name        = "chaos:" + f.name;
    rb.executor    = ExecutorKind::Ssh;
    rb.command     = command;
    rb.ssh_user    = f.ssh_user;
    rb.ssh_port    = f.ssh_port;
    rb.timeout_sec = 30;
    try {
        return executor_(rb, node);
    } catch (const std::exception& e) {
        ActionResult r;
        r.error = std::string("executor threw: ") + e.what();
        return r;
    }
}

void ChaosEngine::finish_gameday_locked(const std::string& gameday_id) {
    if (gameday_id.empty()) return;
    for (auto& g : gamedays_) {
        if (g.id != gameday_id) continue;
        int passed = 0, failed = 0, aborted = 0, healed = 0;
        double heal_total = 0;
        for (const auto& id : g.experiment_ids) {
            const Experiment* e = find_locked(id);
            if (!e) continue;
            if (!is_finished(e->state)) return;   // still going
            if (e->state == ExperimentState::Passed) ++passed;
            if (e->state == ExperimentState::Failed) ++failed;
            if (e->state == ExperimentState::Aborted) ++aborted;
            if (e->state == ExperimentState::Passed && e->hypothesis == Hypothesis::Heals && e->healthy_after) {
                heal_total += *e->healthy_after;
                ++healed;
            }
        }
        g.finished         = true;
        g.passed           = passed;
        g.failed           = failed;
        g.aborted          = aborted;
        g.avg_heal_seconds = healed ? heal_total / healed : 0;
        return;
    }
}

void ChaosEngine::execute(const std::string& id) {
    std::string fault_name, node_name, gameday_id;
    std::optional<Node> node;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Experiment* e = find_locked(id);
        if (!e) return;
        fault_name = e->fault;
        gameday_id = e->gameday_id;
        node       = e->node.empty() ? pick_target_locked() : registry_.find(e->node);
    }
    const ChaosFault& f = *config_.find(fault_name);

    // The last step of every experiment. The verdict, the game-day scorecard
    // and "no longer running" change under one lock, before the listener
    // runs, so it sees the engine's final state (busy() false after the last
    // experiment, the scorecard filled in), not the one just before it.
    auto finish = [&](ExperimentState state, const std::string& verdict) {
        update(id, [&](Experiment& e) {
            e.state       = state;
            e.verdict     = verdict;
            e.finished_at = now_();
            finish_gameday_locked(gameday_id);
            if (running_ == id) running_.clear();
        });
    };

    // Steady state first: never break a node that is already unhealthy.
    if (abort_) return finish(ExperimentState::Aborted, "aborted before it started");
    if (!node) return finish(ExperimentState::Failed, "steady state not met: no healthy target");

    // Let any remediation cooldown on the node expire first; otherwise the fix
    // would be skipped and the experiment would measure the guardrail instead.
    double waited = 0;
    while (remediation_.cooldown_remaining(node->name) > 0) {
        if (abort_) return finish(ExperimentState::Aborted, "aborted before it started");
        if (waited >= kMaxCooldownWait) {
            return finish(ExperimentState::Failed, "steady state not met: " + node->name + " still in remediation cooldown");
        }
        sleep_(kPoll);
        waited += duration<double>(kPoll).count();
    }
    if (waited > 0) {
        node = registry_.find(node->name);
        if (!node) return finish(ExperimentState::Failed, "node was removed while waiting");
    }
    if (node->status != NodeStatus::Up) {
        return finish(ExperimentState::Failed,
                      "steady state not met: " + node->name + " is " + to_string(node->status));
    }
    node_name = node->name;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_disturbed_[node_name] = now_();
    }
    update(id, [&](Experiment& e) {
        e.node       = node_name;
        e.state      = ExperimentState::Running;
        e.started_at = now_();
        if (waited > 0) e.timeline.push_back({0.0, "waited " + secs(waited) + " for " + node_name + "'s remediation cooldown"});
        e.timeline.push_back({0.0, "steady state OK: " + node_name + " UP"});
    });

    // Remediations that already exist for this node are not caused by us.
    std::set<std::string> before;
    for (const auto& r : remediation_.recent(RemediationEngine::kMaxHistory)) {
        if (r.node == node_name) before.insert(r.id);
    }

    const auto t0 = now_();
    auto since = [&] { return duration<double>(now_() - t0).count(); };
    auto event = [&](const std::string& what) {
        const double at = since();
        update(id, [&](Experiment& e) { e.timeline.push_back({at, what}); });
    };

    ActionResult injected = ssh(f, f.inject, *node);
    if (!injected.ok) {
        event("inject failed: " + (injected.error.empty() ? "exit status " + std::to_string(injected.exit_status)
                                                          : injected.error));
        if (!f.revert.empty()) ssh(f, f.revert, *node);
        return finish(ExperimentState::Failed, "could not inject the fault");
    }
    event("injected " + f.name);

    ExperimentState result = ExperimentState::Failed;
    std::string verdict;
    std::optional<double> detected, fixed, healthy;
    std::map<std::string, std::string> seen;   // remediation id -> state last put on the timeline
    std::string remediation_id;
    const double limit = f.hypothesis == Hypothesis::Heals ? f.within_sec : f.duration_sec;

    for (;;) {
        if (abort_) {
            result  = ExperimentState::Aborted;
            verdict = "aborted by operator";
            break;
        }
        const double at = since();
        auto n = registry_.find(node_name);
        if (!n) {
            verdict = "node was removed during the experiment";
            break;
        }

        if (f.hypothesis == Hypothesis::Heals) {
            if (!detected && n->status == NodeStatus::Down) {
                detected = at;
                event("detected: " + node_name + " DOWN");
            }
            // Every remediation for this node since injection. More than one
            // runbook can react to the same fault (a NodeDown fix and a
            // dry-run diagnostic, say), so judge them together: fixed if any
            // succeeded, still in flight if any is active.
            std::vector<Remediation> ours;
            for (const auto& r : remediation_.recent(50)) {   // newest first
                if (r.node == node_name && !before.count(r.id)) ours.push_back(r);
            }
            std::reverse(ours.begin(), ours.end());           // oldest first, for the timeline
            bool in_flight = false;
            const Remediation* report = nullptr;              // the one to name in a failure verdict
            for (const auto& r : ours) {
                const std::string state = to_string(r.state);
                if (seen[r.id] != state) {
                    seen[r.id] = state;
                    event("remediation " + r.id + " (" + r.runbook + "): " + state +
                          (r.reason.empty() ? "" : " - " + r.reason));
                }
                if (r.state == RemediationState::Succeeded) {
                    if (!fixed) fixed = at;
                    remediation_id = r.id;
                }
                if (is_active(r.state)) in_flight = true;
                const bool acts = r.state != RemediationState::DryRun && r.state != RemediationState::Skipped;
                if (!report || (acts && (report->state == RemediationState::DryRun ||
                                         report->state == RemediationState::Skipped))) {
                    report = &r;
                }
            }
            if (remediation_id.empty() && report) remediation_id = report->id;
            if (detected && n->status == NodeStatus::Up) {
                if (fixed) {
                    healthy = at;
                    event("healthy again");
                    result  = ExperimentState::Passed;
                    verdict = "self-healed in " + secs(at) + " (detected " + secs(*detected) + ", fixed " +
                              secs(*fixed) + ")";
                    break;
                }
                // The fix may have just restarted the service and not be
                // marked succeeded yet; only judge once it is finished.
                if (!in_flight) {
                    healthy = at;
                    event("healthy again, but not by self-healing");
                    verdict = "recovered without a successful remediation";
                    break;
                }
            }
            if (at >= limit) {
                if (!detected) {
                    verdict = "fault was not detected within " + std::to_string(f.within_sec) + "s";
                } else if (!report) {
                    verdict = "detected, but no remediation ran within " + std::to_string(f.within_sec) + "s";
                } else {
                    verdict = "not healthy within " + std::to_string(f.within_sec) + "s (remediation " +
                              report->id + " " + to_string(report->state) +
                              (report->reason.empty() ? "" : ": " + report->reason) + ")";
                }
                break;
            }
        } else {  // StaysHealthy
            if (n->status == NodeStatus::Down) {
                detected = at;
                event(node_name + " failed its health check");
                verdict = node_name + " went DOWN " + secs(at) + " into " + f.name;
                break;
            }
            if (at >= limit) {
                result  = ExperimentState::Passed;
                verdict = "stayed healthy for " + std::to_string(f.duration_sec) + "s under " + f.name;
                break;
            }
        }
        sleep_(kPoll);
    }

    // Always undo the fault, whatever the verdict (the node side also
    // reverts by itself after duration_sec, in case we never get here).
    if (!f.revert.empty()) {
        ActionResult r = ssh(f, f.revert, *node);
        event(r.ok ? "reverted" : "revert failed: " + (r.error.empty() ? "exit status " + std::to_string(r.exit_status)
                                                                     : r.error));
    }

    update(id, [&](Experiment& e) {
        e.detected_after = detected;
        e.fixed_after    = fixed;
        e.healthy_after  = healthy;
        e.remediation_id = remediation_id;
    });
    finish(result, verdict);
}

std::vector<Experiment> ChaosEngine::recent(size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Experiment> out;
    for (auto it = history_.rbegin(); it != history_.rend() && out.size() < limit; ++it) out.push_back(*it);
    return out;
}

std::optional<Experiment> ChaosEngine::get(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& e : history_) {
        if (e.id == id) return e;
    }
    return std::nullopt;
}

std::optional<GameDay> ChaosEngine::last_gameday() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (gamedays_.empty()) return std::nullopt;
    return gamedays_.back();
}

bool ChaosEngine::busy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !running_.empty() || !queue_.empty();
}
