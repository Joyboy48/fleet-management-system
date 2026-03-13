#!/bin/bash

echo "============================================"
echo "  Fleet Management System — Stopping"
echo "============================================"

echo "[1] Stopping Docker node containers..."
for i in 1 2 3 4 5; do
    docker stop "node$i" 2>/dev/null && echo "  Stopped node$i" || true
    docker rm   "node$i" 2>/dev/null || true
done

echo "[2] Stopping Fleet Controller..."
pkill -f "controller" 2>/dev/null && echo "  Controller stopped." || echo "  Controller was not running."

echo "[3] Stopping Prometheus..."
pkill -f "prometheus"  2>/dev/null && echo "  Prometheus stopped." || echo "  Prometheus was not running."

echo "[4] Stopping Grafana..."
pkill -f "grafana-server" 2>/dev/null && echo "  Grafana stopped." || echo "  Grafana was not running."

echo ""
echo "  All services stopped."
