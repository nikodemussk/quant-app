"""Run: QA_BUILD=build python3 -m unittest etf.tests.test_etf     (tests that need the C++ program are skipped without it)"""
import os
import random
import struct
import tempfile
import unittest

from ..adapters.engine import parse, run_engine
from ..application import research
from ..application.ports import DayOfTrading, DayResults, Resting
from ..domain import lag_rule as rule
from ..domain.evidence import best, t_quantile, weigh
from ..domain.information import Sums, fit, gain
from ..domain.lag_rule import MINUTE, SECOND, Series, Touch
from ..domain.study import LATENCIES_US, PAIRS, PULLS, SETTINGS, Pair, early

BINARY = os.path.join(os.environ.get("QA_BUILD", "build"), "etf_quotes")
US = 1_000
T0 = 600 * MINUTE + 10 * SECOND
BEFORE = 570 * MINUTE
INVERSE = Pair("AAA", "BBB", -3.0)


def quote(ts, bid, ask, bid_qty=5000, ask_qty=5000):
    return Touch(ts, round(bid * 1e4), bid_qty, round(ask * 1e4), ask_qty)


# The leader falls 1% at T0. An inverse fund with factor -3 should rise 3%, and does, 300 us later.
LEADER = [quote(BEFORE, 100.00, 100.01), quote(T0, 99.00, 99.01)]
FOLLOWER = [quote(BEFORE, 10.00, 10.01, ask_qty=1000), quote(T0 + 300 * US, 10.30, 10.31)]


def slow(leader, follower, beta=-3.0, window=SECOND, margin=1, hold=10 * SECOND, pair=False, latency=50 * US):
    return rule.trade(Series(leader), Series(follower), beta, window, margin, hold, pair, latency)


def as_csv(touches, executions=()):
    return "".join(f"Q,{t.ts},{t.bid},{t.bid_qty},{t.ask},{t.ask_qty}\n" for t in touches) + "".join(f"E,{ts},{p},{q},{s}\n" for ts, p, q, s in executions)


def engine(leader, follower, *arguments, beta=-3.0, executions=()):
    with tempfile.TemporaryDirectory() as folder:
        for name, content in (("AAA", as_csv(leader)), ("BBB", follower if isinstance(follower, bytes) else as_csv(follower, executions))):
            with open(os.path.join(folder, name + ("_ITCH50.bin" if isinstance(content, bytes) else ".csv")), "wb") as f:
                f.write(content if isinstance(content, bytes) else content.encode())
        return run_engine(BINARY, folder, ["--pairs", f"AAA:BBB:{beta}", *arguments])


def fast(leader, follower, beta=-3.0, window=SECOND, margin=1, hold=10 * SECOND, pair=False, latency=50 * US):
    text = engine(leader, follower, "--windows-ms", str(window // 10**6), "--margins", str(margin), "--holds-s", str(hold // SECOND),
                  "--latencies-us", str(latency // US), "--fills", "1", beta=beta)
    form = "pair" if pair else "single"
    fills = [rule.Fill(*map(int, c[8:12])) for c in (line.split(",") for line in text.splitlines()) if c[0] == "F" and c[6] == form]
    account = next(x for (_, s, _), x in parse(text, [Pair("AAA", "BBB", beta)]).trading.items() if s.form == form)
    return fills, account


def moving_market(seed, end, events=1500, delay=2_000_000):
    """The follower copies the leader late and imperfectly; sizes are small, so orders fill in part."""
    rnd = random.Random(seed)
    times = sorted(rnd.sample(range(BEFORE, 599 * MINUTE, 1000), 300)) + sorted(rnd.sample(range(599 * MINUTE, end, 1000), events))
    level, target, leader, follower = 50.0, [], [], []
    for ts in times:
        level += rnd.choice((-1, 1)) * rnd.choice((0.0, 0.01, 0.05, 0.30))
        leader.append(quote(ts, level, level + 0.01 * rnd.randint(1, 2), rnd.randint(1, 9) * 100, rnd.randint(1, 9) * 100))
        target.append((ts + rnd.randint(1, 2 * delay), 20 + 0.6 * (level - 50) + rnd.gauss(0, 0.01)))
    for ts, price in sorted(target):
        if not follower or ts > follower[-1].ts:
            gone = rnd.random() < 0.02                     # sometimes one side is empty
            follower.append(quote(ts, 0 if gone else round(price, 2), round(price, 2) + 0.01, rnd.randint(1, 9) * 100, rnd.randint(1, 9) * 100))
    return leader, follower


class ByHand(unittest.TestCase):
    def test_a_lagging_quote_pays_what_arithmetic_says(self):
        # 1,000 shares were displayed at 10.01, although $50,000 would buy 4,997; sold 10 s later at 10.30.
        fills = slow(LEADER, FOLLOWER)
        self.assertEqual([(f.signed_qty, f.price) for f in fills], [(1000, 100_100), (-1000, 103_000)])
        self.assertEqual(fills[0].ts, T0 + 50 * US)
        self.assertEqual(fills[1].ts, T0 + 100 * US + 10 * SECOND)
        self.assertAlmostEqual(rule.net(fills), 1000 * 0.29 - 2000 * 0.0030 - 1000 * (10.30 * 20.60e-6 + 0.000195), 9)

    def test_costs_are_charged_on_both_legs(self):
        # The hedge: 3 x 10.005 / 99.005 x 1,000 = 303.2 leader shares, bought at 99.01, sold at 99.00.
        fills = slow(LEADER, FOLLOWER, pair=True)
        self.assertEqual([(f.leg, f.signed_qty, f.price) for f in fills if f.leg == 0], [(0, 303, 990_100), (0, -303, 990_000)])
        single = rule.net(slow(LEADER, FOLLOWER))
        self.assertAlmostEqual(rule.net(fills), single - 303 * 0.01 - 606 * 0.0030 - 303 * (99.00 * 20.60e-6 + 0.000195), 9)

    def test_latency_removes_it(self):
        self.assertEqual(slow(LEADER, FOLLOWER, latency=1000 * US), [])
        self.assertTrue(slow(LEADER, FOLLOWER, latency=299 * US))
        self.assertEqual(slow(LEADER, FOLLOWER, latency=300 * US), [])  # both arrive together: the quote is gone

    def test_a_move_smaller_than_the_cost_is_left_alone(self):
        # 0.05% x 3 of 10.005 = 1.5 cents; the round trip costs 1 + 0.6 + 0.04 cents.
        self.assertEqual(slow([LEADER[0], quote(T0, 99.95, 99.96)], FOLLOWER), [])
        self.assertTrue(slow([LEADER[0], quote(T0, 99.94, 99.95)], FOLLOWER))
        self.assertEqual(slow([LEADER[0], quote(T0, 99.94, 99.95)], FOLLOWER, margin=2), [])

    def test_the_same_displayed_shares_are_taken_once(self):
        # Only 400 are bid. They stay on display after we took them; nothing more until the level shrinks to 100 and grows to 350: 250 new ones.
        thin = [FOLLOWER[0], quote(T0 + 300 * US, 10.30, 10.31, bid_qty=400), quote(T0 + 15 * SECOND, 10.30, 10.31, bid_qty=100),
                quote(T0 + 16 * SECOND, 10.30, 10.31, bid_qty=350)]
        fills = slow(LEADER, thin)
        self.assertEqual([f.signed_qty for f in fills], [1000, -400, -250, -350])
        self.assertEqual(fills[-1].ts, rule.FORCE)       # the rest is closed at the end of the day whatever the size

    def test_an_unfilled_hedge_is_not_closed(self):
        leader = [LEADER[0], quote(T0, 99.00, 99.01, ask_qty=100)]
        self.assertEqual([f.signed_qty for f in slow(leader, FOLLOWER, pair=True) if f.leg == 0], [100, -100])


class Properties(unittest.TestCase):
    def test_the_future_changes_nothing_before_it(self):
        leader, follower = moving_market(1, 610 * MINUTE)
        cut = 605 * MINUTE

        def shifted(touches):
            return [t if t.ts <= cut else t._replace(bid=t.bid + 5000, ask=t.ask + 5000) for t in touches]
        a, b = (slow(x, y, beta=0.0, pair=True, latency=200 * US) for x, y in ((leader, follower), (shifted(leader), shifted(follower))))
        before = [f for f in a if f.ts <= cut]
        self.assertGreater(len(before), 10)
        self.assertEqual(before, [f for f in b if f.ts <= cut])
        self.assertNotEqual(a, b)

    def test_flat_at_the_end_of_the_day(self):
        for seed in range(4):
            fills = slow(*moving_market(seed, 950 * MINUTE), beta=0.0, pair=True, hold=60 * SECOND, latency=50_000 * US)
            self.assertTrue(fills)
            for leg in (0, 1):
                self.assertEqual(sum(f.signed_qty for f in fills if f.leg == leg), 0)
            self.assertLessEqual(max(f.ts for f in fills), rule.FORCE)


@unittest.skipUnless(os.path.exists(BINARY), "etf_quotes is not built")
class TheFastCopy(unittest.TestCase):
    def test_same_trades_as_the_readable_rule(self):
        compared = 0
        for seed in range(6):
            market = moving_market(seed, (606 if seed % 2 else 955) * MINUTE)
            for beta in (0.0, 0.7, -0.7):
                for pair in (False, True):
                    kw = {"beta": beta, "pair": pair, "margin": 1 + seed % 2, "window": (100, 1000, 10_000)[seed % 3] * 10**6,
                          "latency": LATENCIES_US[seed % 4] * US}
                    fills, account = fast(*market, **kw)
                    expected = slow(*market, **kw)
                    self.assertEqual(fills, expected)
                    self.assertAlmostEqual(account.net, rule.net(expected), 4)
                    self.assertAlmostEqual(account.at_mid - account.spread - account.fees, account.net, 9)
                    compared += len(fills)
        self.assertGreater(compared, 1000)

    def test_the_day_by_hand(self):
        self.assertAlmostEqual(fast(LEADER, FOLLOWER)[1].net, rule.net(slow(LEADER, FOLLOWER)), 5)

    def test_reads_nasdaq_messages(self):
        # The follower's day of ByHand as orders: at T0 + 300 us the old ones are deleted and new ones added.
        def message(kind, ts, body):
            m = kind + struct.pack(">HH", 1, 0) + ts.to_bytes(6, "big") + body
            return struct.pack(">H", len(m)) + m

        def add(ts, ref, side, qty, price):
            return message(b"A", ts, struct.pack(">Q", ref) + side + struct.pack(">I", qty) + b"BBB     " + struct.pack(">I", price))
        later = T0 + 300 * US
        itch = message(b"R", BEFORE, b"BBB     P" + b"\0" * 19) + add(BEFORE, 1, b"B", 5000, 100_000) + add(BEFORE, 2, b"S", 1000, 100_100)
        itch += message(b"E", T0 + 250 * US, struct.pack(">QIQ", 1, 700, 1))
        itch += message(b"D", later, struct.pack(">Q", 2)) + add(later, 3, b"S", 5000, 103_100) + add(later, 4, b"B", 5000, 103_000)
        fills, account = fast(LEADER, itch)
        self.assertEqual(fills, slow(LEADER, FOLLOWER))
        r = parse(engine(LEADER, itch, "--ticks", "0.5,1", "--pull-windows-ms", "1000"), [INVERSE])
        self.assertEqual(r.quotes["BBB"].listed, "P")
        self.assertEqual(r.resting[INVERSE, None], Resting(700, 213.5))        # 700 x (10.305 - 10.00)

    def test_prediction_sums_by_hand(self):
        # The leader jumps 1% at T0, the follower 50 ms later. One sample every 10 ms, horizon 100 ms.
        leader = [quote(BEFORE, 99.99, 100.01), quote(T0, 100.99, 101.01)]
        follower = [quote(BEFORE, 99.99, 100.01), quote(T0 + 50 * 10**6, 100.99, 101.01)]
        s = parse(engine(leader, follower, "--horizons-ms", "100"), [INVERSE]).prediction["AAA", "BBB", 100]
        unit = 0.01 ** 2                                 # samples in which each move, or both, are inside the window
        self.assertEqual(s.n, 35 * 60 * 1000)            # 350 minutes x 100 a second
        for got, count in zip((s.yy, s.aa, s.bb, s.ab, s.ay, s.by), (10, 10, 10, 5, 5, 0)):
            self.assertAlmostEqual(got, count * unit, 12)

    def test_pulled_quotes_by_hand(self):
        # The leader falls 1% at T0; the follower's bid of 10.00 trades 100 us and 1 ms later, and its mid ends at 9.905.
        follower = [quote(BEFORE, 10.00, 10.01), quote(T0 + 2_000 * US, 9.90, 9.91)]
        executions = [(T0 + 100 * US, 100_000, 100, "B"), (T0 + 1_000 * US, 100_000, 300, "B"), (T0 + 1_000 * US, 100_100, 50, "S")]
        r = parse(engine(LEADER, follower, "--ticks", "0.5,1", "--pull-windows-ms", "1000", beta=1.0, executions=executions), [Pair("AAA", "BBB", 1.0)]).resting
        everything, pulled = (next(x for (_, p), x in r.items() if (p is None) == none) for none in (True, False))
        self.assertEqual((everything.shares, pulled.shares), (450, 300))   # 100 us is too late to cancel; the offer was not threatened
        self.assertAlmostEqual(pulled.worth, 300 * (9.905 - 10.00), 6)
        self.assertAlmostEqual(everything.worth, 400 * (9.905 - 10.00) - 50 * (9.905 - 10.01), 6)


class Judging(unittest.TestCase):
    def test_t_table(self):
        for p, df, value in ((0.975, 1, 12.706), (0.975, 2, 4.303), (0.975, 7, 2.365), (0.975, 12, 2.179), (0.995, 12, 3.055), (0.95, 5, 2.015)):
            self.assertAlmostEqual(t_quantile(p, df), value, 3)

    def test_interval_and_verdict(self):
        e = weigh([1.0, 2.0, 3.0])
        self.assertAlmostEqual(e.high - e.mean, 4.3027 / 3 ** 0.5, 3)
        self.assertEqual([weigh(x).verdict for x in ([1, 2, 3], [9, 10, 11], [-9, -10, -11])], ["not settled", "supported", "refuted"])

    def test_forecast_recovers_a_known_relation(self):
        rnd = random.Random(5)

        def day():
            s = Sums(0, 0, 0, 0, 0, 0, 0)
            for _ in range(4000):
                a = rnd.gauss(0, 1)
                b = 0.5 * a + rnd.gauss(0, 1)
                y = 0.3 * a - 0.2 * b + rnd.gauss(0, 1)
                s += Sums(1, y * y, a * a, b * b, a * b, a * y, b * y)
            return s
        both, alone = fit(day())
        self.assertAlmostEqual(both.leader, 0.3, delta=0.05)
        self.assertAlmostEqual(both.own, -0.2, delta=0.05)
        self.assertGreater(gain(day(), both, alone), 0.04)

    def test_a_setting_that_hardly_trades_is_not_chosen(self):
        self.assertEqual(best("abc", {"a": [0], "b": [-5], "c": [-2]}.get, lambda c: c != "a"), "c")
        self.assertIsNone(best("a", {"a": [0]}.get, lambda c: False))

    def test_the_choice_never_sees_the_later_days(self):
        def days(later_net):
            out = {}
            for i, d in enumerate(("20190130", "20190327", "20190730", "20200130", "20210713", "20251208")):
                r = DayResults()
                for p in PAIRS:
                    for k, s in enumerate(SETTINGS):
                        for lat in LATENCIES_US:
                            net = float(k == 3) + i if early(d) else later_net * k
                            r.trading[p, s, lat] = DayOfTrading(net, 0, 0, 0, 20, 20, 1, 0)
                    for k, pull in enumerate((None, *PULLS)):
                        r.resting[p, pull] = Resting(100, -float(k == 2) if early(d) else later_net * k)
                out[d] = r
            return out
        for later_net in (-1.0, 1.0):
            cells, totals = research.lagging_quotes(days(later_net))
            self.assertEqual({t.choice for t in cells.values()}, {SETTINGS[3]})
            self.assertEqual(totals[50].daily, (21 * later_net,) * 2)
            self.assertEqual({t.choice for t, *_ in research.pulled_quotes(days(later_net)).values()}, {PULLS[1]})


if __name__ == "__main__":
    unittest.main()
