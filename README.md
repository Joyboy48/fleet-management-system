# Distributed Linux Fleet Management System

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

### Tests

```bash
# Builds the controller, starts a real sshd and runs 31 security checks
docker run --rm -v "$PWD:/src:ro" ubuntu:24.04 bash /src/tests/security_smoke.sh
```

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

- **C++17** — Fleet Controller (REST API + health monitor + SSH executor)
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
│   ├── src/           main.cpp, config.cpp, ssh_executor.cpp, health_checker.cpp,
│   │                  sqlite_db.cpp, audit_logger.cpp, metrics.cpp
│   ├── include/       matching headers + httplib.h
│   ├── data/          nodes.db (SQLite registry), audit.log, .api_key  (runtime, git-ignored)
│   └── Makefile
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
