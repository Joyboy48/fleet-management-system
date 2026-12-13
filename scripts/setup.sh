#!/bin/bash
set -e

echo "======================================================"
echo "  Fleet Management System — Dependency Setup"
echo "======================================================"
echo ""

# ── System packages ──────────────────────────────────────────────────────────
echo "[STEP 1] Installing system packages..."
sudo apt update
sudo apt install -y \
    docker.io \
    libssh-dev \
    nlohmann-json3-dev \
    libsqlite3-dev \
    g++ \
    make \
    cmake \
    pkg-config \
    libgtest-dev \
    python3

# ── Grafana ───────────────────────────────────────────────────────────────────
echo ""
echo "[STEP 2] Installing Grafana..."
if ! command -v grafana-server &>/dev/null; then
    sudo apt install -y apt-transport-https software-properties-common
    wget -q -O - https://packages.grafana.com/gpg.key | sudo apt-key add -
    echo "deb https://packages.grafana.com/oss/deb stable main" \
        | sudo tee /etc/apt/sources.list.d/grafana.list
    sudo apt update
    sudo apt install -y grafana
    echo "  Grafana installed."
else
    echo "  Grafana already installed: $(grafana-server -v 2>&1 | head -1)"
fi

# ── Prometheus ────────────────────────────────────────────────────────────────
echo ""
echo "[STEP 3] Installing Prometheus..."
if ! command -v prometheus &>/dev/null && ! ls "$HOME"/prometheus-*.linux-amd64/prometheus &>/dev/null 2>&1; then
    PROM_VERSION="2.53.1"
    PROM_ARCHIVE="prometheus-${PROM_VERSION}.linux-amd64"
    PROM_URL="https://github.com/prometheus/prometheus/releases/download/v${PROM_VERSION}/${PROM_ARCHIVE}.tar.gz"

    echo "  Downloading Prometheus v${PROM_VERSION}..."
    wget -q --show-progress -O /tmp/prometheus.tar.gz "$PROM_URL"
    tar -xzf /tmp/prometheus.tar.gz -C "$HOME"
    rm /tmp/prometheus.tar.gz
    echo "  Prometheus extracted to: $HOME/$PROM_ARCHIVE"
    echo "  Binary: $HOME/$PROM_ARCHIVE/prometheus"
else
    echo "  Prometheus already available."
fi

# ── Alertmanager ──────────────────────────────────────────────────────────────
echo ""
echo "[STEP 4] Installing Alertmanager..."
if ! ls "$HOME"/alertmanager-*.linux-amd64/alertmanager &>/dev/null 2>&1; then
    AM_VERSION="0.27.0"
    AM_ARCHIVE="alertmanager-${AM_VERSION}.linux-amd64"
    AM_URL="https://github.com/prometheus/alertmanager/releases/download/v${AM_VERSION}/${AM_ARCHIVE}.tar.gz"

    echo "  Downloading Alertmanager v${AM_VERSION}..."
    wget -q --show-progress -O /tmp/alertmanager.tar.gz "$AM_URL"
    tar -xzf /tmp/alertmanager.tar.gz -C "$HOME"
    rm /tmp/alertmanager.tar.gz
    echo "  Alertmanager extracted to: $HOME/$AM_ARCHIVE"
else
    echo "  Alertmanager already available."
fi

# ── Docker group ─────────────────────────────────────────────────────────────
echo ""
echo "[STEP 4] Adding current user to docker group (re-login required)..."
sudo usermod -aG docker "$USER" 2>/dev/null || true

echo ""
echo "======================================================"
echo "  Setup complete!"
echo "======================================================"
echo ""
echo "  Next: ./scripts/start_system.sh"
echo ""
echo "  NOTE: If Docker permissions fail, log out and back in"
echo "        (or run: newgrp docker)"
