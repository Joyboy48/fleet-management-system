#!/bin/bash
set -e

# Resolve the project root relative to this script — works from anywhere
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

echo "============================================"
echo "  Fleet Management System — Starting Up"
echo "============================================"
echo "Project root: $PROJECT_ROOT"
echo ""

# ── Prometheus binary detection ─────────────────────────────────────────────
if [ -z "$PROMETHEUS_PATH" ]; then
    if command -v prometheus &>/dev/null; then
        PROMETHEUS_PATH="$(command -v prometheus)"
    elif ls "$HOME"/prometheus-*.linux-amd64/prometheus 2>/dev/null | head -1 | grep -q prometheus; then
        PROMETHEUS_PATH="$(ls "$HOME"/prometheus-*.linux-amd64/prometheus 2>/dev/null | head -1)"
    else
        echo "[ERROR] Prometheus not found. Set PROMETHEUS_PATH env var or install it."
        exit 1
    fi
fi
echo "[INFO] Using Prometheus: $PROMETHEUS_PATH"

# ── API key ──────────────────────────────────────────────────────────────────
# The controller refuses to start without one, and Alertmanager reads it from
# this file to call the self-healing webhook, so it must exist before either
# starts. Use FLEET_API_KEY if set, otherwise reuse (or create) a random key.
API_KEY_FILE="$PROJECT_ROOT/controller/data/.api_key"
mkdir -p "$(dirname "$API_KEY_FILE")"
if [ -n "$FLEET_API_KEY" ]; then
    ( umask 077; printf '%s' "$FLEET_API_KEY" > "$API_KEY_FILE" )
elif [ ! -s "$API_KEY_FILE" ]; then
    ( umask 077; head -c 24 /dev/urandom | od -An -tx1 | tr -d ' \n' > "$API_KEY_FILE" )
    echo "[INFO] Generated a new API key in controller/data/.api_key"
fi
FLEET_API_KEY="$(cat "$API_KEY_FILE")"
export FLEET_API_KEY

# ── Stop any leftover processes ──────────────────────────────────────────────
echo ""
echo "[STEP 1] Stopping previous instances..."
pkill -f "fleet-management-system/controller/controller" 2>/dev/null || true
pkill -f "prometheus" 2>/dev/null || true
sleep 1

# ── Start Docker node-exporter containers ────────────────────────────────────
# Read node definitions from nodes.json to stay in sync with the registry.
# Fall back to 5 default nodes if the file is missing or empty.
echo ""
echo "[STEP 2] Starting Docker node-exporter containers..."

NODES_DB="$PROJECT_ROOT/controller/data/nodes.db"
NODES_JSON="$PROJECT_ROOT/controller/data/nodes.json"
NODE_PAIRS=""

# Priority 1: Read from SQLite DB (source of truth after migration)
if [ -f "$NODES_DB" ] && command -v sqlite3 &>/dev/null; then
    NODE_PAIRS=$(sqlite3 "$NODES_DB" "SELECT name || ':' || port FROM nodes;" 2>/dev/null) || NODE_PAIRS=""
fi

# Priority 2: Fall back to nodes.json
if [ -z "$NODE_PAIRS" ] && [ -f "$NODES_JSON" ] && command -v python3 &>/dev/null; then
    NODE_PAIRS=$(python3 -c "
import json, sys
try:
    data = json.load(open('$NODES_JSON'))
    for n in data:
        print(n['name'] + ':' + str(n['port']))
except Exception as e:
    sys.exit(1)
" 2>/dev/null) || NODE_PAIRS=""
fi

# Priority 3: Hard-coded defaults (fresh install)
if [ -z "$NODE_PAIRS" ]; then
    NODE_PAIRS="node1:9101
node2:9102
node3:9103
node4:9104
node5:9105"
fi

while IFS=: read -r node_name node_port; do
    if docker start "$node_name" 2>/dev/null; then
        echo "  $node_name → localhost:${node_port} (restarted)"
    elif docker run -d -p "${node_port}:9100" --name "$node_name" \
            quay.io/prometheus/node-exporter:v1.8.2 2>/tmp/docker_err.txt; then
        echo "  $node_name → localhost:${node_port} (created)"
    else
        echo "  [ERROR] Failed to start $node_name on port ${node_port}: $(cat /tmp/docker_err.txt)"
    fi
done < <(echo -e "$NODE_PAIRS")
sleep 2

# ── Start Prometheus ─────────────────────────────────────────────────────────
echo ""
echo "[STEP 3] Starting Prometheus..."
# Change to monitoring/ directory so the relative targets.json path in prometheus.yml resolves correctly
cd "$PROJECT_ROOT/monitoring"
"$PROMETHEUS_PATH" \
    --config.file="$PROJECT_ROOT/monitoring/prometheus.yml" \
    --storage.tsdb.path="$PROJECT_ROOT/monitoring/data" \
    --web.listen-address="0.0.0.0:9090" \
    --log.level=warn &
PROM_PID=$!
echo "  Prometheus PID: $PROM_PID"
cd "$PROJECT_ROOT"
sleep 2

# ── Start Alertmanager ────────────────────────────────────────────────────────
echo ""
echo "[STEP 3b] Starting Alertmanager (port 9093)..."
AM_PATH="$(ls "$HOME"/alertmanager-*.linux-amd64/alertmanager 2>/dev/null | head -1)"
if [ -n "$AM_PATH" ]; then
    "$AM_PATH" \
        --config.file="$PROJECT_ROOT/monitoring/alertmanager.yml" \
        --storage.path="$PROJECT_ROOT/monitoring/data/alertmanager" \
        --web.listen-address="0.0.0.0:9093" \
        --log.level=warn &>/tmp/alertmanager.log &
    AM_PID=$!
    echo "  Alertmanager PID: $AM_PID"
else
    echo "  [WARN] Alertmanager binary not found. Run ./scripts/setup.sh to install."
fi

# ── Start Grafana ─────────────────────────────────────────────────────────────
echo ""
echo "[STEP 4] Starting Grafana (port 3001)..."
GRAFANA_PROVISIONING="$PROJECT_ROOT/monitoring/grafana/provisioning"

if command -v grafana-server &>/dev/null; then
    GRAFANA_INI="$PROJECT_ROOT/monitoring/grafana/grafana-override.ini"
    mkdir -p "$PROJECT_ROOT/monitoring/grafana/data"

    grafana-server \
        --config="$GRAFANA_INI" \
        --homepath=/usr/share/grafana \
        cfg:default.paths.provisioning="$GRAFANA_PROVISIONING" \
        cfg:default.server.http_port=3001 \
        cfg:default.security.allow_embedding=true \
        cfg:default.security.cookie_samesite=disabled \
        cfg:default.auth.anonymous.enabled=true \
        cfg:default.auth.anonymous.org_name="Main Org." \
        cfg:default.auth.anonymous.org_role=Viewer \
        cfg:default.log.level=warn \
        &>/tmp/grafana.log &
    GRAFANA_PID=$!
    echo "  Grafana PID: $GRAFANA_PID"
else
    echo "  [WARN] grafana-server not found — skipping. Install with: sudo apt install grafana"
fi
sleep 3

# ── Build and start Fleet Controller ─────────────────────────────────────────
echo ""
echo "[STEP 5] Building Fleet Controller..."
cd "$PROJECT_ROOT/controller"
if ! make 2>&1; then
    echo "[ERROR] Build failed — aborting."
    exit 1
fi
echo "  Build successful."

# The web UI is a Vite app; the controller serves dashboard/dist.
if command -v npm >/dev/null 2>&1; then
    echo "  Building the web UI..."
    if ! (cd "$PROJECT_ROOT/dashboard" && npm ci --no-audit --no-fund --loglevel=error && npm run build --silent) >/tmp/dashboard-build.log 2>&1; then
        echo "  [WARN] Web UI build failed (see /tmp/dashboard-build.log). The API still works."
    fi
elif [ ! -f "$PROJECT_ROOT/dashboard/dist/index.html" ]; then
    echo "  [WARN] npm not found: the web UI is not built (install Node.js 20+). The API still works."
fi

echo ""
echo "[STEP 6] Starting Fleet Controller..."
# Local demo nodes have no pre-recorded host keys; trust on first use.
export FLEET_SSH_HOST_KEY_POLICY="${FLEET_SSH_HOST_KEY_POLICY:-accept-new}"
./controller &
CTRL_PID=$!
echo "  Controller PID: $CTRL_PID"
cd "$PROJECT_ROOT"

sleep 2

# ── Auto-register nodes into SQLite DB via the API ───────────────────────────
# The controller's SQLite DB may be empty on first boot (or after migrating
# from nodes.json). We register each node via POST /register, which returns
# 409-conflict if the node is already in the DB — safe to run every startup.
echo ""
echo "[STEP 7] Registering nodes into the fleet controller..."
while IFS=: read -r node_name node_port; do
    RESPONSE=$(curl -s -o /tmp/reg_out.txt -w "%{http_code}" \
        -X POST -H "Content-Type: application/json" -H "X-API-Key: ${FLEET_API_KEY}" \
        -d "{\"name\":\"${node_name}\",\"ip\":\"localhost\",\"port\":${node_port}}" \
        http://localhost:8000/register 2>/dev/null)
    if [ "$RESPONSE" = "200" ]; then
        echo "  Registered: $node_name (port $node_port)"
    elif [ "$RESPONSE" = "409" ]; then
        echo "  Already registered: $node_name (port $node_port)"
    else
        echo "  [WARN] Failed to register $node_name — HTTP $RESPONSE"
    fi
done < <(echo -e "$NODE_PAIRS")

# ── Summary ───────────────────────────────────────────────────────────────────
echo ""
echo "============================================"
echo "  System started successfully!"
echo "============================================"
echo ""
echo "  Fleet Controller API  →  http://localhost:8000/nodes"
echo "  Fleet Metrics         →  http://localhost:8000/metrics"
echo "  Web Dashboard         →  http://localhost:8000/"
echo "  API key               →  stored in controller/data/.api_key (paste it into the dashboard's 🔑 button)"
echo "  Prometheus            →  http://localhost:9090"
echo "  Alertmanager          →  http://localhost:9093"
echo "  Grafana               →  http://localhost:3001  (admin/admin)"
echo ""
echo "  Open the dashboard:  xdg-open http://localhost:8000/"
echo ""
echo "  Self-healing runbooks: controller/config/runbooks.json"
echo "  Try it:  docker stop node2   (watch the dashboard bring it back)"
echo ""
