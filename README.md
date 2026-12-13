# Distributed Linux Fleet Management System

[![CI](https://github.com/Joyboy48/fleet-management-system/actions/workflows/ci.yml/badge.svg)](https://github.com/Joyboy48/fleet-management-system/actions/workflows/ci.yml)

A centralized platform to monitor and manage multiple Linux nodes remotely,
collecting and visualizing system metrics using Prometheus and Grafana.

---

## System Components

| Component | Technology | Role |
|---|---|---|
| Fleet Controller | C++ / cpp-httplib | REST API, health monitoring, SSH executor |
| Node Exporters | Docker / Prometheus node_exporter | Expose system metrics |
| Prometheus | Prometheus 2.x | Metrics collection + time-series DB |
| Grafana | Grafana | Metrics visualization |
| Web Dashboard | HTML/CSS/JS | Fleet management UI |

---

## Quick Start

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
| Web Dashboard | http://localhost:8000/ | API key (🔑 button) |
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
| `FLEET_BIND_ADDR` | `127.0.0.1` | Interface to listen on. |
| `FLEET_PORT` | `8000` | HTTP port. |
| `FLEET_CORS_ORIGIN` | `http://localhost:8000` | Allowed browser origin. |
| `FLEET_SSH_KEY` | — | Private key the controller uses (agent and `~/.ssh/id_*` are tried first). |
| `FLEET_SSH_KNOWN_HOSTS` | `~/.ssh/known_hosts` | Where trusted host keys live. |
| `FLEET_SSH_HOST_KEY_POLICY` | `strict` | `strict` = the key must already be known. `accept-new` = trust on first use (`start_system.sh` uses this for local demo nodes). |
| `FLEET_ALLOW_SSH_PASSWORD` | off | Set to `1` to allow SSH password auth. |
| `FLEET_SSH_TIMEOUT` | `30` | Seconds before an SSH command is aborted. |
| `FLEET_ALLOW_NO_AUTH` | off | Set to `1` to run without an API key (**local development only**). |
| `FLEET_RUNBOOKS` | `controller/config/runbooks.json` | Self-healing runbooks. If the default file is missing, self-healing is off. If this variable points to a missing file, or the file is invalid, startup stops. |

---

## Building and Testing

The controller builds with CMake. `make` in `controller/` is a thin wrapper around it.

```bash
cd controller
make          # build ./controller
make test     # 105 unit tests (GoogleTest)
make asan     # unit tests under AddressSanitizer + UndefinedBehaviorSanitizer
make tsan     # unit tests under ThreadSanitizer
```

End-to-end checks build the controller, start a real `sshd` and run 56 checks against the live API, including a live self-heal (a real exporter is killed and must be restarted and measured back to healthy):

```bash
docker run --rm -v "$PWD:/src:ro" ubuntu:24.04 bash /src/tests/security_smoke.sh
```

**CI** (GitHub Actions) runs on every push and pull request:

| Job | What it checks |
|---|---|
| Build + unit tests | Compiles with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror` and runs all unit tests |
| Sanitizers | Unit tests under ASan+UBSan and under TSan |
| End-to-end | `tests/security_smoke.sh`: security checks against a real SSH server, plus a live self-healing scenario |
| Config lint | `promtool check config` / `check rules` on the Prometheus config and alerts |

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

---

## Technologies

- **C++17 + CMake** — Fleet Controller (REST API + health monitor + SSH executor)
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
│   │   ├── api/           auth_guard, routes
│   │   ├── core/          node, validation, node_registry, health_monitor
│   │   └── infra/         node_store (SQLite), ssh_executor, prometheus_targets,
│   │                      audit_logger, metrics
│   ├── tests/         GoogleTest unit tests
│   ├── third_party/   httplib.h
│   ├── data/          nodes.db, audit.log, .api_key  (runtime, git-ignored)
│   ├── CMakeLists.txt
│   └── Makefile       wrapper: make / test / asan / tsan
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
├── dashboard/
│   └── index.html     (Web UI)
├── scripts/
│   ├── start_system.sh
│   ├── stop_system.sh
│   └── setup.sh
├── tests/
│   └── security_smoke.sh
└── docs/
    ├── architecture.md
    └── demo.md
```
