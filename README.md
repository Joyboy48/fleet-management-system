# Distributed Linux Fleet Management System

[![CI](https://github.com/Joyboy48/fleet-management-system/actions/workflows/ci.yml/badge.svg)](https://github.com/Joyboy48/fleet-management-system/actions/workflows/ci.yml)

A fleet controller in C++ that monitors Linux nodes, runs commands on them over
verified SSH, and **fixes failures by itself**. It detects the failure, runs a
runbook, and measures how long recovery took. Prometheus, Alertmanager and
Grafana are wired in.

![A node's exporter is killed; within two seconds the controller marks it DOWN, runs the restart-exporter runbook over SSH, and the node is UP again](docs/images/self-healing.gif)

<sub>Real capture of the demo stack's UI (slightly slowed): `node2`'s exporter is killed, the health monitor marks it DOWN, the `restart-exporter` runbook fixes it over SSH, and the recovery time is recorded. No human involved.</sub>

```
$ docker compose run --rm bench
run  node       detected      fixed      healthy  result
1    node1           0.9        1.1          2.9  healed (r-000001)
2    node2           0.8        1.1          2.9  healed (r-000002)
3    node3           1.1        1.3          3.1  healed (r-000003)
...
Healed 10/10 without a human.
MTTR (failure -> healthy): min 2.9s  p50 2.9s  p95 3.1s  max 3.1s  avg 3.0s
```

## Try it in 2 minutes

All you need is Docker.

```bash
git clone https://github.com/Joyboy48/fleet-management-system && cd fleet-management-system
docker compose up -d --build --wait          # controller, 5 nodes, Prometheus, Alertmanager, Grafana
docker compose exec controller cat /secrets/api_key   # paste it in when the console asks
```

Open **http://localhost:8000** for the console, then break something and watch the fleet fix itself live (or press <kbd>Ctrl</kbd>+<kbd>K</kbd> and type *break node2*):

```bash
docker compose exec node2 pkill node_exporter   # one node
docker compose run --rm bench                   # 10 timed failures across the fleet
docker compose run --rm --entrypoint fleet-gameday bench   # chaos game day + scorecard
```

| | URL |
|---|---|
| Dashboard + API | http://localhost:8000 |
| Grafana | http://localhost:3001 (anonymous view; admin / admin) |
| Prometheus | http://localhost:9090 |
| Alertmanager | http://localhost:9093 |

Port 8000 already in use? Run `FLEET_HTTP_PORT=8080 docker compose up -d --build --wait`. Stop with
`docker compose down`, or add `-v` to also delete the keys and data. The walkthrough is in [docs/demo.md](docs/demo.md).

**How the demo is secured:**
- Every port is bound to `127.0.0.1`.
- A one-time `init` container generates the API key and SSH keys, and pre-provisions each node's host key (each node can read only its own). The controller therefore checks host keys **strictly** (no trust-on-first-use).
- Nodes accept key-only SSH for one unprivileged user.
- The controller runs as a non-root user with a read-only filesystem and no Linux capabilities.
- No container gets the Docker socket. Failures are injected and repaired over SSH.

---

## Architecture

```mermaid
flowchart LR
    user(["Operator<br/>dashboard · curl"])

    subgraph monitoring["Monitoring"]
        prometheus["Prometheus"]
        alertmanager["Alertmanager"]
        grafana["Grafana"]
    end

    subgraph controller["Fleet controller · C++17"]
        api["REST API<br/>API key · audit log"]
        db[("SQLite")]
        health["Health monitor<br/>probes every node"]
        remediation["Remediation engine<br/>runbooks + guardrails"]
        chaos["Chaos engine<br/>experiments · game days"]
        ssh["SSH executor<br/>strict host keys"]
    end

    subgraph nodes["Nodes × 5"]
        exporter["node_exporter"]
        sshd["sshd<br/>key-only"]
    end

    user --> api
    api -.->|"live events (SSE)"| user
    grafana --> prometheus
    prometheus --> alertmanager
    alertmanager -->|webhook| api
    api --- db
    api --> remediation
    health -->|NodeDown| remediation
    chaos -.->|watches| health
    chaos -->|inject fault| ssh
    remediation -->|runbook| ssh
    ssh --> sshd
    health -->|"GET /metrics"| exporter
    prometheus -->|scrape| exporter
```

Two paths lead to a fix:
- **The health monitor** probes every node each cycle and raises `NodeDown` within seconds.
- **Prometheus alerts**, such as a full disk or high CPU, arrive through the Alertmanager webhook.

Both feed the **remediation engine**. It matches the alert to a runbook, applies its guardrails (dedupe, cooldown, per-node attempt cap, global circuit breaker) and runs the action over SSH. The **chaos engine** sits on top: it breaks a node on purpose through the same SSH path, then watches the other two components to judge whether the fleet healed.

| Component | Technology | Role |
|---|---|---|
| Fleet controller | C++17, cpp-httplib, libssh, SQLite | REST API, health monitor, remediation and chaos engines, SSH executor |
| Web console | React 19 + TypeScript + Vite, served by the controller | Live rack view, incidents with recovery traces, chaos experiments, activity log, per-node SSH terminal and metrics, command palette |
| Nodes | Docker, node_exporter, OpenSSH | Simulated Linux hosts |
| Prometheus + Alertmanager | Prometheus 2.x | Metrics, alert rules, webhook to the controller |
| Grafana | Grafana (auto-provisioned) | Metrics dashboards |

More detail, including threads, locking and shutdown order: [docs/architecture.md](docs/architecture.md).

## The console

![The console during a game day: node2 in the rack under a freeze-exporter fault with its runbook running, the incident list with recovery times, the chaos experiments and the activity log](docs/images/dashboard.png)

The UI is a React + TypeScript app that the controller serves at `/`. It doesn't poll: the controller pushes every change over **Server-Sent Events** (`GET /events`) as it happens. The header always says in one sentence how the fleet is doing.

- **Rack:** every node is a plate in a server rack, with a status LED that blinks on each health probe, live CPU and memory, and what it's doing right now. Colour only ever means state: green healthy, red down, amber being fixed, a lavender hatch for a chaos fault.
- **Incidents:** fixed automatically, mean recovery, waiting for approval and failed fixes. Each incident shows where its recovery time went (waiting, running the runbook, the node coming back), plus Approve and Reject for runbooks in `approve` mode.
- **Chaos experiments:** each fault with what it does and what should happen, *Run game day*, *Stop experiment*, a live step list for the running experiment, and the results.
- **Activity:** every incident, fix, experiment and SSH command, newest first, with filters.
- **Node drawer** (click a node): CPU and memory over 15 minutes from Prometheus, an SSH terminal with history, one-click faults for that node, and its incident history.
- **Command palette** (<kbd>Ctrl</kbd>+<kbd>K</kbd>): open any node, inject any fault into any node, run a game day, stop it, add a node.

If the event stream drops, the UI says so, falls back to polling, and reconnects on its own. On reconnect it resumes from the last event it saw (`Last-Event-ID`).

<details>
<summary>Grafana: node overview (auto-provisioned)</summary>

![Grafana dashboard with CPU, memory, disk and network panels for the five nodes](docs/images/grafana.png)

</details>

---

## Running Without Docker Compose (bare metal)

### 1. Install dependencies
```bash
./scripts/setup.sh
```

### 2. Start the full system
```bash
./scripts/start_system.sh
```

### 3. Stop everything
```bash
./scripts/stop_system.sh
```

---

## Access URLs

| Service | URL | Credentials |
|---|---|---|
| Web Dashboard | http://localhost:8000/ | API key (asked on first visit) |
| Fleet Controller API | http://localhost:8000 | `X-API-Key` header |
| Prometheus | http://localhost:9090 | — |
| Alertmanager | http://localhost:9093 | — |
| Grafana | http://localhost:3001 | admin / admin |

`start_system.sh` generates an API key on first run and stores it in
`controller/data/.api_key` (owner-only permissions, git-ignored).

---

## Self-Healing

The controller doesn't just alert when something breaks: it **fixes it, measures how long recovery took, and records everything.**

```
docker stop node2
  → health monitor sees node2 DOWN               (≤ 5 s)
  → NodeDown matches runbook "restart-exporter"  (mode: auto)
  → guardrails pass → docker start node2
  → node2 answers again → incident closed, recovery time recorded
```

**Two signal sources**
- **Health monitor:** catches a dead node within one probe cycle, long before a Prometheus alert would fire.
- **Alertmanager webhook** (`POST /alerts/webhook`): handles metric-based problems like a full disk or high CPU. It authenticates with `Authorization: Bearer <key>`.

**Runbooks** live in [`controller/config/runbooks.json`](controller/config/runbooks.json). Alerts only choose *which* runbook runs. They never supply commands.

| Runbook | Alert | Mode | Action |
|---|---|---|---|
| `restart-exporter` | `NodeDown` | **auto** | `docker start {{node}}` on the controller host |
| `clean-disk` | `DiskAlmostFull` | **approve** | Vacuum the journal and delete old temp files over SSH |
| `cpu-diagnostics` | `HighCpuUsage` | **dry-run** | Records the `ps` command it *would* run |

**Modes:** `auto` runs immediately. `approve` waits for someone to click Approve in the dashboard (or call `POST /remediations/:id/approve`). `dry-run` records what would have run, so you can build trust in a runbook before letting it act.

**Guardrails**, so automation can't make things worse:
- **One active fix per node per runbook.** Duplicate alerts are ignored while a fix is in progress.
- **Cooldown** between runs for the same node.
- **Max attempts per hour per node.** After that the engine stops and says *"needs a human"*.
- **Global circuit breaker.** If too many fixes run across the fleet in an hour, everything pauses.
- **Local actions run without a shell** (`fork`/`execvp` with an argv list). Template values (`{{node}}`, `{{ip}}`, `{{port}}`) come from validated registry data.
- **SSH actions** use the same verified-host-key, key-only SSH as `/command`.

**Observability**
- `fleet_remediations_total{runbook, result}` counts remediations by outcome.
- `fleet_recovery_seconds` (a summary) and `fleet_last_recovery_seconds` track time to recovery.
- Every state change is written to the audit log.

| Endpoint | Purpose |
|---|---|
| `POST /alerts/webhook` | Alertmanager receiver |
| `GET /remediations?limit=N` | Summary (counts, average and last recovery time) + recent remediations |
| `POST /remediations/:id/approve` · `/reject` | Decide on a pending remediation |
| `GET /runbooks` | Loaded runbooks |

---

## Chaos Mode

Self-healing you've never seen fail is self-healing you can't trust. Chaos mode breaks nodes **on purpose** and checks a hypothesis about what happens next:

![A game day in the console: kill-exporter, freeze-exporter and cpu-burn hit three different nodes one after another, the rack and activity log show each failure and fix, and the results end on 3 of 3 held](docs/images/chaos-gameday.gif)

```
$ docker compose run --rm --entrypoint fleet-gameday bench
Game day g-0001 started: kill-exporter, freeze-exporter, cpu-burn

  x-000001 kill-exporter    node1  passed  self-healed in 3.4s (detected 1.4s, fixed 1.7s)
  x-000002 freeze-exporter  node2  passed  self-healed in 8.1s (detected 4.1s, fixed 6.4s)
  x-000003 cpu-burn         node3  passed  stayed healthy for 15s under cpu-burn

Scorecard: 3 passed, 0 failed, 0 aborted · average self-heal 5.8s
```

| Fault | What it does | Hypothesis |
|---|---|---|
| `kill-exporter` | Crashes the exporter process | **heals** within 15 s |
| `freeze-exporter` | Hangs it (`SIGSTOP`): still running, answers nothing | **heals** within 15 s |
| `cpu-burn` | Every core at 100% | node **stays healthy** |

**It found a real bug on its first run.** The restart runbook checked *"is the process running?"*. A hung exporter is running, so the runbook reported success and left the node down. `freeze-exporter` failed its hypothesis. The runbook now checks that the exporter actually answers `/metrics` and kills it if it doesn't, and the experiment passes.

**How it works:**
1. **Steady state first.** It only breaks a node that is healthy, choosing the one disturbed longest ago (by an experiment or a remediation).
2. **Inject the fault** over SSH.
3. **Watch** the health monitor and the remediation engine, building a timeline: *injected → detected → remediation running → succeeded → healthy*.
4. **Judge the hypothesis** and record a verdict.

**Safety rails:**
- **Off by default.** It only runs with `FLEET_CHAOS=1`, and the experiments file must list `targets` explicitly.
- **Faults are config.** Like runbooks, the API only picks *which* fault runs, never *what* runs.
- **One experiment at a time.**
- **Stop experiment** (`POST /chaos/abort`) ends the current experiment, cancels the queue and reverts.
- **Faults undo themselves.** Each timed fault is reverted *on the node* after its duration, so a crashed controller can't leave a node broken (tested by `SIGKILL`ing the controller in the middle of a fault).
- **Everything is recorded.** Every experiment goes into the audit log and into `fleet_chaos_experiments_total{fault,result}`.

| Endpoint | Purpose |
|---|---|
| `GET /chaos` | Faults, targets, recent experiments with timelines, last game-day scorecard |
| `POST /chaos/experiments` | `{"fault": "...", "node": "..."}`. Leave out `node` to pick a target automatically |
| `POST /chaos/gameday` | Every fault once, each on a different node |
| `POST /chaos/abort` | Stop now and revert |

The console's **Chaos experiments** section lists each fault with its expected outcome, *Run game day*, *Stop experiment*, the results and a live step list for each experiment. Any node's drawer can also break that one node. Faults for the demo are in [`deploy/chaos.json`](deploy/chaos.json); the node side is [`deploy/node/fleet-chaos`](deploy/node/fleet-chaos).

---

## Security
The controller can run commands on your machines, so it is locked down by default:

| Protection | Details |
|---|---|
| **API key required** | The controller won't start without `FLEET_API_KEY` (min 16 chars). Keys are compared in constant time. |
| **Localhost only** | Listens on `127.0.0.1` unless `FLEET_BIND_ADDR` says otherwise. Disabling auth is only allowed on localhost. |
| **Brute-force lockout** | 10 bad keys from one IP within 60 s → `429` for the rest of the window. |
| **SSH host key verification** | Server keys are checked against `known_hosts`. A **changed** key is always refused (possible MITM). |
| **SSH keys, not passwords** | Password auth is off unless `FLEET_ALLOW_SSH_PASSWORD=1`. The key path is controller config, never request input. |
| **Fleet-only commands** | `/command` only targets **registered** nodes, so the controller can't be used to pivot to other hosts. |
| **Input validation** | Node names, hosts and SSH users are checked against strict patterns. Bodies are capped at 64 KB and commands at 4 KB. |
| **Audit trail** | Commands, registrations, deletions, denied targets and failed logins go to `controller/data/audit.log` (JSON lines). The API key itself is never logged. |
| **Timeouts and output limits** | SSH commands time out (default 30 s). Output is capped at 1 MiB per stream. |
| **Security headers** | `nosniff`, `X-Frame-Options: DENY`, `Referrer-Policy: no-referrer`, and a single allowed CORS origin. |

### Configuration

| Variable | Default | Purpose |
|---|---|---|
| `FLEET_API_KEY` | — (required) | Shared secret for the `X-API-Key` header. Generate with `openssl rand -hex 24`. |
| `FLEET_API_KEY_FILE` | — | Read the key from a file instead (Docker/Kubernetes secrets), so it never shows up in `docker inspect`. |
| `FLEET_BIND_ADDR` | `127.0.0.1` | Interface to listen on. |
| `FLEET_PORT` | `8000` | HTTP port. |
| `FLEET_CORS_ORIGIN` | `http://localhost:8000` | Allowed browser origin. |
| `FLEET_SSH_KEY` | — | Private key the controller uses (agent and `~/.ssh/id_*` are tried first). |
| `FLEET_SSH_KNOWN_HOSTS` | `~/.ssh/known_hosts` | Where trusted host keys live. |
| `FLEET_SSH_HOST_KEY_POLICY` | `strict` | `strict` = the key must already be known. `accept-new` = trust on first use (`start_system.sh` uses this for local demo nodes). |
| `FLEET_ALLOW_SSH_PASSWORD` | off | Set to `1` to allow SSH password auth. |
| `FLEET_SSH_TIMEOUT` | `30` | Seconds before an SSH command is aborted. |
| `FLEET_HEALTH_INTERVAL` | `5` | Seconds between health checks (1–300). The compose demo uses `2`. |
| `FLEET_CHAOS` | off | Set to `1` to enable chaos experiments (the compose demo does). |
| `FLEET_CHAOS_FILE` | `controller/config/chaos.json` | Chaos experiments. Required when chaos is on; must name its `targets`. |
| `FLEET_ALLOW_NO_AUTH` | off | Set to `1` to run without an API key (**local development only**). |
| `FLEET_DASHBOARD_DIR` | `dashboard/dist` | The built web UI. Without it, `/` serves a short "not built yet" page and the API still works. |
| `FLEET_PROMETHEUS_URL` | `http://localhost:9090` | Where the **browser** reaches Prometheus (for the per-node metrics). Must be `http(s)://`. |
| `FLEET_GRAFANA_URL` | `http://localhost:3001` | Where the browser reaches Grafana (the top-bar link). |
| `FLEET_RUNBOOKS` | `controller/config/runbooks.json` | Self-healing runbooks. If the default file is missing, self-healing is off. If this variable points to a missing file, or the file is invalid, startup stops. |

---

## Building and Testing

The controller builds with CMake. `make` in `controller/` is a thin wrapper around it.

```bash
cd controller
make          # build ./controller
make test     # 139 unit tests (GoogleTest)
make asan     # unit tests under AddressSanitizer + UndefinedBehaviorSanitizer
make tsan     # unit tests under ThreadSanitizer
```

The web UI needs Node.js 20 or newer:

```bash
cd dashboard
npm ci
npm run dev        # http://localhost:5173, API calls proxied to the controller on :8000
                   # (FLEET_API=http://localhost:8080 npm run dev for another port)
npm test           # parser + state reducer tests (Vitest)
npm run build      # type-check, then build dashboard/dist for the controller to serve
```

End-to-end checks build the controller, start a real `sshd` and run 62 checks against the live API, including the live event stream and a live self-heal (a real exporter is killed and must be restarted and measured back to healthy):

```bash
docker run --rm -v "$PWD:/src:ro" ubuntu:24.04 bash /src/tests/security_smoke.sh
```

**CI** (GitHub Actions) runs on every push and pull request:

| Job | What it checks |
|---|---|
| Build + unit tests | Compiles with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror` and runs all unit tests |
| Sanitizers | Unit tests under ASan+UBSan and under TSan |
| End-to-end | `tests/security_smoke.sh`: security checks against a real SSH server, the live event stream, plus a live self-healing scenario |
| Web UI | `tsc` strict type-check, Vitest unit tests and a production build of `dashboard/` |
| Docker demo | `docker compose up --build --wait`, then the benchmark kills 5 exporters and every one must self-heal, then a chaos game day where every hypothesis must hold |
| Config lint | `promtool`, `amtool` and `docker compose config` on every Prometheus, Alertmanager and compose file |

See [docs/architecture.md](docs/architecture.md) for the module layout and threading model.

---

## REST API

Every endpoint except `/health` and `/metrics` needs the header `X-API-Key: <key>`.

### `GET /health`
Controller liveness check (public).

### `GET /metrics`
Controller metrics in Prometheus format (public, scraped by Prometheus).

### `GET /audit`
The last 50 audit log entries.

### `GET /nodes`
Returns all registered nodes and their health status.
```json
[
  { "name": "node1", "ip": "localhost", "port": 9101, "status": "UP" },
  { "name": "node3", "ip": "localhost", "port": 9103, "status": "DOWN" }
]
```

### `POST /register`
Register a new node. Updates both the in-memory registry and Prometheus `targets.json`.
```json
{ "name": "node6", "ip": "localhost", "port": 9106 }
```

### `POST /command`
Run a command over SSH on a **registered** node. Identify the node by `node` (its name) or by `host` (its registered IP).
```json
{ "node": "node1", "user": "admin", "command": "df -h", "ssh_port": 22 }
```
Response (`502` if SSH fails, `504` on timeout, `403` if the target isn't in the fleet):
```json
{
  "node": "node1", "host": "192.168.1.10", "command": "df -h",
  "ok": true, "exit_status": 0,
  "stdout": "...", "stderr": "", "truncated": false,
  "output": "stdout + stderr combined"
}
```

### `DELETE /nodes/:name`
Remove a registered node. Optionally stops its Docker container via SSH.
```json
{ "ssh_user": "root", "ssh_port": 22 }
```

### `GET /events`
A live stream of everything that changes, as [Server-Sent Events](https://html.spec.whatwg.org/multipage/server-sent-events.html). This is what the UI runs on.
```bash
curl -N -H "X-API-Key: $KEY" http://localhost:8000/events
```
```
event: node
id: 42
data: {"kind":"status","from":"UP","node":{"name":"node2","status":"DOWN",...}}
```
| Event | When | Data |
|---|---|---|
| `hello` | On connect | Current last event id |
| `probe` | Every health cycle | Each node's status |
| `node` | A node is registered, removed, or changes status | The node, and its previous status |
| `remediation` | A remediation changes state or the node recovers | The remediation and the new summary |
| `chaos` | An experiment or game day moves on | The experiment, whether chaos is busy, the game-day scorecard |
| `command` | Someone runs an SSH command | Node, user, the command (first 200 characters), exit status. **Never the output.** |
| `resync` | You missed events (fell behind, or the controller restarted) | Re-fetch the state you care about |

Reconnect with `Last-Event-ID` (or `?since=<id>`) to resume where you left off. The controller keeps the last 512 events, allows 8 open streams (`503` beyond that), and sends a keep-alive comment every 15 s.

### `GET /ui/config`
What the UI needs to know: `prometheus_url`, `grafana_url`, `health_interval_seconds`, `chaos_enabled`, and whether events are on.

---

## Technologies

- **C++17 + CMake** — Fleet Controller (REST API + health monitor + SSH executor)
- **React 19 + TypeScript + Vite** — the web console, live over Server-Sent Events
- **SQLite** — Node registry with versioned schema migrations
- **GoogleTest + sanitizers + GitHub Actions** — Unit tests, ASan/UBSan/TSan, CI
- **Docker** — Simulated Linux nodes running Prometheus Node Exporter
- **Prometheus** — Metrics scraping + time-series storage
- **Grafana** — Dashboard visualization (auto-provisioned)
- **libssh** — SSH command execution
- **cpp-httplib** — Header-only C++ HTTP server

---

## Project Structure

```
fleet-management-system/
├── controller/
│   ├── src/
│   │   ├── main.cpp       wiring, signal handling
│   │   ├── app/           config (FLEET_* environment)
│   │   ├── api/           auth_guard, routes, json_views
│   │   ├── core/          node, validation, node_registry, health_monitor,
│   │   │                  runbook, remediation_engine, chaos
│   │   └── infra/         node_store (SQLite), ssh_executor, prometheus_targets,
│   │                      audit_logger, metrics, runbook_loader, chaos_loader,
│   │                      action_executor, event_bus (live events)
│   ├── config/        runbooks.json (self-healing)
│   ├── tests/         GoogleTest unit tests
│   ├── third_party/   httplib.h
│   ├── data/          nodes.db, audit.log, .api_key  (runtime, git-ignored)
│   ├── CMakeLists.txt
│   └── Makefile       wrapper: make / test / asan / tsan
├── docker-compose.yml   one-command demo
├── deploy/              demo images and configs
│   ├── controller.Dockerfile, node.Dockerfile
│   ├── bin/             fleet-init (keys), fleet-seed (register), fleet-bench (benchmark),
│   │                    fleet-gameday (chaos scorecard)
│   ├── node/            sshd_config, entrypoint, fleet-start-exporter, fleet-chaos
│   ├── runbooks.json, chaos.json, prometheus.yml, alertmanager.yml
│   └── grafana/provisioning/
├── .github/workflows/ci.yml
├── monitoring/
│   ├── prometheus.yml
│   ├── alerts.yml, alertmanager.yml
│   ├── targets.json   (Prometheus file_sd targets)
│   └── grafana/
│       ├── provisioning/
│       │   ├── datasources/prometheus.yml
│       │   └── dashboards/dashboard.yml
│       └── dashboards/fleet_overview.json
├── dashboard/           web console (React + TypeScript + Vite)
│   ├── src/api/         REST client, SSE parser, reconnecting event stream
│   ├── src/state/       fleet reducer (pure, unit-tested), hooks, Prometheus metrics
│   ├── src/components/  Rack, Incidents, ChaosLab, ActivityFeed,
│   │                    NodeDrawer, CommandPalette, TopBar, dialogs
│   └── dist/            build output served by the controller (git-ignored)
├── scripts/
│   ├── start_system.sh
│   ├── stop_system.sh
│   ├── setup.sh
│   └── capture_readme_media.py   (regenerates docs/images from the demo stack)
├── tests/
│   └── security_smoke.sh
└── docs/
    ├── architecture.md
    ├── demo.md
    └── images/        screenshots and GIFs used in this README
```
