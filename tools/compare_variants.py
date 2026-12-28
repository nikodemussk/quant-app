"""Summarise variant runs: python tools/compare_variants.py results/dev 50,500"""
import json, os, sys
root, lats = sys.argv[1], [int(x) for x in sys.argv[2].split(",")]
syms = ["AAPL", "MSFT", "INTC", "CSCO", "AMD", "QQQ"]
order = ["base", "R1", "R2", "R3", "R1R2", "R1R3", "R1R2R3", "T", "R1R2T"]
for lat in lats:
    print(f"\n{lat} us   " + "".join(f"{s:>9}" for s in syms) + f"{'TOTAL':>10}{'shares':>10}{'mk1s c':>8}{'maxDD$':>8}")
    for v in order:
        d = os.path.join(root, v)
        if not os.path.isdir(d): continue
        row, tot, sh, mk, dd = [], 0.0, 0, 0.0, 0.0
        for s in syms:
            j = json.load(open(os.path.join(d, f"{s}_lat{lat}us_summary.json")))
            n = j["maker_shares"] + j["taker_shares"]
            row.append(j["net_pnl_usd"]); tot += j["net_pnl_usd"]; sh += n; mk += j["markout_1s"] * n; dd += j["max_drawdown_usd"]
        print(f"{v:<9}" + "".join(f"{x:9.0f}" for x in row) + f"{tot:10.0f}{sh:10,}{100 * mk / max(sh, 1):8.3f}{dd:8.0f}")
