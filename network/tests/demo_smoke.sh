#!/bin/sh
# HTTP smoke test of the dashboard: curl every endpoint, check status codes and JSON shape.
# Usage: network/tests/demo_smoke.sh   (starts and stops its own demo server on 8765)
set -u
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
BASE=http://127.0.0.1:8765
fail=0
python3 "$ROOT/network/demo/demo_server.py" >/tmp/demo_smoke_server.log 2>&1 &
srv=$!
trap 'kill $srv 2>/dev/null; wait $srv 2>/dev/null' EXIT INT TERM
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
  curl -fs -o /dev/null "$BASE/" && break; sleep 0.25
done

# check NAME METHOD PATH EXPECTED_CODE [JSON_PY_EXPR] [BODY]
check() {
  name=$1; method=$2; path=$3; want=$4; expr=${5:-}; body=${6:-}
  if [ "$method" = POST ]; then
    code=$(curl -s -o /tmp/smoke_body -w '%{http_code}' -X POST -H 'Content-Type: application/json' -d "${body:-{\}}" "$BASE$path")
  else
    code=$(curl -s -o /tmp/smoke_body -w '%{http_code}' "$BASE$path")
  fi
  ok=1
  [ "$code" = "$want" ] || ok=0
  if [ $ok = 1 ] && [ -n "$expr" ]; then
    python3 - "$expr" <<'PY' || ok=0
import json, sys
d = json.load(open("/tmp/smoke_body"))
assert eval(sys.argv[1]), sys.argv[1]
PY
  fi
  if [ $ok = 1 ]; then echo "PASS $method $path -> $code  ${expr:+[json: $expr]}"
  else echo "FAIL $method $path -> $code (wanted $want) ${expr:+[json: $expr]}"; head -c 200 /tmp/smoke_body; echo; fail=1; fi
}

check "html"        GET  /                         200
curl -s "$BASE/" | grep -q "Smart Airport" && echo "PASS GET / contains dashboard title" || { echo "FAIL GET / title"; fail=1; }
check "status"      GET  /api/status               200 '{"run_state","ai","node_a","node_c","mode","timeline","benchmark","history","resources","scheduler_jobs"} <= d.keys()'
check "logs"        GET  /api/logs                 200 'isinstance(d["lines"], list)'
check "connections" GET  /api/connections          200 '"output" in d or "error" in d'
check "export json" GET  "/api/export?format=json" 200
check "export csv"  GET  "/api/export?format=csv"  200
check "export zip"  GET  "/api/export?format=zip"  200
check "export bad"  GET  "/api/export?format=xml"  400 '"error" in d'
check "unknown"     GET  /nope                     404 '"error" in d'
check "bad flight"  POST /api/start                400 '"flight" in d["error"]' '{"flight":"XX1","delay":25,"queue":150}'
check "bad delay"   POST /api/start                400 '"error" in d' '{"flight":"TU701","delay":-5,"queue":150}'
check "bad rate"    POST /api/start                400 '"error" in d' '{"flight":"TU701","delay":25,"queue":150,"rate":"7"}'
check "kill no AI"  POST /api/kill_ai              400 '"error" in d'
check "restart AI"  POST /api/restart_ai           200 'd["ok"] is True'
check "status up"   GET  /api/status               200 'd["ai"] in ("up","responding","finished") and d["ai_alive"]'
check "kill AI"     POST /api/kill_ai              200 'd["ok"] is True'
check "status down" GET  /api/status               200 'd["ai"] == "down"'
check "reset"       POST /api/reset                200 'd["ok"] is True'
check "post 404"    POST /api/nope                 404 '"error" in d'
[ $fail = 0 ] && echo "demo_smoke: ALL PASS" || echo "demo_smoke: FAILURES"
exit $fail
