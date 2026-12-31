#!/usr/bin/env bash
# Local CI: the same steps as .github/workflows/ci.yml, runnable on this PC (WSL or Linux).
#
#   tools/ci.sh            everything
#   QA_BENCH_GATE=1 ...    also fail on a p99 regression above 10% against tests/bench_baseline.txt
#
# Steps that need the market data (golden replay, pcap round trip, benchmark) skip themselves when the
# data/itch/subsets files are absent, so the script also runs on a fresh clone.
set -euo pipefail
cd "$(dirname "$0")/.."
JOBS=${JOBS:-$(nproc)}
step() { printf '\n==== %s\n' "$*"; }
DATA=data/itch/subsets

step "1/9 release build"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build -j "$JOBS"

step "2/9 unit tests"
./build/domain_tests --gtest_brief=1
./build/engine_recovery_tests --gtest_brief=1
./build/connectivity_tests --gtest_brief=1
./build/fix_tests --gtest_brief=1
./build/futures_tests --gtest_brief=1
fixdir=$(mktemp -d); ./build/fix_trials "${FIX_TRIALS:-300}" 1 "$fixdir"; rm -rf "$fixdir"
./build/ouch_trials --trials "${OUCH_TRIALS:-300}"
QA_BUILD=build python3 tests/tools_tests.py
python3 tests/test_profit_levers.py
python3 -m unittest longterm.tests.test_longterm
python3 -m unittest rates.tests.test_rates
python3 -m unittest assetbacked.tests.test_assetbacked
python3 -m unittest mbs.tests.test_mbs
python3 -m unittest shopwatch.tests.test_domain shopwatch.tests.test_parsing shopwatch.tests.test_shops
python3 -m unittest statements.tests.test_statements
python3 -m unittest retail.tests.test_retail
python3 -m unittest quality.tests.test_quality
QA_BUILD=build python3 -m unittest etf.tests.test_etf
QA_BUILD=build python3 tests/outside_prices_test.py

step "3/9 hexagon rule (domain/ and application/ include no OS, socket or venue header)"
python3 tools/check_domain_purity.py

step "3b/9 formal checks: models, proofs and their link to the code (formal/get_tools.sh lean fetches the checkers; without them a part is skipped)"
QA_BUILD=build python3 formal/check.py

step "4/9 sanitizers (GCC ASan + UBSan): unit tests and fuzzing"
CXX=${SAN_CXX:-g++} cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DQA_SANITIZE=ON >/dev/null
cmake --build build-asan -j "$JOBS" --target domain_tests engine_recovery_tests connectivity_tests fix_tests futures_tests itch_fuzz connectivity_fuzz fix_fuzz dbn_fuzz
./build-asan/domain_tests --gtest_brief=1
./build-asan/engine_recovery_tests --gtest_brief=1
./build-asan/connectivity_tests --gtest_brief=1
./build-asan/fix_tests --gtest_brief=1
./build-asan/futures_tests --gtest_brief=1
./build-asan/dbn_fuzz --iterations "${DBN_FUZZ_ITERATIONS:-1000}" --seed "${FUZZ_SEED:-$RANDOM}"
./build-asan/fix_fuzz "${FIX_FUZZ_SECONDS:-15}"
./build-asan/connectivity_fuzz --iterations "${NET_FUZZ_ITERATIONS:-20000}"
CORPUS=()
[ -f "$DATA/QQQ_ITCH50.bin" ] && CORPUS=(--corpus "$DATA/QQQ_ITCH50.bin")
./build-asan/itch_fuzz --iterations "${FUZZ_ITERATIONS:-300}" --seed "${FUZZ_SEED:-$RANDOM}" "${CORPUS[@]}"

step "5/9 golden replay (determinism, recorded journals, book = sum of live orders at every message)"
./build/golden_replay
python3 tests/engine_equals_backtest.py --bin build --data "$DATA"

bash tests/connectivity/udp_equivalence.sh build

step "6/9 pcap round trip (MoldUDP64 with 0.1% loss and 30% duplicates must rebuild the same book)"
if [ -f "$DATA/20190730/CSCO_ITCH50.bin" ]; then
  tmp=$(mktemp -d)
  ./build/itch_to_pcap "$DATA/20190730/CSCO_ITCH50.bin" "$tmp/faulty.pcap" --drop 0.001 --dup 0.3 --seed 11
  ./build/pcap_replay "$tmp/faulty.pcap" "$DATA/20190730/CSCO_ITCH50.bin" CSCO
  rm -rf "$tmp"
else
  echo "skipped: no $DATA/20190730/CSCO_ITCH50.bin"
fi

step "7/9 benchmark (tracked in results/bench_history.csv)"
if [ -f "$DATA/AAPL_ITCH50.bin" ]; then
  out=$(./build/bench "$DATA/AAPL_ITCH50.bin" AAPL --cpu "${BENCH_CPU:-2}" --echo-cpu "${BENCH_ECHO_CPU:-4}")
  echo "$out" | grep -E "clock read|SPSC|market data|execution report"
  mkdir -p results
  [ -f results/bench_history.csv ] || echo "utc,host,metric,value_ns" > results/bench_history.csv
  now=$(date -u +%Y-%m-%dT%H:%M:%SZ)
  echo "$out" | awk -v t="$now" -v h="$(hostname)" '/^CI /{print t "," h "," $2 "," $3}' >> results/bench_history.csv
  if [ "${QA_BENCH_GATE:-0}" = "1" ] && [ -f tests/bench_baseline.txt ]; then
    fail=0
    while read -r metric base; do
      [ -z "$metric" ] || [ "${metric:0:1}" = "#" ] && continue
      now_v=$(echo "$out" | awk -v m="$metric" '$1=="CI" && $2==m {print $3}')
      [ -z "$now_v" ] && continue
      if awk -v n="$now_v" -v b="$base" 'BEGIN{exit !(n > b*1.10)}'; then
        echo "REGRESSION: $metric $now_v ns vs baseline $base ns (+10% allowed)"; fail=1
      fi
    done < tests/bench_baseline.txt
    [ "$fail" = 0 ] || exit 1
    echo "benchmark gate passed"
  fi
else
  echo "skipped: no $DATA/AAPL_ITCH50.bin"
fi

step "8/9 warm path, console and the phase 4 gate"
if command -v java >/dev/null && [ "$(java -version 2>&1 | awk -F'[".]' '/version/{print $2; exit}')" -ge 21 ]; then
  bash warm/build.sh
  java -cp warm/out/classes:warm/out/test-classes com.quantapp.warm.WarmSelfTest
  java -cp warm/out/classes:warm/out/test-classes com.quantapp.warm.SocialTest
  tmp=$(mktemp -d)
  ./build/ipc_selftest write "$tmp"
  java -cp warm/out/classes:warm/out/test-classes com.quantapp.warm.WarmSelfTest codec "$tmp"
  ./build/ipc_selftest check "$tmp"
  rm -rf "$tmp"
  if command -v npm >/dev/null; then (cd warm/console && npm ci --no-audit --no-fund >/dev/null && npm run build >/dev/null) && echo "console built"; fi
  python3 tools/phase4_gate.py
  tmp=$(mktemp -d)
  ./build/synth_market --root "$tmp" --seed 9 >/dev/null
  python3 tests/fault_injection.py crash --day "$tmp" --symbols ZSBNK,ZSTEL,ZSCAR --trials "${FAULT_TRIALS:-6}"
  python3 tests/fault_injection.py warm --day "$tmp" --symbols ZSBNK,ZSTEL,ZSCAR --trials "${FAULT_TRIALS:-6}"
  rm -rf "$tmp"
  if command -v node >/dev/null; then node tests/console_e2e.cjs --bin build; fi   # skips itself without Playwright
else
  echo "skipped: needs JDK 21+"
fi

step "9/9 done"
echo "all CI steps passed"
