#!/usr/bin/env python3
"""Where a backtest's money came from.

    python3 tools/pnl_attribution.py results/30jul [results/AAPL ...] [--horizon 1|10|60] [--csv out.csv]

    net = spread capture + adverse selection + inventory + rebate - taker fees - regulatory fees

  spread capture     mid just before each fill, against the fill price (from the venue's fill diagnostics)
  adverse selection  how far the mid then moved against (-) or for (+) us within the horizon
  inventory          what the mid did after the horizon, up to the closing mark
The parts are integers in USD x 10^4 and add up to the net rebuilt from the fill ledger with no remainder. That net
is checked against the one the engine reported; a difference above one cent exits 1.

Precision: the engine reports markouts to $0.00001 a share, so the line BETWEEN adverse selection and inventory is
good to half of that times the shares traded (about $0.50 per 100,000 shares). When one order sweeps several levels,
"just before the fill" is after its earlier prints, so spread is lower and adverse selection milder than if measured
from before the whole sweep. The total is not affected by either."""
import argparse
import csv
import sys

from ledger import SEC_PER_MILLION, TAF_PER_SHARE, e4, load_run, prefixes

PARTS = ("spread", "adverse", "inventory", "rebate", "taker_fee", "regulatory")


def attribute(run, horizon=10, sec=SEC_PER_MILLION, taf=TAF_PER_SHARE):
    """Parts in units of USD x 10^4; they sum to `net` exactly."""
    spread2 = sum(f.sign * f.qty * (f.mid2 - 2 * f.px) for f in run.fills)
    shares = run.maker_shares + run.taker_shares
    markout = round(run.summary[f"markout_{horizon}s"] * 10_000 * shares)
    spread = spread2 // 2  # lots are whole hundreds, so this is exact; an odd lot moves half a unit into `adverse`
    p = run.summary["params"]
    maker, taker, reg = run.fees(-p["maker_fee_e4"] / 1e4, p["taker_fee_e4"] / 1e4, sec, taf)
    out = {"spread": spread, "adverse": markout - spread, "inventory": run.gross - markout,
           "rebate": -maker, "taker_fee": -taker, "regulatory": -reg}
    out["net"] = run.gross - maker - taker - reg
    assert sum(out[k] for k in PARTS) == out["net"]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="+")
    ap.add_argument("--horizon", type=int, choices=(1, 10, 60), default=10)
    ap.add_argument("--tick", type=float, default=0.01)
    ap.add_argument("--sec-fee-per-million", type=float, default=SEC_PER_MILLION)
    ap.add_argument("--taf-per-share", type=float, default=TAF_PER_SHARE)
    ap.add_argument("--csv")
    a = ap.parse_args()
    rows, bad = [], []
    for path in a.paths:
        for prefix in prefixes(path):
            run = load_run(prefix, e4(a.tick))
            r = attribute(run, a.horizon, a.sec_fee_per_million, a.taf_per_share)
            if abs(r["net"] / 1e4 - run.summary["net_pnl_usd"]) > 0.0101:
                bad.append(f"{prefix}: ledger net {r['net'] / 1e4:.4f}, engine reported {run.summary['net_pnl_usd']}")
            rows.append((prefix, r))
    if not rows:
        sys.exit("no runs found")
    cols = PARTS + ("net",)
    total = {k: sum(r[k] for _, r in rows) for k in cols}
    print(f"{'USD, ' + str(a.horizon) + ' s horizon':<28}" + "".join(f"{c:>12}" for c in cols))
    for name, r in rows + ([("TOTAL", total)] if len(rows) > 1 else []):
        print(f"{name[-28:]:<28}" + "".join(f"{r[c] / 1e4:12.2f}" for c in cols))
    if a.csv:
        with open(a.csv, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(("run",) + cols)
            w.writerows([n] + [f"{r[c] / 1e4:.4f}" for c in cols] for n, r in rows)
    for b in bad:
        print("MISMATCH", b, file=sys.stderr)
    print("every run reconciles with the engine to the cent" if not bad else f"{len(bad)} runs do NOT reconcile")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
