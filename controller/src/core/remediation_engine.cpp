#include "core/remediation_engine.h"

#include <algorithm>
#include <cstdio>
#include <numeric>

using namespace std::chrono;

const char* to_string(RemediationState s) {
    switch (s) {
        case RemediationState::PendingApproval: return "pending_approval";
        case RemediationState::Queued:          return "queued";
        case RemediationState::Running:         return "running";
        case RemediationState::Succeeded:       return "succeeded";
        case RemediationState::Failed:          return "failed";
        case RemediationState::DryRun:          return "dry_run";
        case RemediationState::Skipped:         return "skipped";
        case RemediationState::Rejected:        return "rejected";
    }
    return "unknown";
}

bool is_active(RemediationState s) {
    return s == RemediationState::PendingApproval || s == RemediationState::Queued ||
           s == RemediationState::Running;
}

bool is_terminal(RemediationState s) { return !is_active(s); }

namespace {
constexpr size_t kMaxOutput = 4096;

std::string incident_key(const std::string& alert, const std::string& node) {
    return alert + "|" + node;
}

bool executed(const Remediation& r) {
    return r.started_at.has_value() || r.state == RemediationState::Queued;
}
} // namespace

RemediationEngine::RemediationEngine(NodeRegistry& registry, RunbookSet runbooks,
                                     Executor executor, NowFn now)
    : registry_(registry),
      runbooks_(std::move(runbooks)),
      executor_(std::move(executor)),
      now_(std::move(now)) {}

RemediationEngine::~RemediationEngine() { stop(); }

void RemediationEngine::on_change(Listener cb) { listener_ = std::move(cb); }

void RemediationEngine::start() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_.joinable()) return;
    stopping_ = false;
    worker_ = std::thread(&RemediationEngine::worker_loop, this);
}

void RemediationEngine::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void RemediationEngine::worker_loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stopping_) {
        if (queue_.empty()) {
            cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            continue;
        }
        lock.unlock();
        run_next();
        lock.lock();
    }
}

void RemediationEngine::notify(const std::vector<std::pair<Remediation, Change>>& changed) {
    if (!listener_) return;
    for (const auto& [r, kind] : changed) listener_(r, kind);
}

Remediation* RemediationEngine::find_locked(const std::string& id) {
    for (auto& r : history_) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

Remediation& RemediationEngine::create_locked(const Runbook& rb, const Signal& s, const Node& node,
                                              RemediationState state, const std::string& reason) {
    char id[32];
    std::snprintf(id, sizeof(id), "r-%06llu", static_cast<unsigned long long>(next_id_++));

    Remediation r;
    r.id         = id;
    r.runbook    = rb.name;
    r.alert      = s.alert;
    r.node       = node.name;
    r.source     = s.source;
    r.mode       = rb.mode;
    r.state      = state;
    r.action     = describe_action(rb, node);
    r.reason     = reason;
    r.created_at = now_();
    if (is_terminal(state)) r.finished_at = r.created_at;

    history_.push_back(std::move(r));
    trim_history_locked();
    return history_.back();
}

void RemediationEngine::trim_history_locked() {
    // Drop the oldest finished records; never drop active ones.
    for (auto it = history_.begin(); history_.size() > kMaxHistory && it != history_.end();) {
        it = is_terminal(it->state) ? history_.erase(it) : std::next(it);
    }
}

std::optional<std::string>
RemediationEngine::guardrail_locked(const Runbook& rb, const std::string& node,
                                    Clock::time_point now) const {
    const auto hour_ago = now - hours(1);
    int attempts_for_node = 0, attempts_global = 0;
    std::optional<Clock::time_point> last_for_node;

    for (const auto& r : history_) {
        bool same = r.runbook == rb.name && r.node == node;
        bool recent_exec = executed(r) && r.started_at.value_or(r.created_at) >= hour_ago;
        if (recent_exec) {
            ++attempts_global;
            if (same) ++attempts_for_node;
        }
        if (same && r.state != RemediationState::Skipped) last_for_node = r.created_at;
    }

    if (attempts_for_node >= rb.max_attempts_per_hour) {
        return "max attempts reached (" + std::to_string(rb.max_attempts_per_hour) +
               "/hour) for this node: needs a human";
    }
    if (attempts_global >= runbooks_.global_max_per_hour) {
        return "circuit breaker open: " + std::to_string(runbooks_.global_max_per_hour) +
               " remediations in the last hour across the fleet";
    }
    if (last_for_node) {
        auto since = duration_cast<seconds>(now - *last_for_node).count();
        if (since < rb.cooldown_sec) {
            return "cooldown: last run " + std::to_string(since) + "s ago (cooldown " +
                   std::to_string(rb.cooldown_sec) + "s)";
        }
    }
    return std::nullopt;
}

double RemediationEngine::cooldown_remaining(const std::string& node) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = now_();
    double left = 0;
    // Same rule as guardrail_locked: the last non-skipped remediation starts the cooldown.
    for (const auto& r : history_) {
        if (r.node != node || r.state == RemediationState::Skipped) continue;
        for (const auto& rb : runbooks_.runbooks) {
            if (rb.name != r.runbook) continue;
            const double since = duration<double>(now - r.created_at).count();
            left = std::max(left, rb.cooldown_sec - since);
        }
    }
    return left;
}

RemediationEngine::Outcome RemediationEngine::handle(const Signal& s) {
    Outcome out;
    std::vector<std::pair<Remediation, Change>> changed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = now_();
        const std::string key = incident_key(s.alert, s.node);

        if (!s.firing) {
            auto it = incidents_.find(key);
            if (it == incidents_.end()) {
                out.reason = "no open incident";
                return out;
            }
            double secs = duration<double>(now - it->second.opened_at).count();
            if (Remediation* r = find_locked(it->second.remediation_id)) {
                r->recovered_at     = now;
                r->recovery_seconds = secs;
                // Only count it as self-healed if our fix actually ran and
                // worked. If it is still running, run_next() counts it when
                // it finishes successfully.
                if (r->state == RemediationState::Succeeded) {
                    count_recovery_locked(secs);
                    changed.push_back({*r, Change::Recovered});
                }
            }
            // The problem is gone: a fix that hasn't started must not run
            // later (e.g. someone approving a stale disk cleanup hours after).
            if (const Runbook* rb = runbooks_.for_alert(s.alert)) {
                for (auto& r : history_) {
                    if (r.runbook == rb->name && r.node == s.node &&
                        (r.state == RemediationState::PendingApproval || r.state == RemediationState::Queued)) {
                        r.state       = RemediationState::Skipped;
                        r.reason      = "alert resolved before it ran";
                        r.finished_at = now;
                        changed.push_back({r, Change::StateChanged});
                    }
                }
            }
            incidents_.erase(it);
            out.kind = Outcome::Kind::Resolved;
        } else {
            const Runbook* rb = runbooks_.for_alert(s.alert);
            if (!rb) {
                out.reason = "no runbook for alert " + s.alert;
                return out;
            }
            auto node = registry_.find(s.node);
            if (!node) {
                out.reason = "node is not registered: " + s.node;
                return out;
            }

            // Keep the original start time if the alert re-fires, so recovery
            // time measures the whole incident.
            auto& incident = incidents_.try_emplace(key, Incident{now, ""}).first->second;

            for (const auto& r : history_) {
                if (r.runbook == rb->name && r.node == node->name && is_active(r.state)) {
                    out.reason = "already in progress: " + r.id;
                    return out;
                }
            }

            Remediation* created = nullptr;
            if (auto blocked = guardrail_locked(*rb, node->name, now)) {
                created = &create_locked(*rb, s, *node, RemediationState::Skipped, *blocked);
            } else if (rb->mode == RemediationMode::DryRun) {
                created = &create_locked(*rb, s, *node, RemediationState::DryRun, "dry-run: nothing executed");
            } else if (rb->mode == RemediationMode::Approve) {
                created = &create_locked(*rb, s, *node, RemediationState::PendingApproval, "");
            } else {
                created = &create_locked(*rb, s, *node, RemediationState::Queued, "");
                queue_.push_back(created->id);
            }
            // The incident tracks the remediation that is actually fixing it.
            // A Skipped or DryRun record must not replace a real fix, or a
            // successful self-heal would go uncounted at recovery time.
            const bool acts = created->state == RemediationState::Queued ||
                              created->state == RemediationState::PendingApproval;
            if (acts || incident.remediation_id.empty()) incident.remediation_id = created->id;

            out.kind           = Outcome::Kind::Created;
            out.remediation_id = created->id;
            changed.push_back({*created, Change::StateChanged});
        }
    }
    cv_.notify_all();
    notify(changed);
    return out;
}

void RemediationEngine::count_recovery_locked(double seconds) {
    recoveries_.push_back(seconds);
    if (recoveries_.size() > kMaxHistory) recoveries_.erase(recoveries_.begin());
}

RemediationEngine::Decision RemediationEngine::approve(const std::string& id, const std::string& actor) {
    Remediation copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Remediation* r = find_locked(id);
        if (!r) return Decision::NotFound;
        if (r->state != RemediationState::PendingApproval) return Decision::NotPending;
        r->state      = RemediationState::Queued;
        r->decided_by = actor;
        queue_.push_back(r->id);
        copy = *r;
    }
    cv_.notify_all();
    notify({{copy, Change::StateChanged}});
    return Decision::Ok;
}

RemediationEngine::Decision RemediationEngine::reject(const std::string& id, const std::string& actor,
                                                      const std::string& reason) {
    Remediation copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Remediation* r = find_locked(id);
        if (!r) return Decision::NotFound;
        if (r->state != RemediationState::PendingApproval) return Decision::NotPending;
        r->state       = RemediationState::Rejected;
        r->decided_by  = actor;
        r->reason      = reason.empty() ? "rejected by operator" : reason;
        r->finished_at = now_();
        copy = *r;
    }
    notify({{copy, Change::StateChanged}});
    return Decision::Ok;
}

bool RemediationEngine::run_next() {
    std::string id;
    const Runbook* rb = nullptr;
    std::optional<Node> node;
    Remediation copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (queue_.empty()) return false;
        id = queue_.front();
        queue_.pop_front();
        Remediation* r = find_locked(id);
        if (!r || r->state != RemediationState::Queued) return true;

        rb   = runbooks_.for_alert(r->alert);
        node = registry_.find(r->node);
        r->started_at = now_();
        if (!rb || !node) {
            r->state       = RemediationState::Failed;
            r->reason      = !rb ? "runbook no longer exists" : "node is no longer registered";
            r->finished_at = r->started_at;
        } else {
            r->state = RemediationState::Running;
        }
        copy = *r;
    }
    notify({{copy, Change::StateChanged}});
    if (copy.state != RemediationState::Running) return true;

    ActionResult result;
    try {
        result = executor_(*rb, *node);
    } catch (const std::exception& e) {
        result.error = std::string("executor threw: ") + e.what();
    }

    std::vector<std::pair<Remediation, Change>> changed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        Remediation* r = find_locked(id);
        if (!r) return true;
        r->finished_at = now_();
        r->exit_status = result.exit_status;
        r->output      = result.output.substr(0, kMaxOutput);
        r->state       = result.ok ? RemediationState::Succeeded : RemediationState::Failed;
        if (!result.ok) {
            r->reason = !result.error.empty() ? result.error
                      : result.timed_out      ? "timed out"
                      : "exit status " + std::to_string(result.exit_status);
        }
        changed.push_back({*r, Change::StateChanged});
        // The node may have recovered while the fix was still running.
        if (r->state == RemediationState::Succeeded && r->recovery_seconds) {
            count_recovery_locked(*r->recovery_seconds);
            changed.push_back({*r, Change::Recovered});
        }
    }
    notify(changed);
    return true;
}

std::vector<Remediation> RemediationEngine::recent(size_t limit) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Remediation> out;
    for (auto it = history_.rbegin(); it != history_.rend() && out.size() < limit; ++it) {
        out.push_back(*it);
    }
    return out;
}

std::optional<Remediation> RemediationEngine::get(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& r : history_) {
        if (r.id == id) return r;
    }
    return std::nullopt;
}

RemediationEngine::Summary RemediationEngine::summary() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Summary s;
    for (const auto& r : history_) {
        ++s.total;
        switch (r.state) {
            case RemediationState::Succeeded:       ++s.succeeded; break;
            case RemediationState::Failed:          ++s.failed; break;
            case RemediationState::PendingApproval: ++s.pending_approval; break;
            case RemediationState::Skipped:         ++s.skipped; break;
            case RemediationState::DryRun:          ++s.dry_run; break;
            case RemediationState::Rejected:        ++s.rejected; break;
            default: break;
        }
    }
    s.recoveries = static_cast<int>(recoveries_.size());
    if (!recoveries_.empty()) {
        s.avg_recovery_seconds  = std::accumulate(recoveries_.begin(), recoveries_.end(), 0.0) /
                                  static_cast<double>(recoveries_.size());
        s.last_recovery_seconds = recoveries_.back();
    }
    return s;
}
