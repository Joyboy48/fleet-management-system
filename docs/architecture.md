# System Architecture

## High-Level Architecture

```
                    ┌──────────────────────────────────────────┐
                    │         Fleet Controller (C++17)          │
                    │                                          │
                    │  api/    AuthGuard → Routes (:8000)      │
                    │  core/   NodeRegistry · HealthMonitor    │
                    │  infra/  NodeStore (SQLite) · SSH        │
                    │          PrometheusTargets · AuditLogger │
                    │          Metrics                         │
                    └──────────────┬───────────────────────────┘
                                   │ HTTP REST API (X-API-Key)
               ┌───────────────────┼───────────────────┐
               ▼                   ▼                   ▼
       Web console             Prometheus          SSH Targets
      (React, live /events)    (:9090)           (registered nodes only)
               │                   │
               │          file_sd_configs
               │             targets.json ──▶ Alertmanager (:9093)
               │                   │ scrape every 15s
               │                   ▼
               │         ┌─────────────────┐
               └────────▶│    Grafana       │
                         │    (:3001)       │
                         └────────┬────────┘
                                  │
              ┌───────────────────┼───────────────────────┐
              ▼                   ▼                       ▼
           node1               node2        …           node5
      (Docker :9101)      (Docker :9102)           (Docker :9105)
        /metrics             /metrics                 /metrics
```

---

## Controller Modules

The controller is split into layers. Dependencies only point downwards:
`api` → `core` → `infra`. `main.cpp` wires them together.

| Layer | Module | Responsibility |
|---|---|---|
| `app/` | `config` | Reads and validates `FLEET_*` environment variables. Secure defaults. |
| `api/` | `auth_guard` | API key check (constant time) and per-client brute-force lockout. Takes an injectable clock for tests. |
| | `routes` | HTTP handlers. Validates input, calls core and infra, writes audit events and live events. Gets its dependencies through `AppContext`, not globals. |
| | `json_views` | The JSON shape of nodes, remediations and experiments, shared by the REST responses and the live events so the two never drift apart. |
| `core/` | `node`, `validation` | Node model (`NodeStatus` enum) and input validators. |
| | `node_registry` | Thread-safe in-memory node set, written through to `NodeStore`. Allocates ports per host. |
| | `health_monitor` | Probes nodes in parallel (bounded) on its own thread. Stoppable, with an injectable probe for tests. Reports UP/DOWN transitions. |
| | `runbook` | Runbook model, `{{node}}`/`{{ip}}`/`{{port}}` templating. |
| | `chaos` | Chaos experiments: steady-state check, fault injection, hypothesis verdicts, game days. Clock and sleep injectable. |
| | `remediation_engine` | Turns signals into remediations: matches runbooks, enforces guardrails, applies modes (auto / approve / dry-run), runs actions on a worker thread and measures time to recovery. The clock and executor are injectable for tests. |
| `infra/` | `node_store` | SQLite persistence with versioned migrations (`PRAGMA user_version`). |
| | `ssh_executor` | libssh with host key verification, key auth, timeouts, exit codes and output caps. |
| | `prometheus_targets` | Atomic, serialised updates to Prometheus' `file_sd` file. |
| | `audit_logger` | Append-only JSON-lines audit trail. |
| | `metrics` | Prometheus text-format counters and gauges. |
| | `event_bus` | Ring buffer of the last 512 live events with increasing ids. Streams wait on it with a timeout. Reports a gap when a client fell behind or the controller restarted. |
| | `chaos_loader` | Validates `chaos.json`: explicit targets, known placeholders, ranges. |
| | `runbook_loader` | Validates and loads `config/runbooks.json`. Fails fast on any error. |
| | `action_executor` | Runs runbook actions: local via `fork`/`execvp` (no shell, own process group, timeout kills the group), or over SSH. |
| `api/` | `alert_webhook` | Parses Alertmanager webhook payloads. |

---

## Monitoring Flow

1. Docker containers run `node-exporter`, exposing metrics at `:910N/metrics`
2. Prometheus reads `targets.json` (file-based service discovery) and scrapes every 15s
3. Alert rules (`alerts.yml`) fire to Alertmanager
4. Grafana queries Prometheus and renders the Fleet Overview dashboard (auto-provisioned)
5. The UI reads per-node CPU and memory straight from Prometheus' HTTP API (`FLEET_PROMETHEUS_URL`) and links to Grafana

---

## Live Events

The UI never polls while it's connected. Everything that changes is published to the `EventBus`, and `GET /events` streams it as Server-Sent Events:

```
HealthMonitor ─ each cycle ─────────▶ probe
              ─ UP/DOWN transition ─▶ node (status)
routes ─ register / remove ─────────▶ node
       ─ POST /command ─────────────▶ command   (never the output)          EventBus ──▶ GET /events ──▶ browser
RemediationEngine ─ on_change ──────▶ remediation                          (512 events,  (≤ 8 streams)
ChaosEngine ─ on_change ────────────▶ chaos                                 ids 1, 2, …)
```

- **Publishing never blocks on a client.** `publish()` appends to the ring buffer under a short lock and wakes the waiting streams. A slow browser only slows its own stream.
- **One HTTP worker per stream.** Each open stream holds a cpp-httplib worker thread, waiting up to 15 s at a time (then a keep-alive comment). Streams are capped at 8 so they can never use up the pool; the 9th gets `503` with `Retry-After`.
- **Resuming.** A client that reconnects sends `Last-Event-ID`. If those events are still in the buffer it gets exactly what it missed. If not, or if the id is *ahead* of the bus (the controller restarted), it gets a `resync` event and reloads its state over REST.
- **Same JSON as REST.** Events are built with `json_views`, so an event's node or remediation has the same shape as the one `GET /nodes` or `GET /remediations` returns.
- **Why not `EventSource`?** The browser's `EventSource` can't send headers, and the API key belongs in `X-API-Key`, not a URL that ends up in logs. The UI reads the stream with `fetch()` and its own small parser.

### The UI

`dashboard/` is a Vite + React + TypeScript app. The controller serves its build (`dashboard/dist`).

- `src/api/` holds the REST client, the SSE parser and the reconnecting stream (backoff up to 15 s).
- `src/state/fleet.ts` is a **pure reducer**: REST snapshots and live events go in, and nodes, remediations, experiments, the activity feed and short-lived rack effects come out. It has no I/O, so Vitest covers it directly.
- If the stream drops, the UI polls every 3 s until it's back. While it's live, it still does a full refresh every 30 s as a safety net.

---

## Fleet Control Flow

1. The controller opens `controller/data/nodes.db`, runs any pending schema migrations and loads the nodes
2. `HealthMonitor` probes `GET /metrics` on every node every 5s (3s timeout, up to 16 in parallel)
3. Status transitions (UNKNOWN/UP/DOWN) are logged, and the `fleet_nodes_*` gauges are updated after each cycle
4. `POST /register` writes to SQLite, then memory, then `targets.json`
5. Prometheus discovers the new target within 10s (`file_sd` refresh interval)
6. `POST /command` resolves the target **against the registry** (unknown hosts get `403`), opens a verified SSH session and returns exit code, stdout and stderr

---

## Self-Healing Flow

```
HealthMonitor ──(UP→DOWN)──────────┐
                                   ├─▶ RemediationEngine::handle(Signal)
Alertmanager ──POST /alerts/webhook┘         │
                                             ├─ no runbook / unknown node ──▶ ignored
                                             ├─ already active for node  ──▶ ignored (dedupe)
                                             ├─ guardrail tripped        ──▶ SKIPPED (reason recorded)
                                             ├─ dry-run                  ──▶ DRY_RUN
                                             ├─ approve                  ──▶ PENDING_APPROVAL ──approve──▶ QUEUED
                                             └─ auto                     ──▶ QUEUED
                                                                               │ worker thread
                                                                               ▼
                                                              RUNNING ──▶ SUCCEEDED | FAILED
                                                                               │
HealthMonitor (DOWN→UP) / Alertmanager "resolved" ──▶ incident closed, recovery_seconds recorded
```

- **The incident clock starts at the first signal** and is kept if the alert fires again after a failed fix. Recovery time therefore covers the whole incident, not just the last attempt.
- **Guardrails** are checked when a signal arrives, in this order: max attempts per hour for the node, global circuit breaker, cooldown.
- A recovery only counts towards `fleet_recovery_seconds` if a remediation actually **succeeded**. A node that came back by itself doesn't count as self-healed.
- **Local actions:** the child resets its signal mask and its SIGPIPE handling before `exec`. The controller blocks SIGTERM and ignores SIGPIPE, and the child would otherwise inherit both.

---

## Chaos Engine

`core/chaos` runs one experiment at a time on its own worker thread:

```
steady state? (target UP, least recently disturbed) ── no ──▶ FAILED / refused
        │ yes
inject over SSH (fault command from chaos.json)
        │
poll every 250 ms ── registry status + remediations created after injection
        │              └─ timeline: detected, remediation state changes, healthy
        ▼
hypothesis  heals:         DOWN → remediation SUCCEEDED → UP within N s
            stays-healthy: never DOWN for duration_seconds
        │
revert (always, also on abort / shutdown) ──▶ PASSED | FAILED | ABORTED
```

- **Only remediations created after injection count**, so an old fix can't make an experiment pass.
- **A node that comes back without a successful fix fails** the `heals` hypothesis.
- **Engine shutdown runs first.** On shutdown the chaos engine stops before the other engines, while SSH still works, so a running fault is reverted.
- **Faults also revert on the node** after `duration_seconds`.
- **Clock and sleep are injected**, so the unit tests run whole experiments against a simulated fleet in milliseconds.

---

## Concurrency
| Thread | What it does |
|---|---|
| main | Runs `httplib::Server::listen`, which uses a worker pool for requests. Each open `/events` stream holds one worker (at most 8). |
| health monitor | One probe cycle every 5s. Probes run on short-lived `std::async` tasks, at most 16 at a time. |
| remediation worker | Runs queued remediations one at a time, outside the engine lock |
| chaos worker | Runs queued chaos experiments one at a time (only with `FLEET_CHAOS=1`) |
| signal | `SIGINT`/`SIGTERM` are blocked in every thread. This thread `sigwait`s for them and stops the server, so nothing runs inside an async signal handler. |

Shared state and how it's protected:

- **`NodeRegistry`** has one internal mutex. Health probes run **outside** the lock: the monitor takes a snapshot, probes, then applies the results keyed by `ip:port`. Nodes added or removed meanwhile are handled correctly, and a slow node never blocks the API.
- **`NodeStore`**, **`PrometheusTargets`**, **`AuditLogger`** and **`AuthGuard`** each serialise their own state with an internal mutex.
- **`MetricsRegistry`** uses atomics.
- **`EventBus`** has one mutex and a condition variable. Engine listeners publish to it **outside** the engines' own locks.

Every unit test also runs under ThreadSanitizer in CI. It already caught one real race: `std::gmtime`'s shared buffer in the audit logger.

---

## Shutdown

`SIGTERM` → the signal thread closes the `EventBus` (every open stream ends at once instead of waiting out its 15 s keep-alive) → `server.stop()` → `listen()` returns → `ChaosEngine::stop()` aborts and reverts any running fault → `HealthMonitor::stop()` wakes the monitor's sleep and joins it → `RemediationEngine::stop()` joins the worker → the destructors close SQLite. Exit code 0.
