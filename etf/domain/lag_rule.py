"""The lagging-quote rule of docs/ETF.md, written for reading. apps/etf_quotes/lag_rule.hpp is the fast copy that runs the study;
the tests check that both make the same trades. Prices in USD x 10^4, times in nanoseconds since midnight."""
import math
from bisect import bisect_right
from collections import namedtuple
from dataclasses import dataclass

SECOND = 10**9
MINUTE = 60 * SECOND
BETA_FROM, BETA_STEP, BETA_SAMPLES = 575 * MINUTE, 30 * SECOND, 20
START, STOP, FORCE = 600 * MINUTE, 950 * MINUTE, 960 * MINUTE - SECOND
TAKE_FEE, SEC_RATE, TAF = 30.0, 20.60e-6, 1.95
MAX_NOTIONAL = 50_000e4

Touch = namedtuple("Touch", "ts bid bid_qty ask ask_qty")
NOTHING = Touch(0, 0, 0, 0, 0)
Fill = namedtuple("Fill", "ts leg signed_qty price")      # leg 0 = leader, 1 = follower


def valid(t):
    return 0 < t.bid < t.ask


def mid(t):
    return 0.5 * (t.bid + t.ask)


def sale_fee(price):
    return price * SEC_RATE + TAF


def fees(fill):
    return abs(fill.signed_qty) * (TAKE_FEE + (sale_fee(fill.price) if fill.signed_qty < 0 else 0.0))


def net(fills):
    """USD, once the position is flat."""
    return (-sum(f.signed_qty * f.price for f in fills) - sum(map(fees, fills))) / 1e4


class Series:
    def __init__(self, touches):
        self.touches = touches
        self.times = [t.ts for t in touches]

    def at(self, ts):
        i = bisect_right(self.times, ts)
        return self.touches[i - 1] if i else NOTHING


def estimate_beta(leader, follower, ts):
    """Least squares through zero on 30-second returns that ended at or before ts; 0 while unknown."""
    points = [(leader.at(t), follower.at(t)) for t in range(BETA_FROM, min(ts, FORCE - 1) + 1, BETA_STEP)]
    moves = [(mid(l1) / mid(l0) - 1, mid(f1) / mid(f0) - 1) for (l0, f0), (l1, f1) in zip(points, points[1:])
             if all(map(valid, (l0, f0, l1, f1)))]
    xy = sum(x * y for x, y in moves)
    return xy / sum(x * x for x, _ in moves) if len(moves) >= BETA_SAMPLES and xy > 0 else 0.0


@dataclass(frozen=True)
class Signal:
    direction: int
    limit: int
    want: int
    hedge_ratio: float
    hedge_direction: int
    margin: float


def signal(leader, follower, beta, ts, window, pair):
    """The order this moment calls for, or None. Reads nothing stamped after ts."""
    l0, l1, f0, f1 = leader.at(ts - window), leader.at(ts), follower.at(ts - window), follower.at(ts)
    if not beta or not all(map(valid, (l0, l1, f0, f1))):
        return None
    expected, done = beta * (mid(l1) / mid(l0) - 1), mid(f1) / mid(f0) - 1
    if expected == 0:
        return None
    direction = 1 if expected > 0 else -1
    if done * direction > 0.5 * expected * direction:
        return None
    ratio = abs(beta) * mid(f1) / mid(l1)
    cost = f1.ask - f1.bid + 2 * TAKE_FEE + sale_fee(mid(f1))
    if pair:
        cost += ratio * (l1.ask - l1.bid + 2 * TAKE_FEE + sale_fee(mid(l1)))
    return Signal(direction, f1.ask if direction > 0 else f1.bid, int(MAX_NOTIONAL / mid(f1)), ratio,
                  -direction if beta > 0 else direction, abs(expected - done) * mid(f1) / cost)


class Taker:
    def __init__(self, series, leg, fills):
        self.series, self.leg, self.fills = series, leg, fills
        self.taken = {True: {}, False: {}}                # buy? -> {price: shares we took that the record still shows}
        self.seen = {True: 0, False: 0}

    def _update(self, buy, ts):
        levels, end = self.taken[buy], bisect_right(self.series.times, ts)
        for t in self.series.touches[self.seen[buy]:end] if levels else ():
            price, size = (t.ask, t.ask_qty) if buy else (t.bid, t.bid_qty)
            for p in list(levels):
                if not price or (p < price if buy else p > price):
                    del levels[p]
            if price in levels:
                levels[price] = min(levels[price], size)
        self.seen[buy] = end

    def take(self, ts, buy, want, limit=None):
        self._update(buy, ts)
        t = self.series.at(ts)
        if not valid(t):
            return 0
        price, size = (t.ask, t.ask_qty) if buy else (t.bid, t.bid_qty)
        if limit is not None and (price > limit if buy else price < limit):
            return 0
        q = max(0, min(want, size - self.taken[buy].get(price, 0)))
        if q:
            self.taken[buy][price] = self.taken[buy].get(price, 0) + q
            self.fills.append(Fill(ts, self.leg, q if buy else -q, price))
        return q

    def work(self, ts, until, buy, left):
        last = ts
        while left > 0 and ts < until:
            q = self.take(ts, buy, left)
            if q:
                left, last = left - q, ts
            ts += SECOND
        return left, last

    def force(self, buy, left):
        if left:
            t = next(t for t in reversed(self.series.touches[:bisect_right(self.series.times, FORCE)]) if valid(t))
            self.fills.append(Fill(FORCE, self.leg, left if buy else -left, t.ask if buy else t.bid))


def trade(leader, follower, fixed_beta, window, margin, hold, pair, latency):
    """Every fill of one day."""
    fills, busy, last_prices = [], -1, None
    l, f = Taker(leader, 0, fills), Taker(follower, 1, fills)
    for ts in sorted(set(leader.times) | set(follower.times)):
        if not START <= ts < STOP:
            continue
        a, b = leader.at(ts), follower.at(ts)
        prices, before = (a.bid, a.ask, b.bid, b.ask), last_prices
        last_prices = prices
        if ts <= busy or prices == before:
            continue
        s = signal(leader, follower, fixed_beta or estimate_beta(leader, follower, ts), ts, window, pair)
        if s is None or s.margin < margin:
            continue
        busy = entry = ts + latency
        buy = s.direction > 0
        held = f.take(entry, buy, s.want, s.limit)
        if not held:
            continue
        leave = entry + hold + latency
        hedge = math.floor(s.hedge_ratio * held + 0.5) if pair else 0
        missing, _ = l.work(entry + latency, leave, s.hedge_direction > 0, hedge)
        f_left, f_time = f.work(leave, FORCE, not buy, held)
        l_left, l_time = l.work(leave, FORCE, s.hedge_direction < 0, hedge - missing)
        busy = max(f_time, l_time)
        f.force(not buy, f_left)
        l.force(s.hedge_direction < 0, l_left)
        if f_left or l_left:
            break
    return fills
