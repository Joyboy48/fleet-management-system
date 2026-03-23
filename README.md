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
| Web Dashboard | http://localhost:8000/ | — |
| Fleet Controller API | http://localhost:8000 | — |
| Prometheus | http://localhost:9090 | — |
| Grafana | http://localhost:3001 | admin / admin |

> **Tip:** Set the `FLEET_API_KEY` environment variable before starting the controller to enable shared-secret API authentication (`X-API-Key` request header).

---

## REST API

### `GET /health`
Controller liveness check.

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
Execute a remote command via SSH.
```json
{
  "host": "192.168.1.10",
  "user": "admin",
  "password": "secret",
  "command": "df -h",
  "ssh_port": 22
}
```

### `DELETE /nodes/:name`
Remove a registered node. Optionally stops its Docker container via SSH.
```json
{ "ssh_user": "root", "ssh_password": "secret", "ssh_port": 22 }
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
│   ├── src/           main.cpp, health_checker.cpp, ssh_executor.cpp
│   ├── include/       health_checker.h, ssh_executor.h, httplib.h
│   ├── data/          nodes.json  (node registry)
│   └── Makefile
├── monitoring/
│   ├── prometheus.yml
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
└── docs/
    ├── architecture.md
    └── demo.md
```
