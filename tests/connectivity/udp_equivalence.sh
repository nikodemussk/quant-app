#!/usr/bin/env bash
# Paper trading over UDP must give the backtester's fills, byte for byte, on the same synthetic day.
#   tests/connectivity/udp_equivalence.sh [BUILD_DIR] [SEED]      (loopback ports 18170-18171, about a minute)
#   clean    no faults                                  -> identical fills
#   faults   loss, duplicates, reordering, garbage, and lost re-request answers, without pulling quotes
#                                                       -> identical fills: the feed layer loses nothing
#   pulled   the same faults, quotes pulled in every gap (the default) -> ends flat, no order left, no crash
#   lost     loss with no re-request server             -> stops quoting for good (exit code 4)
#   recorded CSCO on 30 Jul 2019, if it is here     -> identical fills, on a day where count_in_flight changes them
set -euo pipefail
B=$(cd "${1:-build}" && pwd); SEED=${2:-7}
T=$(mktemp -d); trap 'kill $(jobs -p) 2>/dev/null || true; rm -rf "$T"' EXIT
"$B/synth_gen" "$T" "$SEED" 15 >/dev/null
"$B/backtest" --itch "$T/SYNTH_ITCH50.bin" --symbols SYNTH --out "$T/ref" --count-in-flight 1 >/dev/null 2>&1  # the trader's default
FAULTS=(--drop 0.01 --dup 0.1 --reorder 0.01 --garbage 0.01 --rewind-drop 0.05 --seed "$SEED")
run() {  # name, expected exit code, extra trader option pair, then feed options
  local name=$1 want=$2 opt=$3 val=$4 rc=0; shift 4
  "$B/paper_trader" --listen 127.0.0.1:18170 --rewinder 127.0.0.1:18171 --session QAMOCK0001 --out "$T/$name" "$opt" "$val" >"$T/$name.log" 2>&1 &
  local pid=$!
  for _ in $(seq 50); do grep -q listening "$T/$name.log" && break; sleep 0.1; done
  "$B/mock_exchange" feed --itch "$T/SYNTH_ITCH50.bin" --to 127.0.0.1:18170 --rewind-at 127.0.0.1:18171 --linger-s 0.6 "$@" >/dev/null
  wait $pid || rc=$?
  [ "$rc" = "$want" ] || { echo "FAIL $name: exit code $rc, expected $want"; cat "$T/$name.log"; exit 1; }
  grep -q "working at the end 0" "$T/$name.log" || { echo "FAIL $name: orders left"; exit 1; }
}
same() { cmp -s "$T/ref/SYNTH_fills.csv" "$T/$1/SYNTH_fills.csv" || { echo "FAIL $1: fills differ from the backtest"; cat "$T/$1.log"; exit 1; }; echo "ok   $1: fills identical to the backtest ($(($(wc -l < "$T/ref/SYNTH_fills.csv") - 1)))"; }
run clean 0 --pull-on-gap 1; same clean
run faults 0 --pull-on-gap 0 "${FAULTS[@]}"; same faults
run pulled 0 --pull-on-gap 1 "${FAULTS[@]}"; echo "ok   pulled: $(grep pulled "$T/pulled.log")"
run lost 4 --pull-on-gap 1 --drop 0.0005 --no-rewinds 1 --seed "$SEED"; echo "ok   lost: stopped quoting"

# The synthetic day never reaches a case count_in_flight decides, so it cannot tell whether the trader has it on.
DAY=${DATA:-data/itch/subsets}/20190730/CSCO_ITCH50.bin
[ -f "$DAY" ] || { echo "skipped recorded: no $DAY"; exit 0; }
for on in 0 1; do "$B/backtest" --itch "$DAY" --symbols CSCO --out "$T/day$on" --count-in-flight $on >/dev/null 2>&1; done
cmp -s "$T/day0/CSCO_fills.csv" "$T/day1/CSCO_fills.csv" && { echo "FAIL recorded: count_in_flight changes nothing here, pick another day"; exit 1; }
"$B/paper_trader" --listen 127.0.0.1:18170 --rewinder 127.0.0.1:18171 --session QAMOCK0001 --symbols CSCO --out "$T/paper" >"$T/paper.log" 2>&1 &
for _ in $(seq 50); do grep -q listening "$T/paper.log" && break; sleep 0.1; done
"$B/mock_exchange" feed --itch "$DAY" --to 127.0.0.1:18170 --rewind-at 127.0.0.1:18171 --linger-s 0.6 --rate 50000 >/dev/null
wait $! || true
cmp -s "$T/day1/CSCO_fills.csv" "$T/paper/CSCO_fills.csv" || { echo "FAIL recorded: fills differ from the backtest"; cat "$T/paper.log"; exit 1; }
echo "ok   recorded: fills identical to the backtest with count_in_flight ($(($(wc -l < "$T/paper/CSCO_fills.csv") - 1)))"
