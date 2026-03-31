#!/bin/bash

echo "============================================"
echo "  Fleet Management System — Stopping"
echo "============================================"

echo "[1] Stopping Docker node containers..."
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
NODES_DB="$PROJECT_ROOT/controller/data/nodes.db"
NODES_JSON="$PROJECT_ROOT/controller/data/nodes.json"
NODE_PAIRS=""

# Priority 1: SQLite DB (source of truth)
if [ -f "$NODES_DB" ] && command -v sqlite3 &>/dev/null; then
    NODE_PAIRS=$(sqlite3 "$NODES_DB" "SELECT name || ':' || port FROM nodes;" 2>/dev/null) || NODE_PAIRS=""
fi

# Priority 2: nodes.json fallback
if [ -z "$NODE_PAIRS" ] && [ -f "$NODES_JSON" ] && command -v python3 &>/dev/null; then
    NODE_PAIRS=$(python3 -c "
import json, sys
try:
    data = json.load(open('$NODES_JSON'))
    for n in data: print(n['name'] + ':' + str(n['port']))
except: sys.exit(1)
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
    docker stop "$node_name" 2>/dev/null && echo "  Stopped $node_name" || true
    docker rm   "$node_name" 2>/dev/null || true
done < <(echo -e "$NODE_PAIRS")

echo "[2] Stopping Fleet Controller..."
# Use exact binary path pattern to avoid killing unrelated system processes
pkill -f "fleet-management-system/controller/controller" 2>/dev/null \
    && echo "  Controller stopped." || echo "  Controller was not running."

echo "[3] Stopping Prometheus..."
pkill -f "prometheus" 2>/dev/null \
    && echo "  Prometheus stopped." || echo "  Prometheus was not running."

echo "[4] Stopping Alertmanager..."
pkill -f "alertmanager" 2>/dev/null \
    && echo "  Alertmanager stopped." || echo "  Alertmanager was not running."

echo "[5] Stopping Grafana..."
pkill -f "grafana-server" 2>/dev/null \
    && echo "  Grafana stopped." || echo "  Grafana was not running."

echo ""
echo "  All services stopped."
