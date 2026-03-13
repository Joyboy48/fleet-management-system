# System Architecture

## High-Level Architecture

```
                    ┌─────────────────────────────────────┐
                    │       Fleet Controller (C++)         │
                    │                                     │
                    │  ┌───────────────────────────────┐  │
                    │  │ Node Registry (nodes.json)    │  │
                    │  │ Health Monitor (mutex thread) │  │
                    │  │ SSH Executor (libssh)         │  │
                    │  │ Prometheus Target Manager     │  │
                    │  │ REST API (:8000)               │  │
                    │  └───────────────────────────────┘  │
                    └──────────────┬──────────────────────┘
                                   │ HTTP REST API
               ┌───────────────────┼───────────────────┐
               ▼                   ▼                   ▼
         Web Dashboard         Prometheus          SSH Targets
         (index.html)        (:9090)
               │                   │
               │          file_sd_configs
               │             targets.json
               │                   │ scrape every 15s
               │                   ▼
               │         ┌─────────────────┐
               └────────▶│    Grafana       │
                         │    (:3000)       │
                         └────────┬────────┘
                                  │
              ┌───────────────────┼───────────────────────┐
              ▼                   ▼                       ▼
           node1               node2        …           node5
      (Docker :9101)      (Docker :9102)           (Docker :9105)
        /metrics             /metrics                 /metrics
```

---

## Monitoring Flow

1. Docker containers run `prom/node-exporter`, exposing metrics at `:910N/metrics`
2. Prometheus reads `targets.json` (file-based service discovery) and scrapes every 15s
3. Prometheus stores metrics in its time-series database
4. Grafana queries Prometheus and renders the Fleet Overview dashboard (auto-provisioned)
5. The web dashboard embeds Grafana via iframe

---

## Fleet Control Flow

1. Controller loads `data/nodes.json` on startup
2. Background thread checks `GET /metrics` on each node every 5s (with 3s timeout)
3. Status transitions (UP→DOWN, DOWN→UP) are logged with timestamps
4. `POST /register` adds a node to both the in-memory registry and `targets.json`
5. Prometheus auto-discovers the new target within 10s (file_sd refresh_interval)
6. `POST /command` opens a libssh session and runs the command, capturing stdout+stderr

---

## Thread Safety

The `nodes` vector is shared between:
- The HTTP request handlers (read in `GET /nodes`, write in `POST /register`)
- The health monitor thread (writes `node.status` every 5s)

A single `std::mutex nodes_mutex` protects all accesses.
The health checker performs HTTP checks *outside* the lock and only acquires it to write results, minimizing contention.
