"""Independent check of a backtest: rebuild position and PnL from <prefix>_fills.csv and compare
with <prefix>_summary.json. Usage: python tools/verify_backtest.py results/AAPL [results/MSFT ...]"""
import csv, json, sys
def verify(prefix):
    s = json.load(open(prefix + "_summary.json"))
    cash = pos = 0.0; make = take = 0
    for r in csv.DictReader(open(prefix + "_fills.csv")):
        q = int(r["qty"]); px = float(r["price_usd"]); sgn = 1 if r["side"] == "B" else -1
        pos += sgn * q; cash -= sgn * q * px
        if r["liquidity"] == "make": make += q
        else: take += q
    gross = cash + pos * s["close_usd"]
    fees = (make * s["params"]["maker_fee_e4"] + take * s["params"]["taker_fee_e4"]) / 1e4
    print(f'{prefix}: pos {pos:.0f} (reported {s["final_position"]}), gross {gross:.2f} (reported {s["gross_pnl_usd"]}), '
          f'net {gross - fees:.2f} (reported {s["net_pnl_usd"]}), maker {make} taker {take}')
    ok = abs(pos - s["final_position"]) < 1e-9 and abs(gross - s["gross_pnl_usd"]) < 0.02 and abs(gross - fees - s["net_pnl_usd"]) < 0.02
    print("  MATCH" if ok else "  MISMATCH"); return ok
sys.exit(0 if all(verify(p) for p in sys.argv[1:]) else 1)
