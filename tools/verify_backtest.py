"""Independent check of a backtest: rebuild position and PnL from <prefix>_fills.csv and compare
with <prefix>_summary.json. Usage: python tools/verify_backtest.py results/AAPL [results/MSFT ...]
Sales also pay the SEC and FINRA fees the engine charges by default; for a run with other rates use
  --sec-fee-per-million X --taf-per-share Y   (both 0 for runs made before round 7)."""
import argparse, csv, json, math, sys
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("prefix", nargs="+")
ap.add_argument("--sec-fee-per-million", type=float, default=20.60)
ap.add_argument("--taf-per-share", type=float, default=0.000195)
args = ap.parse_args()
def sale_fee(px):  # USD per share sold, rounded to $0.0001 as the engine does
    return math.floor((px * args.sec_fee_per_million * 1e-6 + args.taf_per_share) * 1e4 + 0.5) / 1e4
def verify(prefix):
    s = json.load(open(prefix + "_summary.json"))
    cash = pos = 0.0; make = take = 0; reg = 0.0
    for r in csv.DictReader(open(prefix + "_fills.csv")):
        q = int(r["qty"]); px = float(r["price_usd"]); sgn = 1 if r["side"] == "B" else -1
        pos += sgn * q; cash -= sgn * q * px
        if sgn < 0: reg += q * sale_fee(px)
        if r["liquidity"] == "make": make += q
        else: take += q
    gross = cash + pos * s["close_usd"]
    fees = (make * s["params"]["maker_fee_e4"] + take * s["params"]["taker_fee_e4"]) / 1e4 + reg
    print(f'{prefix}: pos {pos:.0f} (reported {s["final_position"]}), gross {gross:.2f} (reported {s["gross_pnl_usd"]}), '
          f'net {gross - fees:.2f} (reported {s["net_pnl_usd"]}), maker {make} taker {take}')
    ok = abs(pos - s["final_position"]) < 1e-9 and abs(gross - s["gross_pnl_usd"]) < 0.02 and abs(gross - fees - s["net_pnl_usd"]) < 0.02
    print("  MATCH" if ok else "  MISMATCH"); return ok
sys.exit(0 if all([verify(p) for p in args.prefix]) else 1)
