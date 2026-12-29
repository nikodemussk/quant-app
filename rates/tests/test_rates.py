"""Run: python3 -m unittest rates.tests.test_rates"""
import datetime as dt
import math
import random
import unittest

from ..adapters.fed import parse_curves, parse_series
from ..application import research
from ..domain.curve import Curve, par_dv01, par_yield, value
from ..domain.evidence import best_of_worthless, correlation, weigh
from ..domain.market import TENORS, Day, build_days, excess_return
from ..domain.position import CONTRACTS, Policy, daily_results
from ..domain.rules import ALWAYS_LONG, CANDIDATES, STEEPENER, Butterfly, Carry, CurveCarry, Fixed, Trend, legs


def flat(rate):
    """A level curve at a continuously compounded rate."""
    return Curve(rate, 0.0, 0.0, 0.0, 1.0, 1.0)


def weekdays(start, count):
    out, d = [], start
    while len(out) < count:
        if d.weekday() < 5:
            out.append(d)
        d += dt.timedelta(1)
    return out


def random_days(count, seed, start=dt.date(2001, 1, 1)):
    """Days with a wandering curve, without the cost of pricing bonds."""
    rnd, level, out = random.Random(seed), [400.0, 450.0, 500.0, 550.0], []
    for date in weekdays(start, count):
        moves = [rnd.gauss(0, 5) for _ in TENORS]
        level = [y - m for y, m in zip(level, moves)]
        out.append(Day(date, tuple(moves), tuple(level), tuple(rnd.gauss(1, 5) for _ in TENORS), (0.0002, 0.0004, 0.0008, 0.0015)))
    return out


class Bonds(unittest.TestCase):
    def test_par_yield_of_a_level_curve_is_its_rate_compounded_half_yearly(self):
        for years in TENORS:
            self.assertAlmostEqual(par_yield(flat(0.05), years), 2 * (math.exp(0.025) - 1), places=12)

    def test_a_par_bond_costs_one(self):
        curve = Curve(0.05, -0.02, 0.01, 0.015, 1.5, 9.0)
        for years in TENORS:
            self.assertAlmostEqual(value(curve, par_yield(curve, years), years, 0), 1, places=12)

    def test_svensson_zero_yield_against_the_forward_rate_it_integrates(self):
        c = Curve(0.05, -0.02, 0.01, 0.015, 1.5, 9.0)
        forward = lambda t: (c.beta0 + c.beta1 * math.exp(-t / 1.5) + c.beta2 * t / 1.5 * math.exp(-t / 1.5) + c.beta3 * t / 9 * math.exp(-t / 9))
        n = 20000
        self.assertAlmostEqual(c.zero(10), sum(forward((i + 0.5) * 10 / n) for i in range(n)) / n, places=9)

    def test_known_price_and_dv01(self):
        # textbook: a 5% ten-year at a 6% yield costs 92.5613; a 6% ten-year at par has modified duration 7.4387
        self.assertAlmostEqual(value(flat(2 * math.log(1.03)), 0.05, 10, 0), 0.925613, places=6)
        self.assertAlmostEqual(par_dv01(0.06, 10), 7.4387e-4, places=8)
        self.assertAlmostEqual(par_dv01(0.0, 10), 10e-4)

    def test_dv01_is_the_loss_from_one_basis_point(self):
        up = lambda y: flat(2 * math.log(1 + y / 2))
        for years in TENORS:
            change = value(up(0.0401), 0.04, years, 0) - value(up(0.0399), 0.04, years, 0)
            self.assertAlmostEqual(-change / 2 / par_dv01(0.04, years), 1, places=5)

    def test_on_a_still_level_curve_a_bond_earns_the_rate_and_no_more_than_its_financing(self):
        rate = 0.05
        days = 91
        growth = math.exp(rate * days / 365.25) - 1
        for years in TENORS:
            self.assertAlmostEqual(excess_return(flat(rate), flat(rate), years, days, 0), growth, places=12)
            self.assertAlmostEqual(excess_return(flat(rate), flat(rate), years, days, growth * 360 / days), 0, places=12)

    def test_a_steep_still_curve_pays_for_rolling_down(self):
        steep = Curve(0.06, -0.03, 0.0, 0.0, 5.0, 1.0)
        rolled = excess_return(steep, steep, 5, 30, 0)
        self.assertGreater(rolled, par_yield(steep, 5) * 30 / 365.25)  # more than the coupon alone

    def test_the_second_formula_agrees(self):
        y0, y1 = 0.04, 0.045
        curve = lambda y: flat(2 * math.log(1 + y / 2))
        self.assertAlmostEqual(research.annuity_price(y0, y1, 10, 0.1), value(curve(y1), y0, 10, 0.1), places=12)


class Views(unittest.TestCase):
    def test_curve_trades_carry_no_level_risk(self):
        days = random_days(300, 1)
        for rule in (CurveCarry(2, 10), CurveCarry(5, 30), Butterfly(2, 5, 10), Butterfly(5, 10, 30), STEEPENER):
            position = Policy().size(rule.view(days), days)
            self.assertGreater(sum(map(abs, position)), 0)
            self.assertAlmostEqual(sum(position), 0, places=15)

    def test_curve_carry_holds_the_better_paid_tenor(self):
        day = lambda *carry: [Day(dt.date(2020, 1, 1), (0,) * 4, (0,) * 4, carry, (1,) * 4)]
        self.assertEqual(CurveCarry(2, 10).view(day(5, 0, 3, 0)).direction, legs(y2=1, y10=-1))
        self.assertEqual(CurveCarry(2, 10).view(day(2, 0, 3, 0)).direction, legs(y2=-1, y10=1))
        self.assertEqual(Carry().view(day(5, -1, 3, 0)).direction, (0.25, -0.25, 0.25, 0))

    def test_butterfly_buys_a_cheap_middle(self):
        days = random_days(252, 2)
        last = days[-1]
        days[-1] = Day(last.date, last.returns, (0, 1000, 0, 0), last.carry, last.dv01)
        view = Butterfly(2, 5, 10).view(days)
        self.assertEqual((view.direction, view.conviction), ((-0.5, 1, -0.5, 0), 1))

    def test_trend_follows_each_tenor(self):
        days = [Day(d, (1, -1, 2, 0), (0,) * 4, (0,) * 4, (1,) * 4) for d in weekdays(dt.date(2020, 1, 1), 63)]
        self.assertEqual(Trend(63).view(days).direction, (0.25, -0.25, 0.25, 0))
        self.assertIsNone(Trend(63).view(days[1:]))

    def test_there_are_the_eight_rules_of_the_plan(self):
        self.assertEqual(len({r.name for r in CANDIDATES}), 8)


class Positions(unittest.TestCase):
    def test_size_reaches_the_target_or_the_cap(self):
        days = [Day(d, (5 * (-1) ** i,) * 4, (0,) * 4, (0,) * 4, (1,) * 4) for i, d in enumerate(weekdays(dt.date(2020, 1, 1), 60))]
        size = lambda policy: sum(policy.size(ALWAYS_LONG.view(days), days))
        self.assertAlmostEqual(size(Policy()), 0.10 / (5 * 252 ** 0.5))
        self.assertAlmostEqual(size(Policy(max_dv01=0.0001)), 0.0001)

    def test_trades_two_closes_after_the_decision_and_earns_from_the_third(self):
        days = random_days(90, 3)
        rule, policy = Fixed("ten", legs(y10=1)), Policy()
        results = list(daily_results(rule, days, policy).values())
        i = next(i for i, d in enumerate(days) if i >= 59 and d.date.weekday() == 2)
        size = policy.size(rule.view(days[:i + 1]), days[:i + 1])[2]
        self.assertGreater(size, 0)
        self.assertEqual([results[i].net, results[i + 1].net], [0, 0])
        self.assertAlmostEqual(results[i + 2].net, -size * CONTRACTS[2].cost)
        self.assertAlmostEqual(results[i + 3].net, size * days[i + 3].returns[2])

    def test_every_change_and_every_roll_is_charged(self):
        days, policy = random_days(500, 4), Policy()
        results = daily_results(Trend(63), days, policy)
        dates = [d.date for d in days]
        rolls = 0
        for i, date in enumerate(dates[:-1]):
            now, following = results[date].position, results[dates[i + 1]].position
            due = sum(abs(b - a) * c.cost for a, b, c in zip(now, following, CONTRACTS))
            if i and date.month in (3, 6, 9, 12) and dates[i - 1].month != date.month:
                due += 2 * sum(abs(a) * c.cost for a, c in zip(now, CONTRACTS))
                rolls += 1
            self.assertAlmostEqual(results[date].costs, due, places=15)
        self.assertGreaterEqual(rolls, 6)
        self.assertGreater(sum(r.costs for r in results.values()), 0)

    def test_doubled_costs_are_twice_the_costs_and_change_no_position(self):
        days = random_days(300, 5)
        once, twice = (daily_results(Carry(), days, Policy(cost_multiple=m)) for m in (1, 2))
        for a, b in zip(once.values(), twice.values()):
            self.assertAlmostEqual(2 * a.costs, b.costs, places=15)
            self.assertEqual(a.position, b.position)

    def test_worse_financing_is_charged_on_the_notional_of_long_and_short(self):
        days = random_days(100, 6)
        base, worse = (list(daily_results(STEEPENER, days, Policy(financing_spread=s)).values()) for s in (0, 0.001))
        x = base[-1].position
        gap = (days[-1].date - days[-2].date).days
        self.assertAlmostEqual(base[-1].net - worse[-1].net, (abs(x[0]) / 0.0002 + abs(x[2]) / 0.0008) * 0.001 * gap / 365)

    def test_the_future_changes_no_earlier_position_or_result(self):
        days, cut = random_days(600, 7), 450
        changed = days[:cut] + [Day(d.date, (40.0, -40.0, 40.0, -40.0), (0, 900, 0, 900), (-9, 9, -9, 9), d.dv01) for d in days[cut:]]
        for rule in CANDIDATES + (ALWAYS_LONG, STEEPENER):
            a, b = (list(daily_results(rule, x).values()) for x in (days, changed))
            self.assertEqual(a[:cut], b[:cut], rule.name)
            # Decisions made on earlier curves still trade as before, for as long as the delay lasts.
            self.assertEqual([r.position for r in a[:cut + 2]], [r.position for r in b[:cut + 2]], rule.name)
            self.assertTrue(any(r.net for r in a[:cut]), rule.name)

    def test_curves_of_the_future_change_no_earlier_day(self):
        dates = weekdays(dt.date(2020, 1, 1), 6)
        funds = {d: 0.01 for d in dates}
        curves = {d: flat(0.03 + 0.001 * i) for i, d in enumerate(dates)}
        changed = {**curves, dates[-1]: flat(0.09)}
        self.assertEqual(build_days(curves, funds)[:-1], build_days(changed, funds)[:-1])

    def test_a_rise_of_ten_basis_points_costs_about_ten_per_unit_of_dv01(self):
        a, b = dt.date(2020, 1, 1), dt.date(2020, 1, 2)
        day = build_days({a: flat(0.04), b: flat(0.041)}, {a: 0.04, b: 0.04})[1]
        for r in day.returns:
            self.assertAlmostEqual(r, -10, delta=0.3)


class Judging(unittest.TestCase):
    def test_interval_covers_the_truth_about_as_often_as_it_says(self):
        rnd = random.Random(3)
        hits = sum((e := weigh([rnd.gauss(0.001, 0.01) for _ in range(500)])).low <= 0.252 <= e.high for _ in range(200))
        self.assertTrue(176 <= hits <= 199, hits)

    def test_more_tries_widen_the_interval(self):
        results = [random.Random(4).gauss(0, 1) for _ in range(100)] + [0.5]
        one, eight = weigh(results), weigh(results, tries=8)
        self.assertAlmostEqual((eight.high - eight.low) / (one.high - one.low), 2.7344 / 1.9600, places=3)

    def test_best_of_worthless_rules(self):
        # expected largest of 8 standard normal draws: 1.4236
        self.assertAlmostEqual(best_of_worthless(8, 252), 1.4236, places=3)

    def test_correlation(self):
        self.assertAlmostEqual(correlation([1, 2, 3], [2, 4, 6]), 1)
        self.assertAlmostEqual(correlation([1, 2, 3], [3, 2, 1]), -1)

    def test_a_planted_trend_is_found(self):
        rnd, out = random.Random(8), []
        for i, d in enumerate(random_days(6000, 9, dt.date(1986, 1, 1))):
            drift = 1.5 if (i // 1000) % 2 else -1.5
            out.append(Day(d.date, tuple(drift + rnd.gauss(0, 4) for _ in TENORS), d.yields, d.carry, d.dv01))
        chosen, results = research.choose(out)
        self.assertIsInstance(chosen, Trend)
        self.assertEqual(weigh(research.net(results[chosen])).verdict, "supported")


class Adapters(unittest.TestCase):
    def test_curve_file(self):
        head = "a note\n\nDate,BETA0,BETA1,BETA2,BETA3,SVENY30,TAU1,TAU2\n"
        rows = "1961-06-14,3.9,-1.2,-1.9,0,NA,0.3,-999.99\n2020-01-02,5,-2,1,1.5,4.9,1.5,9\n"
        self.assertEqual(parse_curves((head + rows).splitlines(keepends=True)), {dt.date(2020, 1, 2): Curve(0.05, -0.02, 0.01, 0.015, 1.5, 9.0)})

    def test_series_skips_missing_days(self):
        self.assertEqual(parse_series(["observation_date,DGS2", "2020-01-01,", "2020-01-02,1.5"]), {dt.date(2020, 1, 2): 0.015})


if __name__ == "__main__":
    unittest.main()
