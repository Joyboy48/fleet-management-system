// Fleet Controller entry point: load config, wire up the modules, serve.
//
//   app/    configuration from the environment
//   core/   node model, validation, registry, health monitor
//   infra/  SQLite store, SSH executor, Prometheus targets, audit log, metrics
//   api/    auth guard and HTTP routes

#include "api/auth_guard.h"
#include "api/json_views.h"
#include "api/routes.h"
#include "app/config.h"
#include "core/chaos.h"
#include "core/health_monitor.h"
#include "core/node_registry.h"
#include "core/remediation_engine.h"
#include "infra/action_executor.h"
#include "infra/audit_logger.h"
#include "infra/chaos_loader.h"
#include "infra/event_bus.h"
#include "infra/metrics.h"
#include "infra/node_store.h"
#include "infra/prometheus_targets.h"
#include "infra/runbook_loader.h"

#include "httplib.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <memory>
#include <iostream>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

// Resolve a path relative to the directory this binary lives in.
std::string resolve_path(const std::string& rel) {
    char exe_buf[4096] = {};
    ssize_t len = readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
    if (len < 0) return rel;
    return (fs::path(std::string(exe_buf, len)).parent_path() / rel).lexically_normal().string();
}

struct Paths {
    std::string targets;
    std::string db;
    std::string audit_log;
    std::string dashboard;
    std::string runbooks;
    std::string chaos;
};

// Layout: <root>/controller/controller (binary), <root>/monitoring,
// <root>/dashboard/dist (the built web UI).
Paths resolve_paths() {
    Paths p;
    p.targets   = resolve_path("../monitoring/targets.json");
    p.db        = resolve_path("data/nodes.db");
    p.audit_log = resolve_path("data/audit.log");
    p.dashboard = resolve_path("../dashboard/dist");
    p.runbooks  = resolve_path("config/runbooks.json");
    p.chaos     = resolve_path("config/chaos.json");
    return p;
}

bool is_loopback(const std::string& addr) {
    return addr == "127.0.0.1" || addr == "localhost" || addr == "::1";
}

// Served at "/" when the web UI hasn't been built, instead of a bare 404.
const char* const kDashboardNotBuilt = R"(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><title>Fleet controller</title>
<style>body{font:15px/1.6 system-ui,sans-serif;background:#05070d;color:#c9d6e8;max-width:640px;margin:15vh auto;padding:0 24px}
code{background:#111a2b;padding:2px 6px;border-radius:4px}</style></head>
<body><h1>Fleet controller is running</h1>
<p>The web dashboard hasn't been built. Build it once with:</p>
<p><code>cd dashboard &amp;&amp; npm ci &amp;&amp; npm run build</code></p>
<p>then restart the controller, or point <code>FLEET_DASHBOARD_DIR</code> at a build. The REST API works either way.</p>
</body></html>)";

} // namespace

int main() {
    // Flush every log line. Under Docker or systemd stdout is a pipe, which is
    // block-buffered by default, so events would show up in the logs late.
    std::cout << std::unitbuf;

    // A client hanging up mid-response must not kill the process.
    std::signal(SIGPIPE, SIG_IGN);

    // Block SIGINT/SIGTERM in every thread; a dedicated thread waits for them
    // with sigwait() and shuts down cleanly. This avoids doing real work
    // inside an async signal handler.
    sigset_t shutdown_signals;
    sigemptyset(&shutdown_signals);
    sigaddset(&shutdown_signals, SIGINT);
    sigaddset(&shutdown_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &shutdown_signals, nullptr);

    Config cfg;
    std::string error;
    if (!load_config_from_env(cfg, error)) {
        std::cerr << "[FATAL] " << error << "\n";
        return 1;
    }
    if (cfg.api_key.empty()) {
        if (!is_loopback(cfg.bind_addr)) {
            std::cerr << "[FATAL] Refusing to listen on " << cfg.bind_addr
                      << " with authentication disabled.\n";
            return 1;
        }
        std::cout << "[WARN] FLEET_ALLOW_NO_AUTH=1: API authentication is DISABLED. "
                     "Do not use this outside local development.\n";
    } else {
        std::cout << "[INFO] API key authentication enabled.\n";
    }
    if (cfg.allow_ssh_password) std::cout << "[WARN] SSH password auth is enabled.\n";
    std::cout << "[INFO] SSH host key policy: " << cfg.ssh_host_key_policy << "\n";

    Paths paths = resolve_paths();
    std::error_code ec;
    fs::create_directories(fs::path(paths.db).parent_path(), ec);
    std::cout << "[INFO] targets  : " << paths.targets << "\n"
              << "[INFO] database : " << paths.db << "\n"
              << "[INFO] audit log: " << paths.audit_log << "\n";

    NodeStore store;
    if (!store.open(paths.db, error)) {
        std::cerr << "[FATAL] Database: " << error << "\n";
        return 1;
    }
    NodeRegistry registry(store);
    std::cout << "[INFO] Loaded " << registry.load_from_store() << " node(s)\n";

    PrometheusTargets targets(paths.targets);
    AuditLogger       audit(paths.audit_log);
    MetricsRegistry   metrics;
    AuthGuard         auth(cfg.api_key);
    EventBus          events;   // live feed for the dashboard (GET /events)
    auto publish = [&events](const char* type, const json& data) { events.publish(type, dump_json(data)); };

    // ── Self-healing ───────────────────────────────────────────────────────
    // A missing runbook file disables self-healing; an invalid one is fatal,
    // so a typo can't silently turn off a fix you're relying on.
    RunbookSet runbooks;
    const std::string runbooks_path = cfg.runbooks_path.empty() ? paths.runbooks : cfg.runbooks_path;
    if (!cfg.runbooks_path.empty() && !fs::exists(runbooks_path)) {
        // Explicitly configured but missing: most likely a typo. Don't
        // silently run without the fixes the operator asked for.
        std::cerr << "[FATAL] FLEET_RUNBOOKS points to a file that does not exist: " << runbooks_path << "\n";
        return 1;
    }
    if (fs::exists(runbooks_path)) {
        if (!load_runbooks_from_file(runbooks_path, runbooks, error)) {
            std::cerr << "[FATAL] Runbooks: " << error << "\n";
            return 1;
        }
        std::cout << "[INFO] Self-healing: " << runbooks.runbooks.size() << " runbook(s) from "
                  << runbooks_path << "\n";
        for (const auto& rb : runbooks.runbooks) {
            std::cout << "        " << rb.alert << " -> " << rb.name << " (" << to_string(rb.mode) << ")\n";
        }
    } else {
        std::cout << "[WARN] Self-healing disabled: no runbooks at " << runbooks_path << "\n";
    }

    ActionExecutor executor(cfg);
    RemediationEngine remediation(registry, std::move(runbooks),
                                  [&executor](const Runbook& rb, const Node& n) { return executor.run(rb, n); });
    // The engine emits each state change and each counted recovery exactly
    // once, so counters here can't double-count or disagree with /remediations.
    remediation.on_change([&audit, &metrics, &publish, &remediation](const Remediation& r,
                                                                     RemediationEngine::Change change) {
        publish("remediation", {{"change", change == RemediationEngine::Change::Recovered ? "recovered" : "state"},
                                {"remediation", to_json(r)},
                                {"summary", to_json(remediation.summary())}});
        if (change == RemediationEngine::Change::Recovered) {
            metrics.observe_recovery(*r.recovery_seconds);
            audit.log_event("self-healing", "", "recovered:" + r.runbook, r.node, "success",
                            "recovered in " + std::to_string(*r.recovery_seconds) + "s");
            std::cout << "[HEAL] " << r.id << " " << r.node << " recovered in " << *r.recovery_seconds << "s\n";
            return;
        }
        audit.log_event("self-healing", "", "remediation:" + r.runbook, r.node, to_string(r.state),
                        r.reason.empty() ? r.action : r.action + " | " + r.reason, r.exit_status);
        if (is_terminal(r.state)) metrics.record_remediation(r.runbook, to_string(r.state));
        std::cout << "[HEAL] " << r.id << " " << r.runbook << " on " << r.node << ": " << to_string(r.state) << "\n";
    });
    remediation.start();

    // Probe timeout stays below the interval so a slow node can't stretch a cycle.
    const auto interval = std::chrono::seconds(cfg.health_interval_sec);
    HealthMonitor monitor(registry, make_http_metrics_probe(std::min(interval, std::chrono::seconds(3))), interval);
    std::cout << "[INFO] Health check every " << cfg.health_interval_sec << "s\n";
    monitor.on_cycle([&metrics, &publish, &registry](const NodeRegistry::Counts& c) {
        metrics.set_nodes(c.total, c.up);
        // One per cycle: the dashboard animates the probes and stays in sync.
        json nodes = json::array();
        for (const auto& n : registry.snapshot()) nodes.push_back({{"name", n.name}, {"status", to_string(n.status)}});
        publish("probe", {{"up", c.up}, {"total", c.total}, {"nodes", nodes}});
    });
    // The health monitor notices a dead node within one cycle (~5s), well
    // before a Prometheus alert would fire, so it drives NodeDown directly.
    monitor.on_transition([&remediation, &publish, &registry](const NodeRegistry::Transition& t) {
        json node = {{"name", t.name}, {"status", to_string(t.to)}};
        if (auto n = registry.find(t.name)) node = to_json(*n);
        publish("node", {{"kind", "status"}, {"from", to_string(t.from)}, {"node", node}});
        if (t.to == NodeStatus::Down) {
            remediation.handle({"NodeDown", t.name, true, "health-monitor", "node stopped answering /metrics"});
        } else if (t.to == NodeStatus::Up && t.from == NodeStatus::Down) {
            remediation.handle({"NodeDown", t.name, false, "health-monitor", "node is answering again"});
        }
    });
    monitor.start();

    // ── Chaos ────────────────────────────────────────────────────────────────
    // Off by default. When on, an invalid or missing experiments file is
    // fatal: you asked for chaos, so silently running without it is wrong.
    std::unique_ptr<ChaosEngine> chaos;
    if (cfg.chaos_enabled) {
        const std::string chaos_path = cfg.chaos_path.empty() ? paths.chaos : cfg.chaos_path;
        ChaosConfig chaos_cfg;
        if (!load_chaos_from_file(chaos_path, chaos_cfg, error)) {
            std::cerr << "[FATAL] Chaos: " << error << "\n";
            monitor.stop();
            remediation.stop();
            return 1;
        }
        std::cout << "[WARN] Chaos mode ENABLED: " << chaos_cfg.faults.size() << " fault(s), targets: "
                  << (chaos_cfg.all_targets ? std::string("every node") : std::to_string(chaos_cfg.targets.size()) + " node(s)")
                  << "\n";
        chaos = std::make_unique<ChaosEngine>(registry, remediation, std::move(chaos_cfg),
                                              [&executor](const Runbook& rb, const Node& n) { return executor.run(rb, n); });
        ChaosEngine* engine = chaos.get();
        chaos->on_change([&audit, &metrics, &publish, engine](const Experiment& e) {
            auto gameday = engine->last_gameday();
            publish("chaos", {{"experiment", to_json(e)},
                              {"busy", engine->busy()},
                              {"gameday", gameday ? to_json(*gameday) : json(nullptr)}});
            if (e.state == ExperimentState::Running && e.timeline.size() > 1) return;   // timeline ticks
            audit.log_event("chaos", "", "chaos:" + e.fault, e.node, to_string(e.state), e.verdict);
            if (is_finished(e.state)) metrics.record_chaos(e.fault, to_string(e.state));
            std::cout << "[CHAOS] " << e.id << " " << e.fault << " on " << (e.node.empty() ? "(auto)" : e.node) << ": "
                      << to_string(e.state) << (e.verdict.empty() ? "" : " - " + e.verdict) << "\n";
        });
        chaos->start();
    }

    httplib::Server server;
    AppContext ctx{cfg, registry, targets, audit, metrics, auth, remediation, chaos.get(), &events};
    register_routes(server, ctx);

    // Static dashboard at "/" (API routes take priority).
    const std::string dashboard = cfg.dashboard_dir.empty() ? paths.dashboard : cfg.dashboard_dir;
    if (fs::exists(fs::path(dashboard) / "index.html") && server.set_mount_point("/", dashboard)) {
        std::cout << "[INFO] Dashboard: " << dashboard << "\n";
    } else {
        std::cerr << "[WARN] Dashboard not built (no " << dashboard << "/index.html); serving a placeholder\n";
        server.Get("/", [](const httplib::Request&, httplib::Response& res) {
            res.set_content(kDashboardNotBuilt, "text/html; charset=utf-8");
        });
    }

    std::thread signal_thread([&] {
        int sig = 0;
        sigwait(&shutdown_signals, &sig);
        std::cout << "[INFO] Received signal " << sig << ", shutting down...\n";
        events.close();   // ends open /events streams so their workers can exit
        server.stop();
    });

    std::cout << "[INFO] Fleet Controller listening on http://" << cfg.bind_addr << ":" << cfg.port << "\n";
    bool listened = server.listen(cfg.bind_addr, cfg.port);
    bool clean_stop = !server.is_running() && listened;

    // If listen() failed, the signal thread is still waiting: wake it.
    if (!listened) {
        std::cerr << "[FATAL] Could not listen on " << cfg.bind_addr << ":" << cfg.port << "\n";
        pthread_kill(signal_thread.native_handle(), SIGTERM);
    }
    signal_thread.join();
    if (chaos) chaos->stop();   // first: reverts a running fault while SSH still works
    monitor.stop();
    remediation.stop();

    if (!clean_stop) return 1;
    std::cout << "[INFO] Fleet Controller stopped cleanly.\n";
    return 0;
}
