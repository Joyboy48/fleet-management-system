# Demo Guide

Everything runs in Docker: the controller, five nodes, Prometheus, Alertmanager
and Grafana. All you need is Docker with Compose v2.

## 1. Start

```bash
docker compose up -d --build --wait
```

The first run builds two images, which takes about 2 minutes. Then:

1. `init` generates the API key, the controller's SSH key, and one SSH host key per node. It writes them to Docker volumes and exits. Later runs reuse them.
2. The `controller` and five `node`s start. Each node runs `node_exporter` plus an `sshd` that accepts only the controller's key, for the unprivileged user `fleet`.
3. `seed` registers the five nodes through the API and exits.
4. Prometheus, Alertmanager and Grafana start, already wired to the controller.

`docker compose ps -a` should show `init` and `seed` as *Exited (0)*, and everything else as *Up*.

> Port 8000 already in use? Prefix the commands with `FLEET_HTTP_PORT=8080`, and use that port below.

## 2. Open the dashboard

```bash
docker compose exec controller cat /secrets/api_key
```

Open http://localhost:8000 and paste the key when it asks (the 🔑 button changes it later). The pill at the top should say **LIVE**, and the map should show all five nodes green, with a probe pulse going out to each of them every 2 seconds.

Keep this tab next to your terminal for the rest of the demo. Everything below shows up in it live. Press <kbd>Ctrl</kbd>+<kbd>K</kbd> any time for the command palette, and click a node for its metrics and an SSH terminal.

## 3. Break a node and watch it heal

```bash
docker compose exec node2 pkill node_exporter
```

Within about 3 seconds:

1. The health monitor sees `node2` stop answering and raises **NodeDown**.
2. The `restart-exporter` runbook (mode `auto`) runs `fleet-start-exporter` on node2 over SSH, with strict host-key checking.
3. node2 answers again. The incident closes with its recovery time.

On the map, node2 turns red and shakes, an amber beam shows the fix going out, and the node comes back with a green burst and its recovery time. The live feed tells the same story line by line, and the **Self-Healing** panel records the remediation and its recovery time. The controller log shows the same:

```bash
docker compose logs -f controller
# [HEALTH] node2: UP -> DOWN
# [HEAL] r-000001 restart-exporter on node2: queued
# [HEAL] r-000001 restart-exporter on node2: running
# [HEAL] r-000001 restart-exporter on node2: succeeded
# [HEALTH] node2: DOWN -> UP
# [HEAL] r-000001 node2 recovered in 2.0s
```

**Guardrails in action:** kill the same node again within 10 s and the fix is **skipped (cooldown)**, because the controller won't hammer a node with repeated fixes. The node isn't forgotten, though. After a minute Prometheus fires its own `NodeDown`, Alertmanager delivers it to the webhook, the cooldown has passed by then, and the second signal path fixes it (about 90 s later in our runs).

## 4. Benchmark it

```bash
docker compose run --rm bench        # 10 runs; pass a number for more or fewer
```

The benchmark kills `node_exporter` on each node in turn. For each run it measures three times from the moment of the failure:

- when the controller noticed (**detected**)
- when the fix finished (**fixed**)
- when the node was healthy again (**MTTR**)

It exits non-zero unless every run self-healed, so CI runs it as a test. Typical result on a laptop:

```
Healed 10/10 without a human.
MTTR (failure -> healthy): min 2.9s  p50 2.9s  p95 3.1s  max 3.1s  avg 3.0s
```

Most of that time is the health-check interval (`FLEET_HEALTH_INTERVAL=2` in the demo, `5` by default). The fix itself takes about 0.2 s.

## 5. Approvals and dry-runs

Not every fix should run automatically. Send an alert through Alertmanager the way Prometheus would:

```bash
curl -s -XPOST localhost:9093/api/v2/alerts -H 'Content-Type: application/json' \
  -d '[{"labels":{"alertname":"HighCpuUsage","instance":"node3:9100","severity":"warning"}}]'
```

After Alertmanager's 10 s grouping delay, the dashboard shows a **dry_run** remediation. `cpu-diagnostics` records the `ps` command it *would* have run, without running it. Runbooks in `approve` mode, such as `clean-disk`, instead wait for someone to click **Approve** or **Reject**. If the alert resolves first, the pending fix is cancelled.

The runbooks live in [`deploy/runbooks.json`](../deploy/runbooks.json). Edit them, then run `docker compose up -d --build controller`.

## 6. Chaos game day

In the **Chaos Lab** panel, click **Run game day** (or press <kbd>Ctrl</kbd>+<kbd>K</kbd> and type *game*), or run:

```bash
docker compose run --rm --entrypoint fleet-gameday bench
```

Each fault in [`deploy/chaos.json`](../deploy/chaos.json) runs once, on a different healthy node. For each one you see a live timeline (*injected → detected → remediation running → succeeded → healthy*) and a verdict against its hypothesis. The run ends with a scorecard, and the command exits non-zero if any hypothesis failed, so CI uses it as a test.

To break one node by hand, click it and pick a fault under **Break it**. Try the **ABORT** button during a `cpu-burn`: the experiment is marked *aborted* and the load disappears within a second. Faults also time out on the node itself, so even `docker compose kill controller` in the middle of an experiment can't leave a node broken.

To see a failed hypothesis, make the restart runbook naive again. In [`deploy/node/fleet-start-exporter`](../deploy/node/fleet-start-exporter), replace the `answers` health check with a plain `pgrep`. Rebuild with `docker compose up -d --build`, run the game day, and watch `freeze-exporter` fail: the runbook reports success while the node stays down. That's the bug chaos mode found in this project.

## 7. Metrics and Grafana
- **Grafana:** http://localhost:3001 (anonymous view, or admin / admin) has the *Fleet — Node Overview* dashboard.
- **Prometheus:** http://localhost:9090. Try `fleet_recovery_seconds_sum / fleet_recovery_seconds_count` (mean time to recovery) or `fleet_remediations_total` and `fleet_chaos_experiments_total`.
- **Audit log:** `GET /audit` with the API key lists every remediation step.
- **Live events:** `curl -N -H "X-API-Key: $KEY" localhost:8000/events` shows the same stream the UI runs on.

## 8. Stop

```bash
docker compose down        # keeps keys, registered nodes and the audit log
docker compose down -v     # deletes them too
```

## Running without Docker Compose

`scripts/setup.sh` and `scripts/start_system.sh` run the same system directly on a Linux host. See the main [README](../README.md).
