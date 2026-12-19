#include "core/chaos.h"
#include "infra/chaos_loader.h"
#include "infra/node_store.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <set>

using namespace std::chrono_literals;
using State = ExperimentState;

namespace {

// A small simulated fleet: exporters that can die or hang, a health monitor
// that probes every 2 s of fake time, and the real remediation engine with a
// runbook that restarts the exporter. The chaos engine's sleep advances the
// fake clock and runs the simulation, so a whole experiment runs instantly.
struct ChaosFixture : ::testing::Test {
    NodeStore store;
    std::unique_ptr<NodeRegistry> reg;
    std::unique_ptr<RemediationEngine> rem;
    std::unique_ptr<ChaosEngine> chaos;

    ChaosEngine::Clock::time_point now{std::chrono::hours(1000)};
    ChaosEngine::Clock::time_point last_probe = now;
    std::map<std::string, bool> alive;     // exporter answers /metrics
    std::set<std::string> frozen;           // hung: a restart "succeeds" but doesn't help
    std::set<std::string> fragile;          // goes DOWN under cpu-burn
    std::vector<std::string> commands;      // chaos SSH commands, "node: cmd"
    bool inject_fails = false;
    RemediationMode heal_mode = RemediationMode::Auto;
    std::function<void()> on_tick;          // extra per-tick hook (e.g. abort)

    void SetUp() override {
        std::string err;
        ASSERT_TRUE(store.open(":memory:", err));
        reg = std::make_unique<NodeRegistry>(store);
        for (int i = 1; i <= 3; ++i) {
            reg->add("node" + std::to_string(i), "localhost", 9100 + i);
            alive["node" + std::to_string(i)] = true;
        }
        probe();   // UNKNOWN -> UP
    }

    void probe() {
        std::unordered_map<std::string, bool> up;
        for (const auto& n : reg->snapshot()) up[endpoint_of(n)] = alive[n.name];
        auto transitions = reg->apply_health(up);
        last_probe = now;
        if (!rem) return;   // initial probe in SetUp, before the engines exist
        for (const auto& t : transitions) {
            if (t.to == NodeStatus::Down) rem->handle({"NodeDown", t.name, true, "health-monitor", ""});
            if (t.to == NodeStatus::Up && t.from == NodeStatus::Down) {
                rem->handle({"NodeDown", t.name, false, "health-monitor", ""});
            }
        }
        while (rem->run_next()) {}
    }

    void tick(std::chrono::milliseconds d) {
        now += d;
        if (now - last_probe >= 2s) probe();
        if (on_tick) on_tick();
    }

    ChaosFault fault(const std::string& name, Hypothesis h, const std::string& inject,
                     const std::string& revert = "") {
        ChaosFault f;
        f.name         = name;
        f.ssh_user     = "fleet";
        f.inject       = inject;
        f.revert       = revert;
        f.hypothesis   = h;
        f.within_sec   = 10;
        f.duration_sec = 6;
        return f;
    }

    void make(ChaosConfig cfg = {}) {
        if (rem == nullptr) make_remediation();
        if (cfg.faults.empty()) {
            cfg.faults.push_back(fault("kill-exporter", Hypothesis::Heals, "kill"));
            cfg.faults.push_back(fault("freeze-exporter", Hypothesis::Heals, "freeze", "revert"));
            cfg.faults.push_back(fault("cpu-burn", Hypothesis::StaysHealthy, "burn", "revert"));
            cfg.all_targets = true;
        }
        chaos = std::make_unique<ChaosEngine>(
            *reg, *rem, std::move(cfg),
            [this](const Runbook& rb, const Node& n) {
                commands.push_back(n.name + ": " + rb.command);
                ActionResult r;
                r.ok = !(inject_fails && rb.command != "revert");
                r.exit_status = r.ok ? 0 : 255;
                if (!r.ok) {
                    r.error = "connection refused";
                    return r;
                }
                if (rb.command == "kill") alive[n.name] = false;
                if (rb.command == "freeze") { alive[n.name] = false; frozen.insert(n.name); }
                if (rb.command == "burn" && fragile.count(n.name)) alive[n.name] = false;
                if (rb.command == "revert") { frozen.erase(n.name); alive[n.name] = true; }
                return r;
            },
            [this] { return now; },
            [this](std::chrono::milliseconds d) { tick(d); });
    }

    void make_remediation() {
        RunbookSet set;
        Runbook rb;
        rb.name = "restart-exporter";
        rb.alert = "NodeDown";
        rb.mode = heal_mode;
        rb.executor = ExecutorKind::Ssh;
        rb.command = "fleet-start-exporter";
        rb.ssh_user = "fleet";
        rb.cooldown_sec = 10;
        rb.max_attempts_per_hour = 50;
        set.runbooks.push_back(rb);
        Runbook diag = rb;   // a second runbook that reacts to a different alert
        diag.name  = "cpu-diagnostics";
        diag.alert = "HighCpuUsage";
        diag.mode  = RemediationMode::DryRun;
        set.runbooks.push_back(diag);
        set.global_max_per_hour = 1000;
        rem = std::make_unique<RemediationEngine>(
            *reg, std::move(set),
            [this](const Runbook&, const Node& n) {
                // `pgrep` finds a hung exporter, so the restart "succeeds"
                // without helping: exactly the bug chaos is meant to find.
                if (!frozen.count(n.name)) alive[n.name] = true;
                ActionResult r;
                r.ok = true;
                r.exit_status = 0;
                return r;
            },
            [this] { return now; });
    }

    Experiment run(const std::string& fault_name, const std::string& node = "node1") {
        auto r = chaos->run(fault_name, node);
        EXPECT_EQ(r.status, ChaosEngine::Status::Started) << r.reason;
        EXPECT_TRUE(chaos->run_next());
        return *chaos->get(r.id);
    }

    static bool has_event(const Experiment& e, const std::string& needle) {
        return std::any_of(e.timeline.begin(), e.timeline.end(),
                           [&](const Experiment::Event& ev) { return ev.what.find(needle) != std::string::npos; });
    }
};

} // namespace

TEST_F(ChaosFixture, KilledExporterSelfHealsAndPasses) {
    make();
    auto e = run("kill-exporter");
    EXPECT_EQ(e.state, State::Passed) << e.verdict;
    EXPECT_EQ(e.node, "node1");
    ASSERT_TRUE(e.detected_after && e.fixed_after && e.healthy_after);
    EXPECT_LE(*e.detected_after, *e.fixed_after);
    EXPECT_LT(*e.fixed_after, *e.healthy_after);
    EXPECT_FALSE(e.remediation_id.empty());
    EXPECT_NE(e.verdict.find("self-healed"), std::string::npos);
    EXPECT_TRUE(has_event(e, "injected kill-exporter"));
    EXPECT_TRUE(has_event(e, "detected: node1 DOWN"));
    EXPECT_TRUE(has_event(e, "succeeded"));
    EXPECT_TRUE(has_event(e, "healthy again"));
    EXPECT_EQ(reg->find("node1")->status, NodeStatus::Up);
}

TEST_F(ChaosFixture, OtherRunbooksOnTheSameNodeDoNotHideTheFix) {
    // Regression: only the newest remediation used to be considered, so a
    // dry-run from another alert, created right after the real fix, made a
    // healed node look "recovered without a successful remediation".
    make();
    on_tick = [this] {
        if (reg->find("node1")->status == NodeStatus::Down) {
            rem->handle({"HighCpuUsage", "node1", true, "alertmanager", ""});
            on_tick = nullptr;
        }
    };
    auto e = run("kill-exporter");
    EXPECT_EQ(e.state, State::Passed) << e.verdict;
    EXPECT_TRUE(has_event(e, "(cpu-diagnostics): dry_run"));
    EXPECT_TRUE(has_event(e, "(restart-exporter): succeeded"));
    EXPECT_EQ(rem->get(e.remediation_id)->runbook, "restart-exporter");
}

TEST_F(ChaosFixture, FixThatDoesNotHelpFailsTheHypothesis) {
    make();
    auto e = run("freeze-exporter");
    EXPECT_EQ(e.state, State::Failed);
    EXPECT_NE(e.verdict.find("not healthy within 10s"), std::string::npos) << e.verdict;
    EXPECT_NE(e.verdict.find("succeeded"), std::string::npos) << e.verdict;   // the fix lied
    // The fault is always reverted at the end.
    EXPECT_EQ(commands.back(), "node1: revert");
    EXPECT_TRUE(has_event(e, "reverted"));
}

TEST_F(ChaosFixture, DryRunRunbookMeansTheNodeIsNotHealed) {
    heal_mode = RemediationMode::DryRun;
    make();
    auto e = run("kill-exporter");
    EXPECT_EQ(e.state, State::Failed);
    EXPECT_NE(e.verdict.find("dry_run"), std::string::npos) << e.verdict;
}

TEST_F(ChaosFixture, StaysHealthyPassesWhenTheNodeCopes) {
    make();
    auto e = run("cpu-burn");
    EXPECT_EQ(e.state, State::Passed) << e.verdict;
    EXPECT_NE(e.verdict.find("stayed healthy for 6s"), std::string::npos);
    EXPECT_EQ(commands, (std::vector<std::string>{"node1: burn", "node1: revert"}));
}

TEST_F(ChaosFixture, StaysHealthyFailsWhenTheNodeGoesDown) {
    fragile.insert("node1");
    make();
    auto e = run("cpu-burn");
    EXPECT_EQ(e.state, State::Failed);
    EXPECT_NE(e.verdict.find("went DOWN"), std::string::npos) << e.verdict;
    EXPECT_EQ(commands.back(), "node1: revert");
}

TEST_F(ChaosFixture, InjectFailureFailsAndStillReverts) {
    inject_fails = true;
    make();
    auto e = run("freeze-exporter");
    EXPECT_EQ(e.state, State::Failed);
    EXPECT_EQ(e.verdict, "could not inject the fault");
    EXPECT_TRUE(has_event(e, "connection refused"));
    EXPECT_EQ(commands.back(), "node1: revert");
}

TEST_F(ChaosFixture, SafetyChecksBeforeAnythingRuns) {
    ChaosConfig cfg;
    cfg.faults.push_back(fault("kill-exporter", Hypothesis::Heals, "kill"));
    cfg.targets = {"node1", "node2"};
    make(std::move(cfg));

    EXPECT_EQ(chaos->run("nope", "node1").status, ChaosEngine::Status::UnknownFault);
    EXPECT_EQ(chaos->run("kill-exporter", "node3").status, ChaosEngine::Status::NotATarget);
    EXPECT_EQ(chaos->run("kill-exporter", "ghost").status, ChaosEngine::Status::NotATarget);

    alive["node2"] = false;
    probe();   // node2 DOWN: steady state not met, never break it further
    auto down = chaos->run("kill-exporter", "node2");
    EXPECT_EQ(down.status, ChaosEngine::Status::NodeNotUp);
    EXPECT_NE(down.reason.find("steady state"), std::string::npos);

    EXPECT_EQ(chaos->run("kill-exporter", "node1").status, ChaosEngine::Status::Started);
    EXPECT_EQ(chaos->run("kill-exporter", "node1").status, ChaosEngine::Status::Busy);   // one at a time
    EXPECT_EQ(chaos->gameday().status, ChaosEngine::Status::Busy);
    EXPECT_TRUE(commands.empty());   // nothing injected by any of the refusals
}

TEST_F(ChaosFixture, NoHealthyTargetIsRefused) {
    ChaosConfig cfg;
    cfg.faults.push_back(fault("kill-exporter", Hypothesis::Heals, "kill"));
    cfg.targets = {"node3"};
    make(std::move(cfg));
    alive["node3"] = false;
    probe();
    EXPECT_EQ(chaos->run("kill-exporter").status, ChaosEngine::Status::NoHealthyTarget);
    EXPECT_EQ(chaos->gameday().status, ChaosEngine::Status::NoHealthyTarget);
}

TEST_F(ChaosFixture, AutoTargetPicksTheLeastRecentlyDisturbedNode) {
    make();
    std::vector<std::string> picked;
    for (int i = 0; i < 3; ++i) {
        auto r = chaos->run("kill-exporter");
        ASSERT_EQ(r.status, ChaosEngine::Status::Started);
        chaos->run_next();
        auto e = chaos->get(r.id);
        EXPECT_EQ(e->state, State::Passed) << e->verdict;
        picked.push_back(e->node);
    }
    std::sort(picked.begin(), picked.end());
    EXPECT_EQ(picked, (std::vector<std::string>{"node1", "node2", "node3"}));   // spread, no repeats
}

TEST_F(ChaosFixture, WaitsOutRemediationCooldownInsteadOfFailing) {
    // Regression: with a single target, back-to-back experiments used to hit
    // the restart runbook's cooldown, so the fix was skipped and they failed.
    ChaosConfig cfg;
    cfg.faults.push_back(fault("kill-exporter", Hypothesis::Heals, "kill"));
    cfg.targets = {"node1"};
    make(std::move(cfg));

    auto first = run("kill-exporter");
    ASSERT_EQ(first.state, State::Passed) << first.verdict;
    ASSERT_GT(rem->cooldown_remaining("node1"), 0);

    auto second = run("kill-exporter");
    EXPECT_EQ(second.state, State::Passed) << second.verdict;
    EXPECT_TRUE(has_event(second, "remediation cooldown"));
    EXPECT_EQ(rem->summary().skipped, 0);   // the guardrail never had to step in
}

TEST_F(ChaosFixture, AutoTargetAvoidsNodesInCooldown) {
    make();
    alive["node2"] = false;   // node2 fails and is healed: now in cooldown
    probe();
    now += 2s;
    probe();
    ASSERT_GT(rem->cooldown_remaining("node2"), 0);
    ASSERT_EQ(rem->cooldown_remaining("node1"), 0);

    auto e = run("kill-exporter", "");
    EXPECT_NE(e.node, "node2");
    EXPECT_EQ(e.state, State::Passed) << e.verdict;
}

TEST_F(ChaosFixture, GameDayRunsEveryFaultAndScoresIt) {
    make();
    auto g = chaos->gameday();
    ASSERT_EQ(g.status, ChaosEngine::Status::Started);
    while (chaos->run_next()) {}

    auto day = chaos->last_gameday();
    ASSERT_TRUE(day);
    EXPECT_EQ(day->id, g.id);
    EXPECT_TRUE(day->finished);
    EXPECT_EQ(day->experiment_ids.size(), 3u);
    EXPECT_EQ(day->passed, 2);   // kill heals, cpu-burn is survived
    EXPECT_EQ(day->failed, 1);   // freeze: the restart runbook can't fix a hung exporter
    EXPECT_GT(day->avg_heal_seconds, 0);

    std::set<std::string> nodes;
    for (const auto& id : day->experiment_ids) nodes.insert(chaos->get(id)->node);
    EXPECT_EQ(nodes.size(), 3u);   // each fault on a different node
}

TEST_F(ChaosFixture, ListenerSeesTheFinalStateWithTheLastVerdict) {
    // The UI is driven by these notifications: the one carrying the last
    // verdict must already show the engine idle and the scorecard filled in,
    // or the UI would show "running" forever.
    make();
    struct Seen { std::string id; bool finished, busy, day_finished; int day_passed; };
    std::vector<Seen> seen;
    chaos->on_change([&](const Experiment& e) {
        auto day = chaos->last_gameday();
        seen.push_back({e.id, is_finished(e.state), chaos->busy(), day && day->finished, day ? day->passed : -1});
    });
    auto g = chaos->gameday();
    ASSERT_EQ(g.status, ChaosEngine::Status::Started);
    while (chaos->run_next()) {}

    std::vector<Seen> done;
    for (const auto& s : seen) {
        if (s.finished) done.push_back(s);
    }
    ASSERT_EQ(done.size(), 3u);
    EXPECT_TRUE(done[0].busy);            // two more queued
    EXPECT_FALSE(done[0].day_finished);
    EXPECT_TRUE(done[1].busy);
    EXPECT_FALSE(done[2].busy);           // the last verdict: idle...
    EXPECT_TRUE(done[2].day_finished);    // ...and scored
    EXPECT_EQ(done[2].day_passed, 2);
}

TEST_F(ChaosFixture, AbortStopsTheExperimentAndReverts) {
    make();
    auto g = chaos->gameday();
    ASSERT_EQ(g.status, ChaosEngine::Status::Started);
    on_tick = [this] {
        if (chaos->busy() && !commands.empty()) {
            chaos->abort();
            on_tick = nullptr;
        }
    };
    while (chaos->run_next()) {}

    auto day = chaos->last_gameday();
    ASSERT_TRUE(day && day->finished);
    EXPECT_EQ(day->aborted, 3);
    auto first = chaos->get(day->experiment_ids[0]);
    EXPECT_EQ(first->verdict, "aborted by operator");
    EXPECT_EQ(chaos->get(day->experiment_ids[1])->verdict, "aborted before it started");
    EXPECT_FALSE(chaos->busy());
    EXPECT_FALSE(chaos->abort());   // nothing left to abort
}

TEST_F(ChaosFixture, WorkerThreadRunsQueuedExperiments) {
    make();
    // Real worker thread; the fake clock is only touched from it.
    chaos->start();
    auto r = chaos->run("cpu-burn", "node2");
    ASSERT_EQ(r.status, ChaosEngine::Status::Started);
    for (int i = 0; i < 500 && !is_finished(chaos->get(r.id)->state); ++i) std::this_thread::sleep_for(2ms);
    EXPECT_EQ(chaos->get(r.id)->state, State::Passed);
    chaos->stop();
}

// ── Loader ──────────────────────────────────────────────────────────────────

TEST(ChaosLoader, LoadsAndSubstitutesDuration) {
    ChaosConfig cfg;
    std::string err;
    ASSERT_TRUE(load_chaos_from_json(R"({
        "targets": ["node1", "node2"],
        "faults": [
          {"name": "kill-exporter", "ssh_user": "fleet", "inject": "fleet-chaos kill-exporter",
           "hypothesis": "heals", "within_seconds": 15},
          {"name": "cpu-burn", "ssh_user": "fleet", "inject": "fleet-chaos cpu-burn {{duration}}",
           "revert": "fleet-chaos revert", "duration_seconds": 20, "hypothesis": "stays-healthy"}
        ]})", cfg, err)) << err;
    ASSERT_EQ(cfg.faults.size(), 2u);
    EXPECT_EQ(cfg.faults[0].within_sec, 15);
    EXPECT_EQ(cfg.faults[1].inject, "fleet-chaos cpu-burn 20");
    EXPECT_EQ(cfg.faults[1].hypothesis, Hypothesis::StaysHealthy);
    EXPECT_TRUE(cfg.is_target("node2"));
    EXPECT_FALSE(cfg.is_target("node3"));
}

TEST(ChaosLoader, RejectsUnsafeOrBrokenConfig) {
    const std::string ok_fault = R"({"name":"f","ssh_user":"fleet","inject":"x"})";
    auto fails = [](const std::string& text, const std::string& expect) {
        ChaosConfig cfg;
        std::string err;
        EXPECT_FALSE(load_chaos_from_json(text, cfg, err)) << text;
        EXPECT_NE(err.find(expect), std::string::npos) << err;
    };
    fails(R"({"faults": [)" + ok_fault + "]}", "targets");                          // no opt-in
    fails(R"({"targets": [], "faults": [)" + ok_fault + "]}", "targets");
    fails(R"({"targets": ["bad name"], "faults": [)" + ok_fault + "]}", "invalid target");
    fails(R"({"targets": ["*"], "faults": []})", "must not be empty");
    fails(R"({"targets": ["*"], "faults": [{"name":"f","ssh_user":"fleet"}]})", "inject is required");
    fails(R"({"targets": ["*"], "faults": [{"name":"f","ssh_user":"fleet","inject":"x","hypothesis":"maybe"}]})",
          "hypothesis");
    fails(R"({"targets": ["*"], "faults": [{"name":"f","ssh_user":"fleet","inject":"rm {{path}}"}]})",
          "unknown placeholder {{path}}");
    fails(R"({"targets": ["*"], "faults": [{"name":"f","ssh_user":"bad user","inject":"x"}]})", "ssh_user");
    fails(R"({"targets": ["*"], "faults": [{"name":"f","ssh_user":"fleet","inject":"x","duration_seconds":0}]})",
          "duration_seconds");
    fails(R"({"targets": ["*"], "faults": [)" + ok_fault + "," + ok_fault + "]}", "duplicate");
}

TEST(ChaosLoader, ShippedDemoExperimentsAreValid) {
    ChaosConfig cfg;
    std::string err;
    ASSERT_TRUE(load_chaos_from_file(std::string(FLEET_SOURCE_DIR) + "/../deploy/chaos.json", cfg, err)) << err;
    EXPECT_GE(cfg.faults.size(), 3u);
}
