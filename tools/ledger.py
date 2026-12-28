"""Shared by the statistics tools: read one backtest run and price its fill ledger in integer units.

Everything is kept in the engine's own unit (USD x 10^4 x shares), so sums are exact, not float-approximate.
Mirrors FeeSchedule in application/market_maker.hpp. Standard library only."""
import csv
import glob
import json
import math
import os
from collections import defaultdict
from dataclasses import dataclass, field
from fractions import Fraction

SEC_PER_MILLION, TAF_PER_SHARE = 20.60, 0.000195


def e4(usd):
    """USD (float or string) to integer USD x 10^4."""
    return int(round(float(usd) * 10_000))


def _llround(x):  # C++ llround: halves away from zero
    return int(math.floor(x + 0.5)) if x >= 0 else -int(math.floor(-x + 0.5))


def regulatory_e4(price_e4, sec_per_million=SEC_PER_MILLION, taf_per_share=TAF_PER_SHARE):
    """SEC Section 31 + FINRA TAF for ONE share sold, rounded per share exactly as the engine does.

    The engine is built for CPUs with fused multiply-add, which rounds price x rate + taf once, not twice. That decides
    exact half-unit ties (at today's rates and penny prices up to $1,000 only $925.00 is affected), so it is mirrored."""
    return _llround(float(Fraction(price_e4) * Fraction(sec_per_million * 1e-6) + Fraction(taf_per_share * 1e4)))


@dataclass
class Fill:
    t: float
    sign: int       # +1 we bought, -1 we sold
    px: int         # USD x 10^4
    qty: int
    maker: bool
    mid2: int       # twice the mid just before the fill (twice, so a half tick stays an integer)


@dataclass
class Run:
    prefix: str
    summary: dict
    fills: list
    mark: int       # closing mid, USD x 10^4
    # aggregates; every fee schedule can be priced from these alone
    gross: int = 0
    maker_shares: int = 0
    taker_shares: int = 0
    sold: dict = field(default_factory=dict)  # price -> shares sold

    def fees(self, rebate, take_fee, sec=SEC_PER_MILLION, taf=TAF_PER_SHARE):
        """(maker, taker, regulatory) fees in units; the maker fee is negative when it is a rebate."""
        return (-e4(rebate) * self.maker_shares, e4(take_fee) * self.taker_shares,
                sum(regulatory_e4(p, sec, taf) * q for p, q in self.sold.items()))

    def net(self, rebate, take_fee, sec=SEC_PER_MILLION, taf=TAF_PER_SHARE):
        return self.gross - sum(self.fees(rebate, take_fee, sec, taf))


def load_run(prefix, tick=100):
    with open(prefix + "_summary.json") as f:
        s = json.load(f)
    fills, sweep = [], None
    with open(prefix + "_fills.csv", newline="") as f:
        for r in csv.DictReader(f):
            sign, px, maker = 1 if r["side"] == "B" else -1, e4(r["price_usd"]), r["liquidity"] == "make"
            if maker:  # ticks_from_touch is our price against our own side's best
                mid2 = 2 * (px + sign * int(r["ticks_from_touch"]) * tick) + sign * int(r["spread_ticks"]) * tick
            else:      # for taking orders it is measured from the limit price, which is not in the ledger; but the first
                if sweep is None or sweep[0] != (r["time_s"], sign):  # price a sweep pays is the other side's best
                    sweep = ((r["time_s"], sign), px)
                mid2 = 2 * sweep[1] - sign * int(r["spread_ticks"]) * tick
            fills.append(Fill(float(r["time_s"]), sign, px, int(r["qty"]), maker, mid2))
    run = Run(prefix, s, fills, e4(s["close_usd"]))
    sold = defaultdict(int)
    for x in fills:
        run.gross += x.sign * x.qty * (run.mark - x.px)
        if x.maker:
            run.maker_shares += x.qty
        else:
            run.taker_shares += x.qty
        if x.sign < 0:
            sold[x.px] += x.qty
    run.sold = dict(sold)
    return run


def fees_drive_quotes(summary, max_loss_usd=50_000.0, extra_fee_usd=0.0):
    """Why this run may NOT be repriced from its ledger, or None. Fees reach a decision only through the edge gate and
    the toxicity rule (both off by default; the caller checks its flags) and through the engine's loss stop."""
    if summary["kill_switch"]:
        return "the kill switch tripped, and its loss limit is measured after fees"
    if summary["max_drawdown_usd"] + abs(extra_fee_usd) >= max_loss_usd:
        return "the repriced drawdown could reach the engine's loss stop"
    return None


def prefixes(path):
    """Run prefixes under a directory, or the prefix itself."""
    if os.path.isdir(path):
        return sorted(p[: -len("_summary.json")] for p in glob.glob(os.path.join(path, "*_summary.json")))
    return [path]
