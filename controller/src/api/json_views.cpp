#include "api/json_views.h"

#include <cstdio>
#include <ctime>

using json = nlohmann::json;

// UTC with milliseconds (2026-12-19T18:49:02.418Z): recoveries take a few
// seconds, so the UI needs sub-second steps to show where the time went.
std::string iso8601(const std::chrono::system_clock::time_point& tp) {
    using namespace std::chrono;
    const auto since = tp.time_since_epoch();
    const auto secs = floor<seconds>(since);
    const auto ms = duration_cast<milliseconds>(since - secs).count();
    std::time_t t = system_clock::to_time_t(system_clock::time_point(secs));
    struct tm tm_buf{};
    gmtime_r(&t, &tm_buf);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tm_buf);
    char out[40];
    std::snprintf(out, sizeof(out), "%s.%03dZ", buf, static_cast<int>(ms));
    return out;
}

std::string dump_json(const json& j, int indent) {
    return j.dump(indent, ' ', false, json::error_handler_t::replace);
}

json to_json(const Node& n) {
    return {{"name", n.name}, {"ip", n.ip}, {"port", n.port}, {"status", to_string(n.status)}};
}

json to_json(const Remediation& r) {
    auto opt_time = [](const std::optional<Remediation::TimePoint>& t) {
        return t ? json(iso8601(*t)) : json(nullptr);
    };
    return {
        {"id", r.id},
        {"runbook", r.runbook},
        {"alert", r.alert},
        {"node", r.node},
        {"source", r.source},
        {"mode", to_string(r.mode)},
        {"state", to_string(r.state)},
        {"action", r.action},
        {"reason", r.reason},
        {"decided_by", r.decided_by},
        {"created_at", iso8601(r.created_at)},
        {"started_at", opt_time(r.started_at)},
        {"finished_at", opt_time(r.finished_at)},
        {"recovered_at", opt_time(r.recovered_at)},
        {"recovery_seconds", r.recovery_seconds ? json(*r.recovery_seconds) : json(nullptr)},
        {"exit_status", r.exit_status},
        {"output", r.output},
    };
}

json to_json(const RemediationEngine::Summary& s) {
    return {
        {"total", s.total}, {"succeeded", s.succeeded}, {"failed", s.failed},
        {"pending_approval", s.pending_approval}, {"skipped", s.skipped},
        {"dry_run", s.dry_run}, {"rejected", s.rejected}, {"recoveries", s.recoveries},
        {"avg_recovery_seconds", s.avg_recovery_seconds},
        {"last_recovery_seconds", s.last_recovery_seconds},
    };
}

json to_json(const Experiment& e) {
    auto opt_num = [](const std::optional<double>& v) { return v ? json(*v) : json(nullptr); };
    json timeline = json::array();
    for (const auto& ev : e.timeline) timeline.push_back({{"at", ev.at}, {"what", ev.what}});
    return {
        {"id", e.id},
        {"gameday_id", e.gameday_id.empty() ? json(nullptr) : json(e.gameday_id)},
        {"fault", e.fault},
        {"node", e.node.empty() ? json(nullptr) : json(e.node)},
        {"hypothesis", to_string(e.hypothesis)},
        {"state", to_string(e.state)},
        {"verdict", e.verdict},
        {"created_at", iso8601(e.created_at)},
        {"started_at", e.started_at ? json(iso8601(*e.started_at)) : json(nullptr)},
        {"finished_at", e.finished_at ? json(iso8601(*e.finished_at)) : json(nullptr)},
        {"detected_after", opt_num(e.detected_after)},
        {"fixed_after", opt_num(e.fixed_after)},
        {"healthy_after", opt_num(e.healthy_after)},
        {"remediation_id", e.remediation_id.empty() ? json(nullptr) : json(e.remediation_id)},
        {"timeline", timeline},
    };
}

json to_json(const GameDay& g) {
    return {{"id", g.id}, {"experiments", g.experiment_ids}, {"finished", g.finished},
            {"passed", g.passed}, {"failed", g.failed}, {"aborted", g.aborted},
            {"avg_heal_seconds", g.avg_heal_seconds}};
}
