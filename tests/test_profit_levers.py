"""Pricing and adding up in tools/profit_levers.py, on made-up fills:  python3 tests/test_profit_levers.py"""
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import profit_levers as pl  # noqa: E402
from ledger import load_run, regulatory_e4  # noqa: E402

CFG = {"tape_rebate_usd": {"A": 0.0018, "B": 0.0018, "C": 0.0013}, "symbols": {"AAA": "A", "CCC": "C"}}
HEAD = "time_s,side,price_usd,qty,liquidity,reason,imbalance_before,ticks_from_touch,level_others,queue_ahead,spread_ticks,alpha_ticks\n"


def made_up_run(folder):
    """Buy 200 at 10.00 and sell 300 at 10.01 passively, buy 100 back at 10.02 by taking; closing mid 10.015."""
    prefix = os.path.join(folder, "AAA")
    with open(prefix + "_fills.csv", "w", encoding="utf-8") as f:
        f.write(HEAD + "1,B,10.0000,200,make,queue,0,0,150,0,1,0\n2,S,10.0100,300,make,queue,0,0,900,0,1,0\n3,B,10.0200,100,take,took,0,0,0,0,1,0\n")
    with open(prefix + "_summary.json", "w", encoding="utf-8") as f:
        json.dump({"close_usd": 10.015, "net_pnl_usd": 0, "net_pnl_no_rebate_usd": 0, "market_volume": 6000, "low_usd": 9, "max_abs_position": 200,
                   "kill_switch": False}, f)
    return load_run(prefix)


def names():
    return {"AAA": {"gross": 10_000, "maker": 1000, "taker": 100, "regulatory": 500}, "CCC": {"gross": -2_000, "maker": 3000, "taker": 0, "regulatory": 100}}


class ProfitLevers(unittest.TestCase):
    def test_condensed_run_prices_like_the_ledger(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = made_up_run(tmp)
            r = pl.condense(run)
        self.assertEqual((r["gross"], r["maker"], r["taker"]), (200 * 150 - 300 * 50 - 100 * 50, 500, 100))
        self.assertEqual(r["regulatory"], 300 * regulatory_e4(100_100))
        self.assertEqual(r["depth"], [0, 200, 0, 0, 300, 0, 0, 0])
        for rebate, take in ((0.0018, 0.003), (0.0, 0.003), (0.0031, 0.001)):
            self.assertEqual(pl.net_e4(r, round(rebate * 1e4), round(take * 1e4)), run.net(rebate, take))
        self.assertEqual(pl.net_e4(r, 18, per_share_e4=2), run.net(0.0018, 0.003) - 2 * 600)

    def test_desk_net_uses_each_tape(self):
        self.assertEqual(pl.desk_net(names(), CFG), (10_000 + 18_000 - 3_000 - 500 - 2_000 + 39_000 - 100) / 1e4)
        self.assertEqual(pl.desk_net(names(), CFG, rebate=0), (10_000 - 3_000 - 500 - 2_000 - 100) / 1e4)
        self.assertEqual(pl.desk_net(names(), CFG, skip=("CCC",)), 24_500 / 1e4)

    def test_break_even_is_where_the_mean_is_zero(self):
        days = [names(), {"AAA": names()["AAA"]}]
        fall = pl.break_even_shift(days, CFG)
        self.assertAlmostEqual(sum(pl.desk_net(d, CFG, extra=-fall) for d in days), 0)
        self.assertAlmostEqual(pl.average_rebate(days, CFG), (18 * 2000 + 13 * 3000) / 5000)

    def test_crossing(self):
        self.assertAlmostEqual(pl.crossing([0, 5, 10], [-20, -10, 30]), 6.25)
        self.assertIsNone(pl.crossing([0, 5], [1, 2]))

    def test_size_scales_all_four_limits(self):
        frozen = {"--qty": "200", "--max-pos": "2000", "--max-pos-usd": "50000", "--stop-loss-usd": "250"}
        self.assertEqual(pl.size_flags(frozen, 0.5), {"--qty": "100", "--max-pos": "1000", "--max-pos-usd": "25000", "--stop-loss-usd": "125"})
        self.assertEqual(pl.size_flags(frozen, 1), frozen)

    def test_cache_refuses_other_flags(self):
        with tempfile.TemporaryDirectory() as tmp:
            pl.save(tmp, "v", "20260101", {"--qty": "1"}, names())
            self.assertTrue(pl.is_done(tmp, "v", "20260101", {"--qty": "1"}))
            self.assertEqual(pl.load(tmp, "v", "20260101"), names())
            with self.assertRaises(SystemExit):
                pl.is_done(tmp, "v", "20260101", {"--qty": "2"})


if __name__ == "__main__":
    unittest.main()
