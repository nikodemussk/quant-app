#!/usr/bin/env bash
# Linux / WSL version of run_desk.ps1:  ./run_desk.sh [DAY] [SYMBOLS] [SPEED] [START_AT] [PORT]
# The console asks for an account. USERS=FILE says where they are kept (default data/auth/users.json, never committed).
set -euo pipefail
cd "$(dirname "$0")"
DAY=${1:-20190130}; SYMS=${2:-INTC,CSCO,AMD,QQQ,PFE,T,BAC,CMCSA,SQQQ,GE,XLF,F,SIRI,ORCL,KO,VZ,WFC,C,GM,FCX,SNAP,NOK,HPQ,MDLZ,TWTR,JD,NIO,KR,MS,USB,SCHW,ZNGA,IWM,EEM,XLE,GDX,EFA,FXI,HYG,XLK,XLU,XLI,GLD,EWZ,XLV}; SPEED=${3:-60}; START=${4:-09:25}; PORT=${5:-8080}
ENGINE=${ENGINE:-bin/linux/mm_engine}; JAR=${JAR:-bin/warm/quant-warm.jar}; USERS=${USERS:-data/auth/users.json}
mkdir -p run && rm -f run/*.ring
"$ENGINE" --root "data/itch/subsets/$DAY" --symbols "$SYMS" --run-dir run --new-session 1 --speed "$SPEED" --start-at "$START" &
E=$!
sleep 0.8
java -jar "$JAR" --run-dir run --port "$PORT" --console warm/console-dist --session-date "${DAY:0:4}-${DAY:4:2}-${DAY:6:2}" \
  --tickstore-dir data/tickstore --instruments warm/config/instruments.csv --users "$USERS" &
W=$!
trap 'kill $W $E 2>/dev/null' EXIT INT TERM
echo "Console: http://localhost:$PORT  (Ctrl+C to stop)"
if [ ! -s "$USERS" ]; then
  echo "No accounts yet. In another terminal, from $PWD (it asks for a password; no restart needed):"
  printf '  java -cp %q com.quantapp.warm.auth.UserAdmin add NAME --role trader --users %q\n' "$JAR" "$USERS"
  echo "Add a second person with --role approver: raising a limit needs two people. --role viewer may only look and kill."
fi
wait $E
