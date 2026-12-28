"""Markout of passive fills by the state of the book at the fill (all symbols/days under a results root).
Usage: python tools/fill_state_markouts.py results/root   (expects <root>/<day>/<SYM>_fills.csv and _pnl.csv)
Markouts in cents/share, positive = good for us, rebate excluded."""
import bisect, csv, glob, os, sys
from collections import defaultdict
root = sys.argv[1]
G = defaultdict(lambda: [0, 0.0, 0.0])
def add(key, q, m5, m30):
    g = G[key]; g[0] += q; g[1] += m5 * q; g[2] += m30 * q
for fp in sorted(glob.glob(os.path.join(root, "*", "*_fills.csv"))):
    sym = os.path.basename(fp).split("_")[0]
    ts, mid = [], []
    for r in csv.DictReader(open(fp.replace("_fills.csv", "_pnl.csv"))):
        ts.append(float(r["time_s"])); mid.append(float(r["mid_usd"]))
    at = lambda t: mid[max(bisect.bisect_right(ts, t) - 1, 0)]
    for f in csv.DictReader(open(fp)):
        if f["liquidity"] != "make": continue
        q = int(f["qty"]); px = float(f["price_usd"]); s = 1 if f["side"] == "B" else -1; t = float(f["time_s"])
        m5 = 100 * s * (at(t + 5) - px); m30 = 100 * s * (at(t + 30) - px)
        lvl, ahead = float(f["level_others"]), float(f["queue_ahead"])
        behind = max(lvl - ahead, 0)
        a = s * float(f["alpha_ticks"])
        imb = s * float(f["imbalance_before"])
        sp = int(f["spread_ticks"])
        add(("all", ""), q, m5, m30)
        add(("reason", f["reason"]), q, m5, m30)
        add(("symbol", sym), q, m5, m30)
        if f["reason"] != "queue": continue
        add(("Q spread", min(sp, 4)), q, m5, m30)
        add(("Q others behind us", "0" if behind == 0 else "<=300" if behind <= 300 else "<=1000" if behind <= 1000 else "<=3000" if behind <= 3000 else ">3000"), q, m5, m30)
        add(("Q queue ahead", "0" if ahead <= 0 else "<=300" if ahead <= 300 else "<=1000" if ahead <= 1000 else ">1000"), q, m5, m30)
        add(("Q alpha for us", "<-0.3" if a < -0.3 else "-0.3..-0.1" if a < -0.1 else "-0.1..0.1" if a < 0.1 else "0.1..0.3" if a < 0.3 else ">0.3"), q, m5, m30)
        add(("Q own imbalance", "<-0.5" if imb < -0.5 else "<0" if imb < 0 else "<0.5" if imb < 0.5 else ">=0.5"), q, m5, m30)
        add(("Q spread1 x behind", f"sp{min(sp,2)} " + ("behind<=300" if behind <= 300 else "behind>300")), q, m5, m30)
print(f"{'group':<44}{'shares':>11}{'mk5 c':>8}{'mk30 c':>8}")
for k in sorted(G, key=lambda k: (k[0], str(k[1]))):
    g = G[k]
    print(f"{k[0] + ' ' + str(k[1]):<44}{g[0]:11,}{g[1] / g[0]:8.3f}{g[2] / g[0]:8.3f}")
