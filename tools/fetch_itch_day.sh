#!/usr/bin/env bash
# Downloads one of Nasdaq's public ITCH sample days, checks it, keeps only the wanted symbols and deletes the big file.
#   tools/fetch_itch_day.sh FILE_ON_SERVER YYYYMMDD [SYMBOLS_CSV]
# The default symbols are those of tools/frozen_config.json. Needs about 6 to 13 GB free while it runs. It prints no
# prices or results. The data is Nasdaq's: keep it out of the repository (data/ is ignored).
#   EXTRACT=build/itch_extract  OUT=data/itch/subsets  RAW=data/itch
set -euo pipefail
cd "$(dirname "$0")/.."
FILE=$1; DAY=$2
[[ $FILE =~ ^[A-Za-z0-9][A-Za-z0-9._-]*\.gz$ && $DAY =~ ^20[0-9]{6}$ ]] || { echo "bad file name or day" >&2; exit 2; }
SYMS=${3:-$(python3 -c 'import json; print(",".join(json.load(open("tools/frozen_config.json"))["symbols"]))')}
EXTRACT=${EXTRACT:-build/itch_extract}; OUT=${OUT:-data/itch/subsets}/$DAY; RAW=${RAW:-data/itch}
mkdir -p "$OUT" "$RAW"
[ -e "$OUT/.complete" ] && { echo "$DAY is already there"; exit 0; }
curl -fsS --retry 8 --retry-all-errors --retry-delay 5 -C - -o "$RAW/$FILE" "https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/$FILE"
gzip -t "$RAW/$FILE"        # its own CRC and length: catches a cut or damaged download
rc=2; while [ $rc = 2 ]; do rc=0; "$EXTRACT" "$RAW/$FILE" "$OUT" "$SYMS" --budget-s 600 >"$OUT/.extract.log" 2>&1 || rc=$?; done
[ $rc = 0 ] || { tail -3 "$OUT/.extract.log" >&2; exit 1; }
rm -f "${RAW:?}/${FILE:?}"
find "$OUT" -name "*_ITCH50.bin" -size 0 -delete   # a symbol that was not listed that day is missing, not empty
touch "$OUT/.complete"
echo "$DAY ready: $(find "$OUT" -name '*_ITCH50.bin' -size +0 | wc -l) symbols"
