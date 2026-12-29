"""Scores from financial statements, ranks, and the best and worst fifth. Every score: higher is better."""
import math
from dataclasses import dataclass
from typing import Optional

FEWEST_SIGNALS = 6  # of the nine in the health count
FEWEST_PARTS = 3    # of the four in the combined rank
FIFTH = 5


@dataclass(frozen=True)
class Accounts:
    """One company's year, in dollars. None means not reported under a tag we read."""
    assets: Optional[float] = None
    current_assets: Optional[float] = None
    current_debts: Optional[float] = None
    long_debt: Optional[float] = None
    income: Optional[float] = None
    cash_flow: Optional[float] = None    # from operations
    revenue: Optional[float] = None
    gross_profit: Optional[float] = None
    bought_back: Optional[float] = None  # paid for own shares
    issued: Optional[float] = None       # received for new shares


@dataclass(frozen=True)
class Known:
    """What was public about a company when the portfolio was formed."""
    now: Accounts      # the last finished year
    before: Accounts   # the year before
    float_value: float  # market value held by outsiders, a year before formation


def ratio(a, b):
    return a / b if a is not None and b is not None and b > 0 else None


def minus(a, b):
    return a - b if a is not None and b is not None else None


def above(a, b):
    return a > b if a is not None and b is not None else None


def gross_profitability(k):
    return ratio(k.now.gross_profit, k.now.assets)


def cash_backing(k):
    """Minus accruals: operating cash flow less income, on average assets."""
    if k.now.assets is None or k.before.assets is None:
        return None
    return ratio(minus(k.now.cash_flow, k.now.income), (k.now.assets + k.before.assets) / 2)


def net_payback(k):
    """Shares bought back less shares sold, on the company's float. Nothing reported counts as nothing done."""
    return ratio((k.now.bought_back or 0.0) - (k.now.issued or 0.0), k.float_value)


def cheapness(k):
    return ratio(k.now.cash_flow, k.float_value)


def health_signals(k):
    """Piotroski's nine yes-or-no questions; None where the statements do not answer."""
    now, old = k.now, k.before
    return (above(now.income, 0.0),
            above(now.cash_flow, 0.0),
            above(ratio(now.income, now.assets), ratio(old.income, old.assets)),
            above(now.cash_flow, now.income),
            above(ratio(old.long_debt, old.assets), ratio(now.long_debt, now.assets)),
            above(ratio(now.current_assets, now.current_debts), ratio(old.current_assets, old.current_debts)),
            (now.issued or 0.0) <= (now.bought_back or 0.0),
            above(ratio(now.gross_profit, now.revenue), ratio(old.gross_profit, old.revenue)),
            above(ratio(now.revenue, now.assets), ratio(old.revenue, old.assets)))


def health(k):
    """Share of the answered questions answered yes; ties go to the higher cash flow on assets."""
    answers = [a for a in health_signals(k) if a is not None]
    if len(answers) < FEWEST_SIGNALS:
        return None
    return sum(answers) / len(answers), ratio(k.now.cash_flow, k.now.assets) or 0.0


def scores_of(score, companies):
    return {name: s for name, k in companies.items() if (s := score(k)) is not None}


def ranks(scores):
    """{name: 0 (worst) to 1 (best)}; equal scores share their middle rank."""
    order, out, i = sorted(scores, key=lambda n: (scores[n], n)), {}, 0
    while i < len(order):
        j = i
        while j < len(order) and scores[order[j]] == scores[order[i]]:
            j += 1
        for name in order[i:j]:
            out[name] = (i + j - 1) / 2 / max(1, len(order) - 1)
        i = j
    return out


COMBINED_PARTS = (gross_profitability, cash_backing, net_payback, cheapness)


def combined(companies):
    """Mean rank of profitable, cash-generating, conservatively financed and cheap."""
    parts = [ranks(scores_of(part, companies)) for part in COMBINED_PARTS]
    found = {n: [p[n] for p in parts if n in p] for n in companies}
    return {n: math.fsum(r) / len(r) for n, r in found.items() if len(r) >= FEWEST_PARTS}


@dataclass(frozen=True)
class Rule:
    name: str
    score: Optional[object] = None  # None: the combined rank

    def scores(self, companies):
        return combined(companies) if self.score is None else scores_of(self.score, companies)


COMBINED = Rule("combined rank")
RULES = (Rule("gross profitability", gross_profitability), Rule("health count", health), Rule("cash backing", cash_backing),
         Rule("net payback", net_payback), COMBINED)


def fifths(scores):
    """(best fifth, worst fifth), best first and worst first."""
    order = sorted(scores, key=lambda n: (scores[n], n))
    n = len(order) // FIFTH
    return order[::-1][:n], order[:n]
