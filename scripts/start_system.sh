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
# Allow override via environment variable, otherwise auto-detect
if [ -z "$PROMETHEUS_PATH" ]; then
    if command -v prometheus &>/dev/null; then
        PROMETHEUS_PATH="$(command -v prometheus)"
    elif [ -d "$HOME/prometheus-2.53.1.linux-amd64" ]; then
        PROMETHEUS_PATH="$HOME/prometheus-2.53.1.linux-amd64/prometheus"
    elif ls "$HOME"/prometheus-*.linux-amd64/prometheus 2>/dev/null | head -1 | grep -q prometheus; then
        PROMETHEUS_PATH="$(ls "$HOME"/prometheus-*.linux-amd64/prometheus 2>/dev/null | head -1)"
    else
        echo "[ERROR] Prometheus not found. Set PROMETHEUS_PATH env var or install it."
        exit 1
    fi
fi
echo "[INFO] Using Prometheus: $PROMETHEUS_PATH"

# ── Stop any leftover processes ──────────────────────────────────────────────
echo ""
echo "[STEP 1] Stopping previous instances..."
pkill -f "prometheus" 2>/dev/null || true
pkill -f "controller"  2>/dev/null || true
sleep 1

# ── Start Docker node-exporter containers ────────────────────────────────────
echo ""
echo "[STEP 2] Starting Docker node-exporter containers..."
for i in 1 2 3 4 5; do
    PORT=$((9100 + i))
    docker start "node$i" 2>/dev/null \
        || docker run -d -p "${PORT}:9100" --name "node$i" prom/node-exporter
    echo "  node$i → localhost:${PORT}"
done
sleep 2

# ── Start Prometheus ─────────────────────────────────────────────────────────
echo ""
echo "[STEP 3] Starting Prometheus..."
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

# ── Start Grafana ─────────────────────────────────────────────────────────────
echo ""
echo "[STEP 4] Starting Grafana..."
GRAFANA_PROVISIONING="$PROJECT_ROOT/monitoring/grafana/provisioning"
GRAFANA_DASHBOARDS="$PROJECT_ROOT/monitoring/grafana/dashboards"

if command -v grafana-server &>/dev/null; then
    GRAFANA_INI="$PROJECT_ROOT/monitoring/grafana/grafana-override.ini"
    
    # Ensure local data directory exists
    mkdir -p "$PROJECT_ROOT/monitoring/grafana/data"

    grafana-server \
        --config="$GRAFANA_INI" \
        --homepath=/usr/share/grafana \
        cfg:default.paths.provisioning="$GRAFANA_PROVISIONING" \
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

echo ""
echo "[STEP 6] Starting Fleet Controller..."
./controller &
CTRL_PID=$!
echo "  Controller PID: $CTRL_PID"
cd "$PROJECT_ROOT"

sleep 1

# ── Summary ───────────────────────────────────────────────────────────────────
echo ""
echo "============================================"
echo "  System started successfully!"
echo "============================================"
echo ""
echo "  Fleet Controller API  →  http://localhost:8000/api  (or /nodes, /health)"
echo "  Web Dashboard         →  http://localhost:8000/"
echo "  Prometheus            →  http://localhost:9090"
echo "  Grafana               →  http://localhost:3001  (admin/admin)"
echo ""
echo "  Open the dashboard:  xdg-open http://localhost:8000/"
echo ""
echo "  Nodes running:"
for i in 1 2 3 4 5; do
    echo "    node$i  →  http://localhost:$((9100 + i))/metrics"
done
echo ""
