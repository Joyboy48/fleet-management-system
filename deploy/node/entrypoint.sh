#!/bin/bash
# Node startup: install the keys the init service generated, start the
# exporter as the unprivileged "fleet" user, then run sshd in the foreground.
set -euo pipefail

: "${NODE_NAME:?NODE_NAME must be set}"
# /keys holds only this node's files (a per-node subpath of the volume).
KEYS=/keys
HOSTKEY="$KEYS/ssh_host_ed25519_key"

# The host key is pre-generated per node, so it survives container rebuilds
# and the controller can check it strictly (no trust-on-first-use).
install -m 600 -o root -g root "$HOSTKEY" /etc/ssh/ssh_host_ed25519_key
install -m 644 -o root -g root "$HOSTKEY.pub" /etc/ssh/ssh_host_ed25519_key.pub

install -d -m 700 -o fleet -g fleet /home/fleet/.ssh
install -m 600 -o fleet -g fleet "$KEYS/fleet_id.pub" /home/fleet/.ssh/authorized_keys

runuser -u fleet -- /usr/local/bin/fleet-start-exporter

echo "[node] $NODE_NAME ready: node_exporter on :9100, sshd on :22"
exec /usr/sbin/sshd -D -e
