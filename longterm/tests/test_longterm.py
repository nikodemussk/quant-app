"""Run: python3 -m unittest longterm.tests.test_longterm"""
import datetime as dt
import random
import unittest

from ..adapters.eia import parse_daily
from ..adapters.noaa import parse_inventory, parse_station
from ..application import research
from ..domain.evidence import weigh
from ..domain.futures import expiry_days, holding_returns
from ..domain.geography import DemandCentre, Location, Station, nearest_station
from ..domain.position import RiskPolicy, daily_results
from ..domain.rules import AlwaysLong, WeatherRule
from ..domain.weather import WeatherView, degree_days, national_demand, surprises

DAY = dt.timedelta(1)


def weekdays(start, count):
    out, d = [], start
    while len(out) < count:
        if d.weekday() < 5:
            out.append(d)
        d += DAY
    return out


class Geography(unittest.TestCase):
    def test_distance_new_york_to_los_angeles(self):
        self.assertAlmostEqual(Location(40.71, -74.01).distance_km(Location(34.05, -118.24)), 3936, delta=10)

    def test_nearest_station_needs_the_years_and_the_range(self):
        centre = DemandCentre("x", Location(40, -75), 1)
        short, far, good = Station("a", Location(40, -75), 1990, 2024), Station("b", Location(45, -75), 1900, 2024), Station("c", Location(40.2, -75), 1900, 2024)
        self.assertEqual(nearest_station(centre, [short, far, good], 1986, 2024), good)
        self.assertIsNone(nearest_station(centre, [short, far], 1986, 2024))


class Weather(unittest.TestCase):
    def test_degree_days_count_cold_and_heat(self):
        self.assertEqual((degree_days(40, 20), degree_days(95, 75), degree_days(70, 60)), (35, 20, 0))

    def test_national_demand_skips_days_with_too_few_people(self):
        a, b = dt.date(2000, 1, 1), dt.date(2000, 1, 2)
        self.assertEqual(national_demand({"big": {a: 10.0}, "small": {a: 20.0, b: 20.0}}, {"big": 3, "small": 1}), {a: 12.5})

    def test_surprise_ignores_everything_later(self):
        rnd = random.Random(1)
        days = [dt.date(1990, 1, 1) + i * DAY for i in range(12 * 365)]
        demand = {d: rnd.random() for d in days}
        cut = dt.date(2001, 3, 1)
        changed = {d: v if d <= cut else 99.0 for d, v in demand.items()}
        self.assertEqual({d: v for d, v in surprises(demand).items() if d <= cut}, {d: v for d, v in surprises(changed).items() if d <= cut})

    def test_score_waits_for_publication(self):
        days = [dt.date(2000, 1, 1) + i * DAY for i in range(1500)]
        quiet = {d: (-1.0) ** (i // 7) for i, d in enumerate(days)}
        shock = dict(quiet)
        shock[days[1400]] = 1e6
        self.assertEqual(WeatherView(quiet).score(days[1401], 7), WeatherView(shock).score(days[1401], 7))
        self.assertGreater(WeatherView(shock).score(days[1402], 7), 100)


class Futures(unittest.TestCase):
    def test_expiry_is_the_third_last_trading_day(self):
        self.assertIn(dt.date(2024, 1, 29), expiry_days(weekdays(dt.date(2024, 1, 1), 60)))

    def test_a_roll_is_not_a_return(self):
        days = weekdays(dt.date(2024, 1, 1), 40)
        # each contract keeps its price; later ones cost more. After an expiry every position names the next contract.
        expiry = dt.date(2024, 1, 29)
        held = {d: 3.0 if d > expiry else 2.0 for d in days}
        following = {d: 4.0 if d > expiry else 3.0 for d in days}
        returns, rolls = holding_returns(held, following)
        self.assertEqual(set(returns.values()), {0.0})
        self.assertEqual(rolls, {dt.date(2024, 1, 30)})


class Positions(unittest.TestCase):
    def test_trade_happens_after_the_decision_and_costs_money(self):
        days = weekdays(dt.date(2024, 1, 1), 80)
        returns = {d: 0.01 * (-1) ** i for i, d in enumerate(days)}
        policy = RiskPolicy(volatility_days=10)
        results = daily_results(AlwaysLong(), None, returns, set(), policy)
        decided = next(d for i, d in enumerate(days) if i >= 9 and d.weekday() == policy.decision_weekday)
        traded, earning = days[days.index(decided) + 1], days[days.index(decided) + 2]
        size = 0.10 / (0.01 * 252 ** 0.5)
        self.assertEqual(results[decided], 0)
        self.assertAlmostEqual(results[traded], -size * policy.cost_per_side)
        self.assertAlmostEqual(results[earning], size * returns[earning])

    def test_the_future_changes_no_earlier_result(self):
        rnd = random.Random(2)
        days = weekdays(dt.date(2020, 1, 1), 400)
        returns = {d: rnd.gauss(0, 0.02) for d in days}
        weather = WeatherView({dt.date(2016, 1, 1) + i * DAY: rnd.gauss(0, 5) for i in range(2100)})
        changed = {d: r if d <= days[300] else 0.5 for d, r in returns.items()}
        run = lambda r: daily_results(WeatherRule(14, 1), weather, r, set(), RiskPolicy())
        a, b = run(returns), run(changed)
        self.assertEqual([a[d] for d in days[:301]], [b[d] for d in days[:301]])
        self.assertTrue(any(a.values()))


class Judging(unittest.TestCase):
    def test_interval_covers_the_truth_about_as_often_as_it_says(self):
        rnd = random.Random(3)
        hits = sum((e := weigh([rnd.gauss(0.001, 0.01) for _ in range(500)])).low <= 0.252 <= e.high for _ in range(200))
        self.assertGreaterEqual(hits, 176)

    def test_a_planted_effect_is_found_and_its_sign_too(self):
        rnd = random.Random(4)
        surprise = {dt.date(1986, 1, 1) + i * DAY: rnd.gauss(0, 5) for i in range(39 * 365)}
        view = WeatherView(surprise)
        returns = {d: rnd.gauss(0, 0.01) + 0.004 * max(-1, min(1, view.score(d - 7 * DAY, 14) or 0)) for d in weekdays(dt.date(1996, 1, 1), 7300)}
        market = research.Market(view, returns, set())
        rule, _ = research.choose(market)
        self.assertEqual(rule.direction, 1)
        self.assertEqual(research.test_rule(market, rule, research.TEST).verdict, "supported")


class Adapters(unittest.TestCase):
    def test_inventory(self):
        rows = ["USW00094728  40.7789  -73.9692 TMAX 1869 2026", "USW00094728  40.7789  -73.9692 TMIN 1870 2026", "CA000000001  40.7789  -73.9692 TMAX 1869 2026"]
        self.assertEqual(parse_inventory(rows), [Station("USW00094728", Location(40.7789, -73.9692), 1870, 2026)])

    def test_station_drops_flagged_values(self):
        rows = ["ID,DATE,ELEMENT,DATA_VALUE,M_FLAG,Q_FLAG,S_FLAG,OBS_TIME", "U,20200101,TMAX,100,,,W,", "U,20200101,TMIN,0,,,W,", "U,20200102,TMAX,999,,X,W,", "U,20200102,TMIN,0,,,W,"]
        self.assertEqual(parse_station(rows), {dt.date(2020, 1, 1): degree_days(50, 32)})

    def test_eia_page(self):
        page = "<tr><td class='B6'>&nbsp;&nbsp;1994 Jan-10 to Jan-14</td><td></td><td>2.194</td><td>2.268</td><td>.95</td><td>&nbsp;</td></tr><tr><td>x</td></tr>"
        self.assertEqual(parse_daily(page), {dt.date(1994, 1, 11): 2.194, dt.date(1994, 1, 12): 2.268, dt.date(1994, 1, 13): 0.95})


if __name__ == "__main__":
    unittest.main()
