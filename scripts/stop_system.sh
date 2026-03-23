#!/bin/bash

echo "============================================"
echo "  Fleet Management System — Stopping"
echo "============================================"

echo "[1] Stopping Docker node containers..."
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
NODES_JSON="$PROJECT_ROOT/controller/data/nodes.json"

if [ -f "$NODES_JSON" ] && command -v python3 &>/dev/null; then
    NODE_NAMES=$(python3 -c "
import json
try:
    data = json.load(open('$NODES_JSON'))
    for n in data: print(n['name'])
except: pass
" 2>/dev/null)
else
    # Fallback
    NODE_NAMES="node1 node2 node3 node4 node5"
fi

for node_name in $NODE_NAMES; do
    docker stop "$node_name" 2>/dev/null && echo "  Stopped $node_name" || true
    docker rm   "$node_name" 2>/dev/null || true
done

echo "[2] Stopping Fleet Controller..."
# Use exact binary path pattern to avoid killing unrelated system processes
pkill -f "fleet-management-system/controller/controller" 2>/dev/null \
    && echo "  Controller stopped." || echo "  Controller was not running."

echo "[3] Stopping Prometheus..."
pkill -f "prometheus" 2>/dev/null \
    && echo "  Prometheus stopped." || echo "  Prometheus was not running."

echo "[4] Stopping Grafana..."
pkill -f "grafana-server" 2>/dev/null \
    && echo "  Grafana stopped." || echo "  Grafana was not running."

echo ""
echo "  All services stopped."
