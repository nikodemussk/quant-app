"""Attribute a backtest's fills: markout by fill reason, distance from touch and queue imbalance.
Usage: python tools/fill_attribution.py results/dev/base/AAPL_lat50us [more prefixes...]
Markouts use the per-second mid in <prefix>_pnl.csv, signed so positive = good for us, in cents/share."""
import bisect, csv, sys
from collections import defaultdict

def load(prefix):
    ts, mid = [], []
    for r in csv.DictReader(open(prefix + "_pnl.csv")):
        ts.append(float(r["time_s"])); mid.append(float(r["mid_usd"]))
    fills = list(csv.DictReader(open(prefix + "_fills.csv")))
    return ts, mid, fills

def mid_at(ts, mid, t):
    i = bisect.bisect_right(ts, t) - 1
    return mid[max(i, 0)]

groups = defaultdict(lambda: [0, 0.0, 0.0])  # shares, sum(markout*q) at 10s, at 60s
for prefix in sys.argv[1:]:
    ts, mid, fills = load(prefix)
    for f in fills:
        q = int(f["qty"]); px = float(f["price_usd"]); s = 1 if f["side"] == "B" else -1; t = float(f["time_s"])
        m10 = 100 * s * (mid_at(ts, mid, t + 10) - px); m60 = 100 * s * (mid_at(ts, mid, t + 60) - px)
        imb = float(f["imbalance_before"]) * s  # >0: our side's queue is the bigger one
        keys = [("reason", f["reason"]), ("ticks_from_touch", min(int(f["ticks_from_touch"]), 2)),
                ("own_side_imbalance", "<-0.5" if imb < -0.5 else "-0.5..0" if imb < 0 else "0..0.5" if imb < 0.5 else ">0.5")]
        for k in keys + [("all", "")]:
            g = groups[k]; g[0] += q; g[1] += m10 * q; g[2] += m60 * q
print(f"{'group':<38}{'shares':>10}{'mk10 c/sh':>11}{'mk60 c/sh':>11}")
for k in sorted(groups, key=lambda k: (k[0], str(k[1]))):
    sh, a, b = groups[k]
    print(f"{k[0] + ' ' + str(k[1]):<38}{sh:>10,}{a / sh:>11.3f}{b / sh:>11.3f}")
