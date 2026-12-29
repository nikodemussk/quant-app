"""Equal-weight yearly portfolios: their return, what was traded, and what that cost."""
from dataclasses import dataclass


@dataclass(frozen=True)
class Costs:
    side: float = 0.0015    # of every dollar bought or sold: half the spread, impact and commission
    borrow: float = 0.0050  # a year, on the short leg


@dataclass(frozen=True)
class LegYear:
    gross: float   # return before costs
    traded: float  # dollars traded per dollar of the leg, bought plus sold
    ended: dict    # weights at the end of the year, before the next change


def leg_year(names, returns, before):
    """One year of an equal-weight leg. `returns` lacks names left out on purpose; `before` holds last year's end weights."""
    kept = [n for n in names if n in returns]
    if not kept:
        return LegYear(0.0, sum(before.values()), {})
    w = 1 / len(kept)
    gross = sum(w * returns[n] for n in kept)
    traded = sum(abs((w if n in returns else 0.0) - before.get(n, 0.0)) for n in set(kept) | set(before))
    total = 1 + gross
    ended = {n: w * (1 + returns[n]) / total for n in kept} if total > 0 else {}
    return LegYear(gross, traded, ended)


def without(leg, gone):
    """End weights once the positions of vanished companies have turned into cash by themselves (no sale to pay for)."""
    return {n: w for n, w in leg.ended.items() if n not in gone}


def long_net(leg, costs):
    return leg.gross - leg.traded * costs.side


def spread_net(long, short, costs):
    """One dollar long against one dollar short."""
    return long.gross - short.gross - (long.traded + short.traded) * costs.side - costs.borrow
