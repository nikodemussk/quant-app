"""Six rules that act on shelf prices: an industry's shares against the market.

A signal for month m is published in the middle of m+1. The rule trades at the end of m+1 and earns from m+2 on."""
from dataclasses import dataclass

DELAY = 2         # from the month the prices belong to, to the first month that is earned
LEG_COST = 0.10   # % of the amount traded, for each of the two sides (industry and market)
BORROW = 0.50     # % a year on whatever is sold short
MOST_STALE = 3    # months a signal lives on when a price index is not published


@dataclass(frozen=True)
class Rule:
    signal: str   # which measure of discounting
    style: str    # "long and short": +1 or -1; "avoid or hold": +1 or 0

    @property
    def name(self):
        return f"{self.signal}, {self.style}"

    def position(self, value):
        """+1 holds the industry instead of the market; -1 shorts it against the market. A shelf price fall is a negative value."""
        if value >= 0:
            return 1.0
        return -1.0 if self.style == "long and short" else 0.0


SIGNALS = ("relative price", "deeper discounts", "squeeze")
CANDIDATES = tuple(Rule(s, style) for s in SIGNALS for style in ("long and short", "avoid or hold"))


@dataclass(frozen=True)
class Month:
    gross: float
    costs: float
    positions: tuple

    @property
    def net(self):
        return self.gross - self.costs


def known_signal(series, earning_month):
    """The newest signal published before the month in which it earns."""
    return next((series[m] for m in range(earning_month - DELAY, earning_month - DELAY - MOST_STALE - 1, -1) if m in series), None)


def run(rule, signals, excess, first, last, cost_multiple=1.0):
    """{month: Month} for equal parts in every industry that has a signal.

    signals: {industry: {month: value}}; excess: {industry: {month: return less the market's, %}}."""
    out, held = {}, {}
    for m in range(first, last + 1):
        wanted = {i: known_signal(signals[i], m) for i in signals if m in excess[i]}
        wanted = {i: rule.position(v) for i, v in wanted.items() if v is not None}
        now = {i: p / len(wanted) for i, p in wanted.items()}
        traded = sum(abs(now.get(i, 0.0) - held.get(i, 0.0)) for i in signals)
        short = sum(abs(p) for p in now.values()) if rule.style == "long and short" else 0.0
        costs = cost_multiple * (2 * LEG_COST * traded + BORROW / 12 * short)
        out[m] = Month(sum(p * excess[i][m] for i, p in now.items()), costs, tuple(now.get(i, 0.0) for i in signals))
        held = now
    return out
