#!/bin/bash
# End-to-end security smoke test for the fleet controller.
# Builds the controller, starts a real sshd, and checks auth, SSH host-key
# policy, command restrictions, audit logging and limits.
#
# Run from the project root (needs Docker):
#   docker run --rm -v "$PWD:/src:ro" ubuntu:24.04 bash /src/tests/security_smoke.sh
set -u
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq >/dev/null
apt-get install -y -qq g++ make cmake pkg-config libssh-dev nlohmann-json3-dev libsqlite3-dev openssh-server curl jq >/dev/null 2>&1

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

check "bound to 127.0.0.1 only" "$(grep -c 'listening on http://127.0.0.1:8000' /tmp/ctrl.log)" "1"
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

# brute force: earlier tests caused 2 failures from 127.0.0.1; 8 more reaches the limit of 10
for i in $(seq 1 8); do code -H 'X-API-Key: bad-bad-bad-bad-bad' $API/nodes >/dev/null; done
check "lockout after 10 failures -> 429" "$(code -H "X-API-Key: $KEY" $API/nodes)" "429"

check "oversized body rejected -> 413" \
  "$(head -c 100000 /dev/zero | tr '\0' a | curl -s -o /dev/null -w '%{http_code}' -X POST --data-binary @- $API/register)" "413"

kill -TERM $CPID; wait $CPID; check "clean shutdown on SIGTERM" "$?" "0"

echo "----"; echo "passed=$PASS failed=$FAIL"
[ $FAIL -eq 0 ] || { echo "--- controller log ---"; tail -40 /tmp/ctrl.log; exit 1; }
