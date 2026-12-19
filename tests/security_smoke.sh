#!/bin/bash
# End-to-end smoke test for the fleet controller.
# Builds the controller, starts a real sshd, and checks auth, SSH host-key
# policy, command restrictions, audit logging and limits. Then runs a live
# self-healing scenario: a fake exporter is killed and must be detected,
# restarted by a runbook, and measured back to healthy.
#
# Run from the project root (needs Docker):
#   docker run --rm -v "$PWD:/src:ro" ubuntu:24.04 bash /src/tests/security_smoke.sh
set -u
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq >/dev/null
apt-get install -y -qq g++ make cmake pkg-config libssh-dev nlohmann-json3-dev libsqlite3-dev openssh-server curl jq python3 >/dev/null 2>&1

cp -r /src /proj && cd /proj/controller && make clean >/dev/null && make >/dev/null 2>&1 || { echo "BUILD FAILED"; exit 1; }
mkdir -p /proj/monitoring && echo '[]' > /proj/monitoring/targets.json
rm -f /proj/controller/data/nodes.db /proj/controller/data/audit.log

# SSH server with key-only access for user "ops"
useradd -m -s /bin/bash ops
mkdir -p /run/sshd && ssh-keygen -A >/dev/null
ssh-keygen -t ed25519 -N '' -f /root/.ssh/id_ed25519 -q
mkdir -p /home/ops/.ssh && cp /root/.ssh/id_ed25519.pub /home/ops/.ssh/authorized_keys
chown -R ops:ops /home/ops/.ssh && chmod 700 /home/ops/.ssh && chmod 600 /home/ops/.ssh/authorized_keys
/usr/sbin/sshd

PASS=0; FAIL=0
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; PASS=$((PASS+1)); else echo "FAIL  $1 (expected '$3', got '$2')"; FAIL=$((FAIL+1)); fi; }
code() { curl -s -o /tmp/body -w '%{http_code}' "$@"; }

C=/proj/controller/controller
KEY=0123456789abcdef0123456789abcdef
API=http://127.0.0.1:8000

# --- startup config checks ---
env -u FLEET_API_KEY timeout 5 $C >/dev/null 2>&1; check "refuses to start without FLEET_API_KEY" "$?" "1"
FLEET_API_KEY=short timeout 5 $C >/dev/null 2>&1;   check "refuses a short API key" "$?" "1"
FLEET_ALLOW_NO_AUTH=1 FLEET_BIND_ADDR=0.0.0.0 timeout 5 $C >/dev/null 2>&1; check "refuses no-auth on 0.0.0.0" "$?" "1"

FLEET_API_KEY=$KEY FLEET_RUNBOOKS=/nope/runbook.json timeout 5 $C >/dev/null 2>&1
check "refuses a missing FLEET_RUNBOOKS file" "$?" "1"

# --- strict host key policy (default) ---
FLEET_API_KEY=$KEY $C >/tmp/ctrl.log 2>&1 &
CPID=$!; sleep 1
code -X POST -H "X-API-Key: $KEY" -d '{"name":"box1","ip":"127.0.0.1","port":9100}' $API/register >/dev/null
code -X POST -H "X-API-Key: $KEY" -d '{"node":"box1","user":"ops","command":"whoami"}' $API/command >/dev/null
check "strict policy rejects unknown host key" "$(jq -r '.error' /tmp/body | grep -c 'not in known_hosts')" "1"
kill $CPID; wait $CPID 2>/dev/null

# --- main run with accept-new ---
FLEET_API_KEY=$KEY FLEET_SSH_HOST_KEY_POLICY=accept-new $C >>/tmp/ctrl.log 2>&1 &
CPID=$!; sleep 1

check "bound to 127.0.0.1 only" "$(grep 'listening on http://' /tmp/ctrl.log | tail -n 1 | grep -c 'listening on http://127.0.0.1:8000$')" "1"
check "/health is public"         "$(code $API/health)" "200"
check "/nodes without key -> 401" "$(code $API/nodes)" "401"
check "/nodes wrong key -> 401"   "$(code -H 'X-API-Key: wrongwrongwrongwrong' $API/nodes)" "401"
check "/nodes right key -> 200"   "$(code -H "X-API-Key: $KEY" $API/nodes)" "200"
check "registered node persisted" "$(jq -r '.[0].name' /tmp/body)" "box1"

check "command on unregistered host -> 403" \
  "$(code -X POST -H "X-API-Key: $KEY" -d '{"host":"10.9.9.9","user":"ops","command":"id"}' $API/command)" "403"
check "private_key_path rejected -> 400" \
  "$(code -X POST -H "X-API-Key: $KEY" -d '{"node":"box1","user":"ops","command":"id","private_key_path":"/etc/shadow"}' $API/command)" "400"
check "password rejected when disabled -> 400" \
  "$(code -X POST -H "X-API-Key: $KEY" -d '{"node":"box1","user":"ops","password":"x","command":"id"}' $API/command)" "400"
check "bad ssh user rejected -> 400" \
  "$(code -X POST -H "X-API-Key: $KEY" -d '{"node":"box1","user":"ops;rm -rf /","command":"id"}' $API/command)" "400"
check "bad register ip rejected -> 400" \
  "$(code -X POST -H "X-API-Key: $KEY" -d '{"name":"x","ip":"1.2.3.4; rm -rf /","port":9100}' $API/register)" "400"

check "key-auth command by node name -> 200" \
  "$(code -X POST -H "X-API-Key: $KEY" -d '{"node":"box1","user":"ops","command":"whoami"}' $API/command)" "200"
check "stdout captured"   "$(jq -r '.stdout' /tmp/body | tr -d '\n')" "ops"
check "exit status 0"     "$(jq -r '.exit_status' /tmp/body)" "0"

code -X POST -H "X-API-Key: $KEY" -d '{"host":"127.0.0.1","user":"ops","command":"echo out; echo err >&2; exit 3"}' $API/command >/dev/null
check "command by registered IP works" "$(jq -r '.ok' /tmp/body)" "true"
check "non-zero exit status reported" "$(jq -r '.exit_status' /tmp/body)" "3"
check "stderr captured separately"    "$(jq -r '.stderr' /tmp/body | tr -d '\n')" "err"

code -X POST -H "X-API-Key: $KEY" -d '{"node":"box1","user":"ops","command":"head -c 300000 /dev/zero | tr \"\\0\" x >&2; echo done"}' $API/command >/dev/null
check "large stderr does not deadlock" "$(jq -r '.stdout' /tmp/body | tr -d '\n')" "done"

check "host key recorded (accept-new)" "$(grep -c . /root/.ssh/known_hosts 2>/dev/null | awk '{print ($1>0)}')" "1"

check "audit log has no raw API key" "$(grep -c "$KEY" /proj/controller/data/audit.log)" "0"
check "audit logs commands"          "$(grep -c '"action":"command"' /proj/controller/data/audit.log | awk '{print ($1>=3)}')" "1"
check "audit logs denied target"     "$(grep -c '"result":"denied"' /proj/controller/data/audit.log | awk '{print ($1>=1)}')" "1"

check "security headers present" "$(curl -s -D - -o /dev/null $API/health | grep -ci 'x-content-type-options: nosniff')" "1"
check "dashboard still served"   "$(code $API/)" "200"

# --- live event stream (GET /events, Server-Sent Events) ---
check "/events without key -> 401" "$(code $API/events)" "401"
check "/events is an event stream" \
  "$(curl -s -D - -o /dev/null --max-time 1 -H "X-API-Key: $KEY" $API/events | grep -ci '^content-type: text/event-stream')" "1"
( curl -sN --max-time 4 -H "X-API-Key: $KEY" $API/events > /tmp/sse ) &
SSEPID=$!; sleep 1
code -X POST -H "X-API-Key: $KEY" -d '{"node":"box1","user":"ops","command":"true"}' $API/command >/dev/null
wait $SSEPID
check "/events greets with hello"           "$(grep -c '^event: hello' /tmp/sse)" "1"
check "/events streams the command live"    "$(grep -c '^event: command' /tmp/sse)" "1"
EVID=$(grep -B1 '^event: command' /tmp/sse | sed -n 's/^id: //p')
check "/events replays from Last-Event-ID" \
  "$(curl -sN --max-time 2 -H "X-API-Key: $KEY" -H "Last-Event-ID: $((EVID-1))" $API/events | grep -c '^event: command')" "1"
check "/ui/config -> prometheus url" "$(curl -s -H "X-API-Key: $KEY" $API/ui/config | jq -r '.prometheus_url')" "http://localhost:9090"

# brute force: earlier tests caused 3 failures from 127.0.0.1; 7 more reaches the limit of 10
for i in $(seq 1 7); do code -H 'X-API-Key: bad-bad-bad-bad-bad' $API/nodes >/dev/null; done
check "lockout after 10 failures -> 429" "$(code -H "X-API-Key: $KEY" $API/nodes)" "429"

check "oversized body rejected -> 413" \
  "$(head -c 100000 /dev/zero | tr '\0' a | curl -s -o /dev/null -w '%{http_code}' -X POST --data-binary @- $API/register)" "413"

kill -TERM $CPID; wait $CPID; check "clean shutdown on SIGTERM" "$?" "0"

# =========================== self-healing ===================================
# A fake node exporter (python http.server serving /metrics). The NodeDown
# runbook restarts it, exactly like the real one restarts a Docker container.
mkdir -p /tmp/exp && echo 'fake_metric 1' > /tmp/exp/metrics
cat > /tmp/runbooks.json <<'EOF'
{
  "global_max_per_hour": 50,
  "runbooks": [
    {"name": "restart-exporter", "alert": "NodeDown", "mode": "auto", "executor": "local",
     "argv": ["sh", "-c", "cd /tmp/exp && (python3 -m http.server {{port}} --bind 127.0.0.1 >/dev/null 2>&1 &)"],
     "cooldown_seconds": 0},
    {"name": "clean-disk", "alert": "DiskAlmostFull", "mode": "approve", "executor": "local",
     "argv": ["echo", "cleaned", "{{node}}"]},
    {"name": "cpu-diagnostics", "alert": "HighCpuUsage", "mode": "dry-run", "executor": "local",
     "argv": ["echo", "diag"]}
  ]
}
EOF
(cd /tmp/exp && python3 -m http.server 9200 --bind 127.0.0.1 >/dev/null 2>&1 &)

FLEET_API_KEY=$KEY FLEET_RUNBOOKS=/tmp/runbooks.json $C >/tmp/ctrl2.log 2>&1 &
CPID=$!; sleep 1
H=(-H "X-API-Key: $KEY")
code -X DELETE "${H[@]}" $API/nodes/box1 >/dev/null
code -X POST "${H[@]}" -d '{"name":"fake1","ip":"127.0.0.1","port":9200}' $API/register >/dev/null

wait_until() { local i; for i in $(seq 1 45); do "$@" && return 0; sleep 1; done; return 1; }
node_status() { curl -s "${H[@]}" $API/nodes | jq -r '.[] | select(.name=="fake1") | .status'; }
rem() { curl -s "${H[@]}" "$API/remediations" | jq -r "[.items[] | select(.runbook==\"$1\" and .node==\"fake1\")][0] | $2"; }
is_up()        { [ "$(node_status)" = "UP" ]; }
is_down()      { [ "$(node_status)" = "DOWN" ]; }
healed()       { [ "$(rem restart-exporter .state)" = "succeeded" ]; }
has_recovery() { [ "$(rem restart-exporter '.recovery_seconds != null')" = "true" ]; }

wait_until is_up;  check "fake node comes UP" "$(node_status)" "UP"

pkill -f "^python3 -m http.server 9200"
wait_until is_down;      check "killed exporter detected as DOWN" "$(node_status)" "DOWN"
wait_until healed;       check "NodeDown auto-remediated by runbook" "$(rem restart-exporter .state)" "succeeded"
check "remediation came from the health monitor" "$(rem restart-exporter .source)" "health-monitor"
wait_until is_up;        check "node back UP after self-heal" "$(node_status)" "UP"
wait_until has_recovery; check "time-to-recovery measured" "$(rem restart-exporter '.recovery_seconds > 0')" "true"
echo "      (recovered in $(rem restart-exporter .recovery_seconds)s)"
check "recovery exported as a metric" "$(curl -s $API/metrics | grep -c '^fleet_recovery_seconds_count 1')" "1"
check "remediation is in the audit log" \
  "$(grep -c '"action":"remediation:restart-exporter"' /proj/controller/data/audit.log | awk '{print ($1>=2)}')" "1"

# --- Alertmanager webhook ---
AM='{"version":"4","status":"firing","alerts":[
  {"status":"firing","labels":{"alertname":"DiskAlmostFull","instance":"127.0.0.1:9200"}},
  {"status":"firing","labels":{"alertname":"HighCpuUsage","node":"fake1"}},
  {"status":"firing","labels":{"alertname":"NodeDown","instance":"10.9.9.9:9100"}}]}'
check "webhook without auth -> 401"   "$(code -X POST -d "$AM" $API/alerts/webhook)" "401"
check "webhook with Bearer key -> 200" "$(code -X POST -H "Authorization: Bearer $KEY" -d "$AM" $API/alerts/webhook)" "200"
check "webhook created 2 remediations" "$(jq '.created | length' /tmp/body)" "2"
check "alert for unknown instance ignored" "$(jq '.ignored | length' /tmp/body)" "1"
check "bad webhook payload -> 400" "$(code -X POST "${H[@]}" -d '{"nope":1}' $API/alerts/webhook)" "400"

DISK_ID=$(rem clean-disk .id)
check "approve-mode runbook waits"  "$(rem clean-disk .state)" "pending_approval"
check "dry-run runbook only records" "$(rem cpu-diagnostics .state)" "dry_run"
check "approve -> 200" "$(code -X POST "${H[@]}" $API/remediations/$DISK_ID/approve)" "200"
disk_done() { [ "$(rem clean-disk .state)" = "succeeded" ]; }
wait_until disk_done; check "approved runbook ran" "$(rem clean-disk .output)" "cleaned fake1"
check "approve twice -> 409"   "$(code -X POST "${H[@]}" $API/remediations/$DISK_ID/approve)" "409"
check "approve unknown -> 404" "$(code -X POST "${H[@]}" $API/remediations/r-999999/approve)" "404"
code -X POST "${H[@]}" -d "$AM" $API/alerts/webhook >/dev/null   # same alerts again
check "re-fired alert blocked by cooldown" "$(rem clean-disk .state)" "skipped"
check "skip reason recorded" "$(rem clean-disk '.reason | startswith("cooldown")')" "true"
check "/runbooks lists 3" "$(curl -s "${H[@]}" $API/runbooks | jq '.runbooks | length')" "3"
check "per-runbook metric" \
  "$(curl -s $API/metrics | grep -c 'fleet_remediations_total{runbook="clean-disk",result="succeeded"} 1')" "1"

kill -TERM $CPID; wait $CPID; check "clean shutdown with self-healing running" "$?" "0"
pkill -f "http.server" 2>/dev/null

echo "----"; echo "passed=$PASS failed=$FAIL"
[ $FAIL -eq 0 ] || { echo "--- controller log ---"; tail -40 /tmp/ctrl.log; echo "--- self-healing controller log ---"; tail -40 /tmp/ctrl2.log; exit 1; }
