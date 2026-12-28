#!/usr/bin/env bash
# One command from a fresh clone to a running desk on invented data:
#
#   tools/demo.sh                    build, generate a synthetic day, start engine + warm path, print the console URL
#   tools/demo.sh --smoke            same, then check through the REST API that symbols quote and trade, and exit
#   options: --port 8080  --speed 60 (exchange seconds per second)  --seed 42  --start-at 09:29  --jobs N
#
# Needs: CMake 3.25+, a C++23 compiler, JDK 21+, python3. Downloads nothing, contacts nothing.
# Works in build-demo/, data/demo/ and run/demo/ (all git-ignored); recorded data and run/ are left alone.
# The market is synthetic: PnL shown here is NOT evidence that the strategy makes money (docs/SYNTHETIC_MARKET.md).
set -euo pipefail
cd "$(dirname "$0")/.."
PORT=8080 SPEED=60 SEED=42 START=09:29 SMOKE=0 JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
while [ $# -gt 0 ]; do
  case "$1" in
    --smoke) SMOKE=1; shift; continue ;;
    --port|--speed|--seed|--start-at|--jobs) [ $# -ge 2 ] || { echo "$1 needs a value" >&2; exit 2; } ;;
    -h|--help) sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option $1 (try --help)" >&2; exit 2 ;;
  esac
  case "$1" in --port) PORT=$2 ;; --speed) SPEED=$2 ;; --seed) SEED=$2 ;; --start-at) START=$2 ;; --jobs) JOBS=$2 ;; esac
  shift 2
done
die() { echo "demo: $*" >&2; exit 1; }
for t in cmake java javac jar python3; do command -v "$t" >/dev/null || die "$t not found on the PATH"; done
JV=$(java -version 2>&1 | awk -F'[".]' '/version/{print $2; exit}')
[ "${JV:-0}" -ge 21 ] || die "JDK 21 or newer needed (found ${JV:-none})"
python3 -c "import socket,sys; s=socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(('127.0.0.1', int(sys.argv[1])))" "$PORT" 2>/dev/null \
  || die "port $PORT is not free; choose another with --port"

SYMS=ZSIDX,ZSBNK,ZSTEL,ZSCAR,ZSOIL,ZSCHP,ZSBIO,ZSNET
DATE=2020-01-02
DATA=data/demo/seed$SEED RUN=run/demo
mkdir -p "$RUN" "$DATA"
if [ -f "$RUN/pids" ] && kill -0 $(cat "$RUN/pids") 2>/dev/null; then die "a demo is already running from this folder"; fi

echo "1/3 building"
GEN=(); command -v ninja >/dev/null && [ ! -f build-demo/CMakeCache.txt ] && GEN=(-G Ninja)
cmake -S . -B build-demo ${GEN[@]+"${GEN[@]}"} -DCMAKE_BUILD_TYPE=Release -DQA_TESTS=OFF >"$RUN/build.log" 2>&1 \
  && cmake --build build-demo -j "$JOBS" --target mm_engine synth_market >>"$RUN/build.log" 2>&1 \
  && bash warm/build.sh >>"$RUN/build.log" 2>&1 || { tail -30 "$RUN/build.log" >&2; die "build failed, full log in $RUN/build.log"; }

echo "2/3 generating a synthetic day (seed $SEED)"
build-demo/synth_market --root "$DATA" --seed "$SEED" >"$RUN/generate.log" || die "generator failed, see $RUN/generate.log"
cat >"$RUN/replay_events.csv" <<CSV
date,time,zone,scope,kind,level,before_min,after_min,title
$DATE,10:00,America/New_York,ALL,MACRO,2,1,3,Synthetic macro release (invented for the demo)
CSV

echo "3/3 starting engine and warm path"
rm -f "$RUN"/*.ring "$RUN/users.json"
# Two throwaway accounts, new random passwords on every start: raising a limit needs a second person.
newpass() { python3 -c "import secrets; print(secrets.token_urlsafe(15))"; }
export QA_DEMO_USER=trader1
QA_DEMO_PASSWORD=$(newpass); PASS2=$(newpass); export QA_DEMO_PASSWORD
adduser() { java -cp warm/out/quant-warm.jar com.quantapp.warm.auth.UserAdmin add "$1" --role "$2" --users "$RUN/users.json" --password-stdin >/dev/null 2>"$RUN/users.log"; }
{ echo "$QA_DEMO_PASSWORD" | adduser trader1 trader && echo "$PASS2" | adduser approver1 approver; } || { cat "$RUN/users.log" >&2; die "could not create the demo accounts"; }
E='' W=''
cleanup() {
  trap - EXIT INT TERM
  for p in $W $E; do kill "$p" 2>/dev/null || true; done
  for p in $W $E; do wait "$p" 2>/dev/null || true; done
  rm -f "$RUN/pids"
}
trap cleanup EXIT
trap 'echo; echo "stopping"; exit 0' INT TERM
build-demo/mm_engine --root "$DATA" --symbols "$SYMS" --run-dir "$RUN" --new-session 1 --speed "$SPEED" --start-at "$START" >"$RUN/engine.log" 2>&1 &
E=$!
java -jar warm/out/quant-warm.jar --run-dir "$RUN" --port "$PORT" --console warm/console-dist --session-date "$DATE" \
  --instruments "$DATA/instruments.csv" --replay-events "$RUN/replay_events.csv" --ingest replay-only --users "$RUN/users.json" --sessions-dir "$RUN/sessions" \
  --tickstore-dir "$RUN/tickstore" --events-dir "$RUN/events" >"$RUN/warm.log" 2>&1 &
W=$!
echo "$E $W" >"$RUN/pids"

alive() { kill -0 "$E" 2>/dev/null && kill -0 "$W" 2>/dev/null; }
logs() { echo "--- $RUN/engine.log"; tail -15 "$RUN/engine.log"; echo "--- $RUN/warm.log"; tail -15 "$RUN/warm.log"; }
for i in $(seq 1 60); do
  alive || { logs >&2; die "a process stopped while starting"; }
  if python3 tools/demo_smoke.py --port "$PORT" --health 2>/dev/null; then break; fi
  [ "$i" -lt 60 ] || { logs >&2; die "not healthy after 30 s"; }
  sleep 0.5
done
if [ "$SMOKE" = 1 ]; then
  python3 tools/demo_smoke.py --port "$PORT" --symbols "$SYMS" || { logs >&2; exit 1; }
  alive || { logs >&2; die "a process stopped during the smoke test"; }
  exit 0
fi
echo
echo "Console:  http://localhost:$PORT     (Ctrl+C to stop; logs in $RUN/)"
echo "Sign in:  trader1 / $QA_DEMO_PASSWORD     or     approver1 / $PASS2     (valid for this run only)"
echo "The market is synthetic. PnL here says nothing about real profitability."
while alive; do sleep 1 & wait $! || true; done
logs >&2
die "a process stopped"
