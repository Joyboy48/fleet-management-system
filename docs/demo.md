# Demo Guide

## Step 1: Start the Fleet System

```bash
./scripts/start_system.sh
```

This starts: Node Exporter containers → Prometheus → Grafana → Fleet Controller.

Output shows PIDs and access URLs.

---

## Step 2: Open the Web Dashboard

Open in your browser:
```
file:///home/joyboy/fleet-management-system/dashboard/index.html
```

The dashboard shows all 5 nodes with live UP/DOWN status, auto-refreshing every 5s.

---

## Step 3: Check Fleet Controller API directly

```bash
curl -s http://localhost:8000/nodes | python3 -m json.tool
```

Expected:
```json
[
  {"name": "node1", "ip": "localhost", "port": 9101, "status": "UP"},
  ...
]
```

---

## Step 4: Check Prometheus Targets

Open: http://localhost:9090/targets

All 5 nodes should appear as **UP**.

---

## Step 5: View Metrics in Grafana

Open: http://localhost:3000  (admin / admin)

The **Fleet — Node Overview** dashboard is pre-loaded with panels for:
- CPU Usage & IO Wait
- Memory Usage (% and bytes)
- Disk Usage & I/O
- Network Traffic
- System Load Average
- Node Uptime

---

## Step 6: Simulate Node Failure

Stop a node container:
```bash
docker stop node3
```

Within ~10s, the controller detects the failure (health check timeout).

Expected output in controller logs:
```
[2026-03-12 15:30:00] [HEALTH] node3 -> UP -> DOWN
```

The web dashboard badge for node3 turns red. Prometheus marks it as DOWN.

---

## Step 7: Restore the Node

```bash
docker start node3
```

Within ~10s, node3 comes back UP. The controller logs the transition:
```
[2026-03-12 15:31:05] [HEALTH] node3 -> DOWN -> UP
```

---

## Step 8: Register a New Node

Via the web dashboard's **Register Node** form, or via curl:
```bash
curl -X POST http://localhost:8000/register \
  -H "Content-Type: application/json" \
  -d '{"name":"node6","ip":"localhost","port":9106}'
```

The node is immediately added to the in-memory registry, `nodes.json`, and `targets.json`.
Prometheus picks it up within 10s.

---

## Step 9: Execute Remote SSH Command

Via the web dashboard's **SSH Command** form, or via curl:
```bash
curl -X POST http://localhost:8000/command \
  -H "Content-Type: application/json" \
  -d '{
    "host": "localhost",
    "user": "your_username",
    "password": "your_password",
    "command": "uptime",
    "ssh_port": 22
  }'
```

Response contains stdout and (if any) stderr from the remote machine.

---

## Step 10: Stop Everything

```bash
./scripts/stop_system.sh
```
