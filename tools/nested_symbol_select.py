"""Nested leave-one-day-out selection per symbol: for each test day and symbol, pick the variant (or 'off')
with the best edge on the other days, then score it on the test day.
Usage: python tools/nested_symbol_select.py results/round4fifo/lat50 [variant,variant,...]"""
import json, os, sys
root = sys.argv[1]
D = ["20190730", "20190130", "20191230"]; S = ["AAPL", "MSFT", "INTC", "CSCO", "AMD", "QQQ"]
V = sys.argv[2].split(",") if len(sys.argv) > 2 else sorted(os.listdir(root))
def edge(j):
    n = j["maker_shares"] + j["taker_shares"]; p = j["params"]
    return n * j["markout_10s"] - (j["maker_shares"] * p["maker_fee_e4"] + j["taker_shares"] * p["taker_fee_e4"]) / 1e4
R = {}
for v in V:
    for d in D:
        for s in S:
            j = json.load(open(f"{root}/{v}/{d}/{s}_summary.json"))
            R[(v, d, s)] = dict(edge=edge(j), net=j["net_pnl_usd"], sh=j["maker_shares"] + j["taker_shares"])
OFF = dict(edge=0.0, net=0.0, sh=0)
te = tn = ts = 0
for d in D:
    tr = [x for x in D if x != d]
    picks = []
    for s in S:
        cands = [(sum(R[(v, x, s)]["edge"] for x in tr), v) for v in V] + [(0.0, "off")]
        sc, best = max(cands)
        r = OFF if best == "off" else R[(best, d, s)]
        te += r["edge"]; tn += r["net"]; ts += r["sh"]
        picks.append(f"{s}:{best}({r['edge']:+.0f}/{r['net']:+.0f})")
    print(f"test {d}: " + "  ".join(picks))
print(f"out-of-sample 3 days: edge {te:.0f}  net {tn:.0f}  shares {ts:,}  ({100 * tn / max(ts, 1):.3f} c/share net)")
