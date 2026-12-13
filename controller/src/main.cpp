// Fleet Controller entry point: load config, wire up the modules, serve.
//
//   app/    configuration from the environment
//   core/   node model, validation, registry, health monitor
//   infra/  SQLite store, SSH executor, Prometheus targets, audit log, metrics
//   api/    auth guard and HTTP routes

#include "api/auth_guard.h"
#include "api/routes.h"
#include "app/config.h"
#include "core/health_monitor.h"
#include "core/node_registry.h"
#include "infra/audit_logger.h"
#include "infra/metrics.h"
#include "infra/node_store.h"
#include "infra/prometheus_targets.h"

#include "httplib.h"

#include <csignal>
#include <filesystem>
#include <iostream>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;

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
};

// Layout: <root>/controller/controller (binary), <root>/monitoring, <root>/dashboard.
Paths resolve_paths() {
    Paths p;
    p.targets   = resolve_path("../monitoring/targets.json");
    p.db        = resolve_path("data/nodes.db");
    p.audit_log = resolve_path("data/audit.log");
    p.dashboard = resolve_path("../dashboard");
    return p;
}

bool is_loopback(const std::string& addr) {
    return addr == "127.0.0.1" || addr == "localhost" || addr == "::1";
}

} // namespace

int main() {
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

    HealthMonitor monitor(registry, make_http_metrics_probe());
    monitor.on_cycle([&metrics](const NodeRegistry::Counts& c) { metrics.set_nodes(c.total, c.up); });
    monitor.start();

    httplib::Server server;
    AppContext ctx{cfg, registry, targets, audit, metrics, auth};
    register_routes(server, ctx);

    // Static dashboard at "/" (API routes take priority).
    if (!fs::exists(paths.dashboard) || !server.set_mount_point("/", paths.dashboard)) {
        std::cerr << "[WARN] Dashboard not served (missing: " << paths.dashboard << ")\n";
    }

    std::thread signal_thread([&] {
        int sig = 0;
        sigwait(&shutdown_signals, &sig);
        std::cout << "[INFO] Received signal " << sig << ", shutting down...\n";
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
    monitor.stop();

    if (!clean_stop) return 1;
    std::cout << "[INFO] Fleet Controller stopped cleanly.\n";
    return 0;
}
