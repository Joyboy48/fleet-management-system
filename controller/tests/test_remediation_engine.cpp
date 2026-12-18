#include "core/remediation_engine.h"
#include "infra/node_store.h"

#include <gtest/gtest.h>

#include <atomic>
#include <thread>

using namespace std::chrono_literals;
using State = RemediationState;
using Kind  = RemediationEngine::Outcome::Kind;

namespace {

Runbook make_runbook(const std::string& name, const std::string& alert, RemediationMode mode) {
    Runbook rb;
    rb.name     = name;
    rb.alert    = alert;
    rb.mode     = mode;
    rb.executor = ExecutorKind::Local;
    rb.argv     = {"docker", "start", "{{node}}"};
    rb.cooldown_sec          = 60;
    rb.max_attempts_per_hour = 3;
    return rb;
}

struct EngineFixture : ::testing::Test {
    NodeStore store;
    std::unique_ptr<NodeRegistry> reg;
    RemediationEngine::Clock::time_point now{std::chrono::hours(1000)};
    std::atomic<int> executions{0};
    ActionResult next_result;
    std::vector<std::string> seen_nodes;
    std::unique_ptr<RemediationEngine> engine;

    void SetUp() override {
        std::string err;
        ASSERT_TRUE(store.open(":memory:", err));
        reg = std::make_unique<NodeRegistry>(store);
        reg->add("node1", "localhost", 9101);
        reg->add("node2", "localhost", 9102);
        next_result.ok = true;
        next_result.exit_status = 0;
        next_result.output = "node1\n";
    }

    void make_engine(RunbookSet set) {
        engine = std::make_unique<RemediationEngine>(
            *reg, std::move(set),
            [this](const Runbook&, const Node& n) {
                ++executions;
                seen_nodes.push_back(n.name);
                return next_result;
            },
            [this] { return now; });
    }

    void make_engine(RemediationMode mode) {
        RunbookSet set;
        set.runbooks.push_back(make_runbook("restart", "NodeDown", mode));
        make_engine(std::move(set));
    }

    RemediationEngine::Outcome fire(const std::string& node = "node1", const std::string& alert = "NodeDown") {
        return engine->handle({alert, node, true, "test", ""});
    }
    RemediationEngine::Outcome resolve(const std::string& node = "node1", const std::string& alert = "NodeDown") {
        return engine->handle({alert, node, false, "test", ""});
    }
    State state_of(const std::string& id) { return engine->get(id)->state; }
};

} // namespace

TEST_F(EngineFixture, AutoModeRunsTheRunbook) {
    make_engine(RemediationMode::Auto);
    auto o = fire();
    ASSERT_EQ(o.kind, Kind::Created);
    EXPECT_EQ(state_of(o.remediation_id), State::Queued);

    EXPECT_TRUE(engine->run_next());
    auto r = engine->get(o.remediation_id);
    EXPECT_EQ(r->state, State::Succeeded);
    EXPECT_EQ(r->exit_status, 0);
    EXPECT_EQ(r->output, "node1\n");
    EXPECT_EQ(r->action, "local: docker start node1");
    EXPECT_EQ(executions.load(), 1);
    EXPECT_EQ(seen_nodes, std::vector<std::string>{"node1"});
    EXPECT_FALSE(engine->run_next());   // queue drained
}

TEST_F(EngineFixture, FailedActionIsRecordedWithReason) {
    make_engine(RemediationMode::Auto);
    next_result = ActionResult{};
    next_result.exit_status = 1;
    next_result.output = "Error: No such container: node1";
    auto o = fire();
    engine->run_next();
    auto r = engine->get(o.remediation_id);
    EXPECT_EQ(r->state, State::Failed);
    EXPECT_EQ(r->reason, "exit status 1");
}

TEST_F(EngineFixture, ExecutorExceptionBecomesFailure) {
    RunbookSet set;
    set.runbooks.push_back(make_runbook("restart", "NodeDown", RemediationMode::Auto));
    engine = std::make_unique<RemediationEngine>(
        *reg, std::move(set),
        [](const Runbook&, const Node&) -> ActionResult { throw std::runtime_error("boom"); },
        [this] { return now; });
    auto o = fire();
    engine->run_next();
    EXPECT_EQ(state_of(o.remediation_id), State::Failed);
    EXPECT_NE(engine->get(o.remediation_id)->reason.find("boom"), std::string::npos);
}

TEST_F(EngineFixture, ApproveModeWaitsForAHuman) {
    make_engine(RemediationMode::Approve);
    auto o = fire();
    EXPECT_EQ(state_of(o.remediation_id), State::PendingApproval);
    EXPECT_FALSE(engine->run_next());
    EXPECT_EQ(executions.load(), 0);

    EXPECT_EQ(engine->approve(o.remediation_id, "alice"), RemediationEngine::Decision::Ok);
    EXPECT_EQ(engine->get(o.remediation_id)->decided_by, "alice");
    engine->run_next();
    EXPECT_EQ(state_of(o.remediation_id), State::Succeeded);
    EXPECT_EQ(executions.load(), 1);

    // Can't approve twice
    EXPECT_EQ(engine->approve(o.remediation_id, "bob"), RemediationEngine::Decision::NotPending);
    EXPECT_EQ(engine->approve("r-999999", "bob"), RemediationEngine::Decision::NotFound);
}

TEST_F(EngineFixture, RejectNeverRuns) {
    make_engine(RemediationMode::Approve);
    auto o = fire();
    EXPECT_EQ(engine->reject(o.remediation_id, "alice", "not during the demo"), RemediationEngine::Decision::Ok);
    auto r = engine->get(o.remediation_id);
    EXPECT_EQ(r->state, State::Rejected);
    EXPECT_EQ(r->reason, "not during the demo");
    EXPECT_FALSE(engine->run_next());
    EXPECT_EQ(executions.load(), 0);
}

TEST_F(EngineFixture, DryRunRecordsButNeverExecutes) {
    make_engine(RemediationMode::DryRun);
    auto o = fire();
    EXPECT_EQ(state_of(o.remediation_id), State::DryRun);
    EXPECT_EQ(engine->get(o.remediation_id)->action, "local: docker start node1");
    EXPECT_FALSE(engine->run_next());
    EXPECT_EQ(executions.load(), 0);
}

TEST_F(EngineFixture, IgnoresUnknownAlertsAndNodes) {
    make_engine(RemediationMode::Auto);
    auto a = fire("node1", "SomethingElse");
    EXPECT_EQ(a.kind, Kind::Ignored);
    EXPECT_NE(a.reason.find("no runbook"), std::string::npos);

    auto b = fire("ghost");
    EXPECT_EQ(b.kind, Kind::Ignored);
    EXPECT_NE(b.reason.find("not registered"), std::string::npos);
    EXPECT_EQ(engine->summary().total, 0);
}

TEST_F(EngineFixture, DeduplicatesWhileActive) {
    make_engine(RemediationMode::Approve);
    auto first = fire();
    auto second = fire();
    EXPECT_EQ(second.kind, Kind::Ignored);
    EXPECT_NE(second.reason.find(first.remediation_id), std::string::npos);
    EXPECT_EQ(fire("node2").kind, Kind::Created);   // different node is fine
}

TEST_F(EngineFixture, CooldownBlocksRapidRepeats) {
    make_engine(RemediationMode::Auto);
    fire();
    engine->run_next();
    resolve();

    now += 30s;   // cooldown is 60s
    auto o = fire();
    ASSERT_EQ(o.kind, Kind::Created);
    EXPECT_EQ(state_of(o.remediation_id), State::Skipped);
    EXPECT_NE(engine->get(o.remediation_id)->reason.find("cooldown"), std::string::npos);

    resolve();
    now += 60s;
    EXPECT_EQ(state_of(fire().remediation_id), State::Queued);
}

TEST_F(EngineFixture, MaxAttemptsPerHourThenNeedsAHuman) {
    make_engine(RemediationMode::Auto);
    for (int i = 0; i < 3; ++i) {
        fire();
        engine->run_next();
        now += 61s;
    }
    auto o = fire();
    EXPECT_EQ(state_of(o.remediation_id), State::Skipped);
    EXPECT_NE(engine->get(o.remediation_id)->reason.find("needs a human"), std::string::npos);

    now += 1h;   // the window moves on
    EXPECT_EQ(state_of(fire().remediation_id), State::Queued);
}

TEST_F(EngineFixture, GlobalCircuitBreaker) {
    RunbookSet set;
    set.global_max_per_hour = 2;
    auto rb = make_runbook("restart", "NodeDown", RemediationMode::Auto);
    rb.max_attempts_per_hour = 100;
    set.runbooks.push_back(rb);
    make_engine(std::move(set));
    reg->add("node3", "localhost", 9103);

    fire("node1");
    engine->run_next();
    fire("node2");
    engine->run_next();
    auto o = fire("node3");
    EXPECT_EQ(state_of(o.remediation_id), State::Skipped);
    EXPECT_NE(engine->get(o.remediation_id)->reason.find("circuit breaker"), std::string::npos);
}

TEST_F(EngineFixture, MeasuresTimeToRecovery) {
    make_engine(RemediationMode::Auto);
    auto o = fire();
    now += 2s;
    engine->run_next();
    now += 5s;
    EXPECT_EQ(resolve().kind, Kind::Resolved);

    auto r = engine->get(o.remediation_id);
    ASSERT_TRUE(r->recovery_seconds.has_value());
    EXPECT_DOUBLE_EQ(*r->recovery_seconds, 7.0);   // from first alert, not from the fix
    auto s = engine->summary();
    EXPECT_EQ(s.recoveries, 1);
    EXPECT_DOUBLE_EQ(s.avg_recovery_seconds, 7.0);
    EXPECT_EQ(resolve().kind, Kind::Ignored);   // incident already closed
}

TEST_F(EngineFixture, RecoveryWithoutSuccessfulFixIsNotCountedAsSelfHealed) {
    make_engine(RemediationMode::DryRun);
    fire();
    now += 10s;
    resolve();
    EXPECT_EQ(engine->summary().recoveries, 0);
}

TEST_F(EngineFixture, RefiringAlertKeepsOriginalIncidentStart) {
    make_engine(RemediationMode::Auto);
    fire();
    now += 1s;
    next_result.ok = false;
    next_result.exit_status = 1;
    engine->run_next();          // first fix fails
    now += 120s;                 // past cooldown
    next_result.ok = true;
    next_result.exit_status = 0;
    auto second = fire();        // alert still firing
    engine->run_next();
    now += 3s;
    resolve();
    EXPECT_DOUBLE_EQ(*engine->get(second.remediation_id)->recovery_seconds, 124.0);
}

TEST_F(EngineFixture, NodeRemovedBeforeExecutionFails) {
    make_engine(RemediationMode::Auto);
    auto o = fire();
    reg->remove("node1");
    engine->run_next();
    EXPECT_EQ(state_of(o.remediation_id), State::Failed);
    EXPECT_EQ(executions.load(), 0);
}

TEST_F(EngineFixture, ListenerSeesEveryStateChange) {
    make_engine(RemediationMode::Approve);
    std::vector<State> states;
    engine->on_change([&](const Remediation& r, RemediationEngine::Change) { states.push_back(r.state); });
    auto o = fire();
    engine->approve(o.remediation_id, "alice");
    engine->run_next();
    EXPECT_EQ(states, (std::vector<State>{State::PendingApproval, State::Queued, State::Running, State::Succeeded}));
}

// ── Regressions from code review ────────────────────────────────────────────

TEST_F(EngineFixture, RecoveryDuringRunningFixIsCountedOnceWhenItSucceeds) {
    // The node comes back while `docker start` is still running.
    RunbookSet set;
    set.runbooks.push_back(make_runbook("restart", "NodeDown", RemediationMode::Auto));
    engine = std::make_unique<RemediationEngine>(
        *reg, std::move(set),
        [this](const Runbook&, const Node&) {
            now += 4s;
            engine->handle({"NodeDown", "node1", false, "test", ""});   // resolves mid-run
            return next_result;
        },
        [this] { return now; });

    int terminal = 0, recovered = 0;
    engine->on_change([&](const Remediation& r, RemediationEngine::Change c) {
        if (c == RemediationEngine::Change::Recovered) ++recovered;
        else if (is_terminal(r.state)) ++terminal;
    });

    auto o = fire();
    engine->run_next();
    EXPECT_EQ(state_of(o.remediation_id), State::Succeeded);
    EXPECT_EQ(terminal, 1);    // counted once as succeeded
    EXPECT_EQ(recovered, 1);   // and once as a recovery
    EXPECT_EQ(engine->summary().recoveries, 1);
    EXPECT_DOUBLE_EQ(*engine->get(o.remediation_id)->recovery_seconds, 4.0);
}

TEST_F(EngineFixture, SkippedSignalDoesNotStealTheIncident) {
    make_engine(RemediationMode::Auto);
    auto fix = fire();
    engine->run_next();                     // succeeded
    now += 10s;
    auto dup = fire();                      // e.g. Alertmanager's NodeDown, inside cooldown
    EXPECT_EQ(state_of(dup.remediation_id), State::Skipped);
    now += 5s;
    resolve();
    EXPECT_EQ(engine->summary().recoveries, 1);   // the real fix gets the credit
    EXPECT_DOUBLE_EQ(*engine->get(fix.remediation_id)->recovery_seconds, 15.0);
}

TEST_F(EngineFixture, ResolvedAlertCancelsPendingApproval) {
    make_engine(RemediationMode::Approve);
    auto o = fire();
    resolve();                              // disk dropped below the threshold
    auto r = engine->get(o.remediation_id);
    EXPECT_EQ(r->state, State::Skipped);
    EXPECT_EQ(r->reason, "alert resolved before it ran");
    // A stale approval must not run a destructive action on a healthy node.
    EXPECT_EQ(engine->approve(o.remediation_id, "alice"), RemediationEngine::Decision::NotPending);
    EXPECT_FALSE(engine->run_next());
    EXPECT_EQ(executions.load(), 0);
}

TEST_F(EngineFixture, ResolvedAlertCancelsQueuedFix) {
    make_engine(RemediationMode::Auto);
    auto o = fire();
    resolve();                              // node came back before the worker got to it
    engine->run_next();
    EXPECT_EQ(state_of(o.remediation_id), State::Skipped);
    EXPECT_EQ(executions.load(), 0);
}

TEST_F(EngineFixture, CooldownRemainingMatchesTheGuardrail) {
    make_engine(RemediationMode::Auto);   // cooldown 60s
    EXPECT_EQ(engine->cooldown_remaining("node1"), 0);
    fire();
    engine->run_next();
    resolve();
    now += 20s;
    EXPECT_DOUBLE_EQ(engine->cooldown_remaining("node1"), 40);
    EXPECT_EQ(engine->cooldown_remaining("node2"), 0);
    EXPECT_EQ(state_of(fire().remediation_id), State::Skipped);   // guardrail agrees
    now += 40s;
    EXPECT_LE(engine->cooldown_remaining("node1"), 0);
    resolve();
    EXPECT_EQ(state_of(fire().remediation_id), State::Queued);
}

TEST_F(EngineFixture, RecentIsNewestFirstAndSummaryCounts) {
    make_engine(RemediationMode::Auto);
    fire("node1");
    engine->run_next();
    fire("node2");
    auto items = engine->recent(10);
    ASSERT_EQ(items.size(), 2u);
    EXPECT_EQ(items[0].node, "node2");
    auto s = engine->summary();
    EXPECT_EQ(s.total, 2);
    EXPECT_EQ(s.succeeded, 1);
}

TEST_F(EngineFixture, HistoryIsBounded) {
    RunbookSet set;
    auto rb = make_runbook("restart", "NodeDown", RemediationMode::DryRun);
    rb.cooldown_sec = 0;
    set.runbooks.push_back(rb);
    make_engine(std::move(set));
    for (size_t i = 0; i < RemediationEngine::kMaxHistory + 50; ++i) {
        fire();
        now += 1s;
    }
    EXPECT_EQ(engine->recent(10000).size(), RemediationEngine::kMaxHistory);
}

TEST_F(EngineFixture, WorkerThreadExecutesQueuedItems) {
    make_engine(RemediationMode::Auto);
    engine->start();
    auto o = fire();
    for (int i = 0; i < 200 && state_of(o.remediation_id) != State::Succeeded; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(state_of(o.remediation_id), State::Succeeded);
    engine->stop();
}

TEST_F(EngineFixture, ConcurrentSignalsAreSafe) {
    RunbookSet set;
    auto rb = make_runbook("restart", "NodeDown", RemediationMode::Auto);
    rb.cooldown_sec = 0;
    rb.max_attempts_per_hour = 100000;
    set.global_max_per_hour = 100000;
    set.runbooks.push_back(rb);
    make_engine(std::move(set));
    // the fixture executor appends to a vector, which isn't thread-safe;
    // replace it with a counting one
    engine = std::make_unique<RemediationEngine>(
        *reg, engine->runbooks(),
        [this](const Runbook&, const Node&) { ++executions; return next_result; });
    engine->start();

    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 100; ++i) {
                engine->handle({"NodeDown", t % 2 ? "node1" : "node2", i % 2 == 0, "test", ""});
                engine->recent(5);
                engine->summary();
            }
        });
    }
    for (auto& th : threads) th.join();
    engine->stop();
    while (engine->run_next()) {}

    // Every remediation ended up in a final state: nothing stuck queued or
    // running, whatever the interleaving (resolves may cancel queued fixes).
    auto all = engine->recent(RemediationEngine::kMaxHistory);
    ASSERT_FALSE(all.empty());
    for (const auto& r : all) EXPECT_TRUE(is_terminal(r.state)) << r.id << " " << to_string(r.state);
    auto s = engine->summary();
    EXPECT_EQ(s.succeeded, executions.load());   // each execution recorded exactly once
}
