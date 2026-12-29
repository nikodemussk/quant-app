"""Rules and index arithmetic against answers worked out by hand."""
import datetime as dt
import math
import random
import unittest

from ..domain import power
from ..domain.basket import Company, Offer, is_direct
from ..domain.discount import Streak, extend, list_depth, on_sale, own_depth, persistence, summary
from ..domain.index import chained, compare, geks, since_last, weekly, year_on_year
from ..domain.terms import keep_hours
from ..domain.warning import NO_DATA, NO_SEASON, QUIET, WARNING, judge

DAY = dt.date(2028, 12, 15)


def ago(n, day=DAY):
    return day - dt.timedelta(n)


def usd(**prices):
    return {k: (v, "USD") for k, v in prices.items()}


class Discounts(unittest.TestCase):
    def test_list_price(self):
        self.assertAlmostEqual(list_depth(75, 100), 0.25)
        self.assertEqual(list_depth(100, 90), 0)          # dearer than list is not a negative discount
        self.assertIsNone(list_depth(100, None))
        self.assertIsNone(list_depth(1, 1000))            # nonsense

    def test_own_usual_price(self):
        past = {ago(n): (100.0 if n <= 20 else 80.0, "USD") for n in range(1, 42)}  # 20 days at 100, 21 at 80: the median is 80
        self.assertAlmostEqual(own_depth(60, "USD", past, DAY), 0.25)
        self.assertIsNone(own_depth(60, "EUR", past, DAY))
        self.assertIsNone(own_depth(60, "USD", {ago(n): (80.0, "USD") for n in range(1, 30)}, DAY))  # 29 days are too few

    def test_inflated_list_price_shows_in_the_own_measure(self):
        past = {ago(n): (50.0, "USD") for n in range(1, 91)}
        self.assertAlmostEqual(list_depth(50, 100), 0.5)
        self.assertEqual(own_depth(50, "USD", past, DAY), 0)

    def test_usual_price_ignores_today_the_future_and_older_than_90_days(self):
        past = {ago(n): (100.0, "USD") for n in range(1, 41)}
        other = past | {DAY + dt.timedelta(n): (1.0, "USD") for n in range(0, 90)} | {ago(n): (1.0, "USD") for n in range(91, 200)}
        self.assertEqual(own_depth(90, "USD", past, DAY), own_depth(90, "USD", other, DAY))

    def test_summary(self):
        s = summary([0.0, 0.0, 0.04, 0.10, 0.30, None])
        self.assertEqual((s["known"], s["share"], s["median_depth"], s["mean_depth"]), (5, 0.4, 0.2, 0.088))
        self.assertIsNone(summary([0.1, 0.2, 0.3, 0.4]))  # would give away single prices

    def test_streaks(self):
        s = None
        for n in (10, 9, 8, 4):                            # three missed days do not end a sale
            s = extend(s, True, ago(n))
        self.assertEqual(s, Streak(ago(10), ago(4)))
        self.assertEqual(s.days, 7)
        self.assertEqual(extend(s, True, ago(4)), s)        # the same day again changes nothing
        self.assertEqual(extend(s, True, DAY + dt.timedelta(1)).days, 1)
        self.assertIsNone(extend(s, False, ago(3)))
        self.assertTrue(on_sale([None, 0.05]))
        self.assertEqual(persistence([s, Streak(ago(27), DAY)], 8), {"on_sale": 2, "median_days": 17.5, "share_long": 0.125})

    def test_third_party_sellers(self):
        c = Company("X", (), frozenset({"amazon.com"}))
        self.assertTrue(is_direct(Offer(1, "USD", seller="Amazon.com "), c))
        self.assertTrue(is_direct(Offer(1, "USD"), c))
        self.assertFalse(is_direct(Offer(1, "USD", seller="Cheap Stuff LLC"), c))

    def test_retention_limits(self):
        self.assertEqual(keep_hours("bestbuy"), 72)
        self.assertEqual(keep_hours("bestbuy", 24), 24)
        self.assertEqual(keep_hours("bestbuy", 9000), 72)
        self.assertEqual(keep_hours("bestbuy", 9000, "letter of 5 May"), 9000)


class Index(unittest.TestCase):
    def test_matched_items_only(self):
        # a: +21%, b: unchanged, c and d not on both days, e in another currency
        n, r = compare(usd(a=100, b=50, c=9) | {"e": (1, "EUR")}, usd(a=121, b=50, d=1, e=5), 2)
        self.assertEqual(n, 2)
        self.assertAlmostEqual(r, 1.1)
        self.assertIsNone(compare(usd(a=1), usd(a=1), 2))

    def test_item_leaving_during_a_sale_makes_the_chain_drift_but_not_geks(self):
        points = [usd(a=100, b=100), usd(a=50, b=100), usd(b=100), usd(a=100, b=100)]
        steps = [compare(p, q, 1)[1] for p, q in zip(points, points[1:])]
        self.assertAlmostEqual(chained(steps)[-1], math.sqrt(0.5))  # -29%, although every price is back
        levels = geks(points, 1)
        self.assertAlmostEqual(levels[3], 1.0)
        self.assertAlmostEqual(levels[1], 0.5 ** 0.375)            # bridges: three times sqrt(1/2), once 1

    def test_geks_is_transitive_and_equals_direct_for_a_fixed_basket(self):
        r = random.Random(2)
        points = [{i: (r.uniform(5, 50), "USD") for i in range(6)} for _ in range(5)]
        for t, level in enumerate(geks(points)):
            self.assertAlmostEqual(level, compare(points[0], points[t])[1])
        self.assertIsNone(geks([usd(a=1), usd(b=1)], 1))

    def test_year_on_year_uses_the_same_weekday(self):
        days = {ago(364): usd(a=100, b=100), ago(365): usd(a=1, b=1), DAY: usd(a=81, b=100)}
        n, r = year_on_year(days, DAY, 2)
        self.assertAlmostEqual(r, 0.9)
        self.assertEqual(ago(364).weekday(), DAY.weekday())
        self.assertIsNone(year_on_year(days, ago(364), 2))

    def test_link_to_the_last_day_and_weekly_points(self):
        days = {ago(9): usd(a=1), ago(7): usd(a=3), ago(2): usd(a=10), DAY: usd(a=5), DAY + dt.timedelta(1): usd(a=99)}
        self.assertEqual(since_last(days, DAY, fewest=1), (ago(2), 1, 0.5))
        self.assertIsNone(since_last(days, ago(2), fewest=1))
        self.assertEqual([d for d, _ in weekly(days, DAY, 3)], [ago(7), DAY])


def record(share, mean_depth, **other):
    part = {"known": 20, "share": share, "median_depth": 0.2, "mean_depth": mean_depth}
    return {"listed": 20, "seen": 20, "basket": "b", "list": part, "own": None, "yoy": None} | other


def series(shape, first=600, **other):
    return {ago(n): record(*shape(ago(n)), **other) for n in range(first, -1, -1)}


BASKETS = {"b": ["p%d" % i for i in range(20)]}


def heavy_lately(d):
    return (0.5, 0.12) if d > ago(70) else (0.2, 0.04)


class Warnings(unittest.TestCase):
    def judged(self, records, day=DAY, baskets=None):
        return judge(records, baskets or BASKETS, day).state

    def test_persistent_discounting_is_found(self):
        self.assertEqual(self.judged(series(heavy_lately)), WARNING)
        self.assertEqual(self.judged(series(heavy_lately), ago(60)), QUIET)  # ten days are not persistent

    def test_steady_discounting_is_not_news(self):
        self.assertEqual(self.judged(series(lambda d: (0.8, 0.3))), QUIET)   # always 'on sale': the list price is a fiction

    def test_needs_data_then_a_year(self):
        self.assertEqual(self.judged(series(heavy_lately, 30)), NO_DATA)
        self.assertEqual(self.judged(series(heavy_lately, 300)), NO_SEASON)
        self.assertEqual(self.judged(series(heavy_lately, 418)), WARNING)
        self.assertEqual(self.judged({d: r for d, r in series(heavy_lately).items() if d <= ago(20)}), NO_DATA)  # collecting has stopped

    def test_black_friday_raises_nothing(self):
        fridays = [dt.date(2027, 11, 26), dt.date(2028, 11, 24)]
        event = lambda d: (0.9, 0.4) if any(-4 <= (d - f).days <= 3 for f in fridays) else (0.2, 0.04)
        first_event = lambda d: (0.9, 0.4) if -4 <= (d - fridays[1]).days <= 3 else (0.2, 0.04)
        for shape in (event, first_event):
            records = series(shape, 700)
            for n in range(60):
                self.assertEqual(self.judged(records, ago(n)), QUIET, n)

    def test_christmas_every_year_raises_nothing(self):
        season = lambda d: (0.6, 0.2) if d.month in (11, 12) else (0.2, 0.04)
        self.assertEqual(self.judged(series(season, 700)), QUIET)

    def test_changed_or_thin_baskets_are_not_compared(self):
        old = {d: r | {"basket": "old"} if d < ago(200) else r for d, r in series(heavy_lately).items()}
        self.assertEqual(self.judged(old, baskets=BASKETS | {"old": BASKETS["b"][:13]}), NO_SEASON)
        self.assertEqual(self.judged(old, baskets=BASKETS | {"old": BASKETS["b"][:14]}), WARNING)
        self.assertEqual(self.judged(series(heavy_lately, seen=9, listed=9)), NO_DATA)
        self.assertEqual(self.judged(series(heavy_lately, seen=13)), NO_DATA)

    def test_risen_list_prices_are_not_a_discount(self):
        self.assertEqual(self.judged(series(heavy_lately, yoy={"matched": 20, "ratio": 1.02})), QUIET)
        self.assertEqual(self.judged(series(heavy_lately, yoy={"matched": 20, "ratio": 0.93})), WARNING)

    def test_own_measure_serves_when_no_list_price_is_shown(self):
        records = {d: r | {"own": r["list"], "list": None} for d, r in series(heavy_lately).items()}
        self.assertEqual(judge(records, BASKETS, DAY).measure, "own")
        self.assertEqual(self.judged(records), WARNING)

    def test_the_future_changes_nothing(self):
        records = series(heavy_lately)
        future = {DAY + dt.timedelta(n): record(0.0, 0.0, basket="z") for n in range(1, 60)}
        self.assertEqual(judge(records, BASKETS, DAY), judge(records | future, BASKETS | {"z": []}, DAY))


class Plan(unittest.TestCase):
    def test_t_table(self):
        for df, limit in ((2, 4.303), (7, 2.365), (30, 2.042)):
            self.assertAlmostEqual(power.t_limit(df), limit, 3)

    def test_textbook_sample_size(self):
        # One-sample t test, effect 0.5 sd, two-sided 5%, 80% power: 34 observations. A huge panel leaves only the spread between quarters.
        a = power.Assumptions(0.05, 0.10, 0.0)
        self.assertEqual(power.quarters_needed(10**9, a), 34)

    def test_table_in_the_plan(self):
        for link, needed in ((0.10, 44), (0.15, 21), (0.20, 13)):
            self.assertEqual(power.quarters_needed(40, power.Assumptions(link)), needed)
        self.assertIsNone(power.quarters_needed(10, power.Assumptions(0.05)))
        self.assertGreater(power.power(24, 40, power.Assumptions(0.15)), 0.85)

    def test_verdict(self):
        quarters = [0.1, 0.2, 0.1, 0.2, 0.1, 0.2, 0.1, 0.2]  # mean .15, sd .05345, error .01890, times 2.365 times sqrt(1.5)
        centre, low, _, words = power.verdict(quarters)
        self.assertAlmostEqual(centre - low, 0.05473, 4)
        self.assertEqual(words, "supported")
        self.assertEqual(power.verdict([-x for x in quarters])[3], "refuted")
        self.assertEqual(power.verdict([0.1, -0.1, 0.2, -0.2])[3], "not settled")



class Permission(unittest.TestCase):
    def test_shops_whose_terms_may_forbid_this_need_a_written_yes(self):
        from shopwatch.domain.terms import SOURCES
        self.assertEqual({"ebay", "amazon"}, {name for name, terms in SOURCES.items() if terms.needs_approval})


if __name__ == "__main__":
    unittest.main()
