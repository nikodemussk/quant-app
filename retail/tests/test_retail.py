"""Run: python3 -m unittest retail.tests.test_retail"""
import datetime as dt
import math
import random
import unittest

from ..adapters.sec import _fact, _trim_profile
from ..adapters.tables import parse_index, parse_returns
from ..application import panel, study, universe, watch
from ..domain import filings as f
from ..domain import prices as p
from ..domain import trading
from ..domain.companies import Company, group_of, joined
from ..domain.evidence import average, beyond, slope, t_quantile, thirds

D = dt.date
TAGS = f.Tags(sales=("Revenues",), cost=("CostOfRevenue",), stock=("InventoryNet",))


class Shop:
    """Writes the reports of an invented company. Quarters end on the last day of March, June, September and December."""
    ENDS = ((3, 31), (6, 30), (9, 30), (12, 31))

    def __init__(self, sales, margin, stock, first_year=2010):
        """Each argument is a function of the number of quarters since the start."""
        self.sales, self.margin, self.stock, self.first_year = sales, margin, stock, first_year

    def facts(self, years):
        rows = {t: [] for t in ("Revenues", "CostOfRevenue", "InventoryNet", "OperatingIncomeLoss", "EntityPublicFloat")}
        for n in range(4, 4 * years):
            year, quarter = self.first_year + n // 4, n % 4
            filed = D(year, *self.ENDS[quarter]) + dt.timedelta(40)
            form, report = ("10-K" if quarter == 3 else "10-Q"), f"r{n}"
            for back in (0, 4):
                m = n - back
                end = D(self.first_year + m // 4, *self.ENDS[quarter])
                self._add(rows, "InventoryNet", None, end, self.stock(m), report, form, filed)
                spans = [quarter + 1] if quarter in (2, 3) else []
                for length in ([1] if quarter < 3 else []) + spans:
                    covered = range(m - length + 1, m + 1)
                    start = D(end.year, 3 * (quarter - length + 1) + 1, 1)
                    sales = sum(self.sales(k) for k in covered)
                    cost = sum(self.sales(k) * (1 - self.margin(k)) for k in covered)
                    self._add(rows, "Revenues", start, end, sales, report, form, filed)
                    self._add(rows, "CostOfRevenue", start, end, cost, report, form, filed)
                    self._add(rows, "OperatingIncomeLoss", start, end, sales - cost - 10 * length, report, form, filed)
            if quarter == 3:
                self._add(rows, "EntityPublicFloat", None, D(year, 6, 30), 1000.0 + n, report, form, filed)
        return rows

    @staticmethod
    def _add(rows, tag, start, end, value, report, form, filed):
        rows[tag].append(f.Fact(start, end, value, report, form, filed))


class Archive:
    def __init__(self, facts, filings=None):
        self._facts, self._filings = facts, filings or {}

    def facts(self, cik):
        return self._facts[cik]

    def profile(self, cik):
        return {"name": f"Shop {cik}", "sic": "5651", "filings": self._filings.get(cik, [])}


class Statistics(unittest.TestCase):
    def test_students_t_from_the_printed_tables(self):
        for freedom, value in ((1, 12.706), (3, 3.182), (10, 2.228), (60, 2.000)):
            self.assertAlmostEqual(t_quantile(0.975, freedom), value, places=3)

    def test_slope_by_hand(self):
        s = slope([(1, 0, 1), (2, 1, 3), (3, 2, 5), (4, 3, 7)], 0)
        self.assertAlmostEqual(s.value, 2)
        self.assertAlmostEqual(s.error, 0)

    def test_clustered_error_by_hand(self):
        # x = -1, 0, 1 with y = 0, 1, -1... slope -0.5; residuals 0.5-1=-0.5, 1, -0.5; scores 0.5, 0, -0.5; spread 2; small-sample factor 3/2
        s = slope([(1, -1, 0), (2, 0, 1), (3, 1, -1)], 0)
        self.assertAlmostEqual(s.value, -0.5)
        self.assertAlmostEqual(s.error, math.sqrt(0.5 / 4 * 3 / 2))

    def test_copying_every_case_within_its_period_adds_no_certainty(self):
        rnd = random.Random(1)
        rows = [(t, rnd.gauss(0, 1), rnd.gauss(0, 1)) for t in range(50)]
        self.assertAlmostEqual(slope(rows, 0).error, slope(rows * 10, 0).error, places=12)

    def test_interval_covers_a_known_slope_when_shocks_are_shared_and_last(self):
        hits = 0
        for seed in range(150):
            rnd, rows, shock, tide = random.Random(seed), [], 0.0, 0.0
            for t in range(80):
                shock, tide = 0.5 * shock + rnd.gauss(0, 1), 0.5 * tide + rnd.gauss(0, 1)
                for _ in range(5):
                    x = tide + rnd.gauss(0, 1)
                    rows.append((t, x, 0.3 * x + shock + rnd.gauss(0, 1)))
            s = slope(rows, 6)
            hits += s.low < 0.3 < s.high
        self.assertGreater(hits / 150, 0.85)

    def test_beyond_gives_the_slope_of_a_regression_on_both(self):
        rnd, rows = random.Random(4), []
        for t in range(300):
            z = rnd.gauss(0, 1)
            x = 0.7 * z + rnd.gauss(0, 1)
            rows.append((t, x, 2 * x - 3 * z, z))
        self.assertAlmostEqual(slope(beyond(rows), 0).value, 2)

    def test_average_and_thirds(self):
        self.assertAlmostEqual(average([(1, 1.0), (2, 3.0)], 0).value, 2)
        self.assertEqual(thirds([(0, 3, "c"), (0, 1, "a"), (0, 2, "b"), (0, None, "x")]), [["a"], ["b"], ["c"]])


class Filings(unittest.TestCase):
    def setUp(self):
        self.shop = Shop(lambda n: 100.0 + n, lambda n: 0.4 - 0.001 * n, lambda n: 50.0 * 1.05 ** n)
        self.quarters = f.quarters(self.shop.facts(4), TAGS)

    def test_every_quarter_is_found_and_the_last_one_is_the_year_less_nine_months(self):
        self.assertEqual(len(self.quarters), 12)
        q = self.quarters[3]
        self.assertEqual(q.end, D(2011, 12, 31))
        self.assertAlmostEqual(q.now.sales, 107.0)
        self.assertAlmostEqual(q.now.margin, 0.4 - 0.007)
        self.assertAlmostEqual(q.margin_change, -0.004)
        self.assertAlmostEqual(q.stock / q.stock_before, 1.05 ** 4)

    def test_income_change_by_hand(self):
        q = self.quarters[0]  # quarter 4 against quarter 0: sales 104 at 39.6% less 10, against 100 at 40% less 10
        self.assertAlmostEqual(q.income_change, (104 * 0.396 - 40) / 100)

    def test_later_reports_never_change_an_earlier_quarter(self):
        short, long = self.shop.facts(3), self.shop.facts(6)
        for tag in long:
            for x in long[tag]:
                if x.filed > D(2013, 3, 1):
                    long[tag][long[tag].index(x)] = f.Fact(x.start, x.end, x.value * 7, x.report, x.form, x.filed)
        self.assertEqual(f.quarters(short, TAGS), f.quarters(long, TAGS)[:8])

    def test_a_restated_comparison_is_used_as_printed(self):
        facts = self.shop.facts(3)
        # the first report of 2012 restates the first quarter of 2011: cost 10 higher
        facts["CostOfRevenue"] = [f.Fact(x.start, x.end, x.value + 10, x.report, x.form, x.filed) if x.report == "r8" and x.end.year == 2011 else x
                                  for x in facts["CostOfRevenue"]]
        before, after = f.quarters(facts, TAGS)[0], f.quarters(facts, TAGS)[4]
        self.assertAlmostEqual(before.now.margin, 0.396)
        self.assertAlmostEqual(after.before.margin, (104 * 0.396 - 10) / 104)

    def test_only_filed_quarters_are_known(self):
        q = self.quarters[1]  # ends 30 June 2011, filed 9 August
        self.assertEqual(f.latest_known(self.quarters, D(2011, 8, 8)).end, D(2011, 3, 31))
        self.assertEqual(f.latest_known(self.quarters, D(2011, 8, 9)), q)
        self.assertIsNone(f.latest_known(self.quarters, D(2015, 1, 1)))

    def test_a_wrong_date_of_the_market_value_is_replaced(self):
        facts = self.shop.facts(3)
        self.assertEqual(f.floats(facts, TAGS)[0].day, D(2011, 6, 30))
        facts["EntityPublicFloat"] = [f.Fact(None, x.filed, x.value, x.report, x.form, x.filed) for x in facts["EntityPublicFloat"]]
        self.assertEqual(f.floats(facts, TAGS)[0].day, D(2011, 12, 31) - dt.timedelta(182))

    def test_bad_rows_are_dropped(self):
        self.assertIsNone(_fact(["2020-01-01", "nonsense", 1, "a", "10-Q", "2020-05-01"]))
        self.assertIsNone(_fact([1, 2]))


class Panel(unittest.TestCase):
    def rows(self, shop, years=8):
        return panel.load(Archive({1: shop.facts(years)}), [Company(1, "Shop", 5651, "apparel", 2011)], TAGS)

    def test_quarters_before_the_company_joined_are_not_used(self):
        self.assertEqual(self.rows(Shop(lambda n: 100, lambda n: 0.4, lambda n: 50))[0].quarter.end, D(2012, 3, 31))

    def test_a_planted_effect_is_found_with_its_size(self):
        """Margin next quarter falls by 0.1 point for each point of excess inventory now."""
        rnd = random.Random(3)
        growth = [rnd.uniform(-0.3, 0.3) for _ in range(80)]
        stock = [100.0] * 4
        for n in range(4, 60):
            stock.append(stock[n - 4] * (1 + growth[n]))
        margin = [0.4] * 5
        for n in range(5, 60):
            margin.append(margin[n - 4] - 0.1 * growth[n - 1])
        rows = self.rows(Shop(lambda n: 100, lambda n: margin[n], lambda n: stock[n]), 14)
        s = slope([(r.period, r.excess, r.then(panel.NEXT, "margin_change")) for r in rows], 4)
        self.assertAlmostEqual(s.value, -0.1, delta=0.003)  # leap days make sales per day differ a little
        self.assertEqual(s.verdict(-1), "supported")
        self.assertEqual(s.verdict(1), "refuted")

    def test_prices_of_the_months_of_the_quarter(self):
        rows = self.rows(Shop(lambda n: 100, lambda n: 0.4, lambda n: 50))[:1]
        series = {p.month(2012, k): float(k) for k in range(1, 13)}
        self.assertAlmostEqual(panel.price_rows(rows, {"apparel": {"relative": series}}, "relative", "margin_change")[0][1], 2.0)

    def values(self, vanished, filings):
        shops = {k: Shop(lambda n: 100, lambda n: 0.4, lambda n: 50).facts(8) for k in range(1, 10)}
        shops[10] = Shop(lambda n: 100, lambda n: 0.4, lambda n: 50).facts(5)  # last seen February 2015
        companies = [Company(k, str(k), 5651, "apparel", 2011) for k in shops]
        return [r for r in panel.value_rows(Archive(shops, {10: filings}), companies, TAGS, vanished) if r[5] == "10" and r[0] == 2014]

    def test_a_bankrupt_company_loses_nearly_everything_and_a_vanished_one_depends_on_the_choice(self):
        broke = [["bankruptcy", "2015-04-01"]]
        self.assertAlmostEqual(self.values("bankrupt lost", broke)[0][4], -95, delta=1)
        self.assertEqual(self.values("left out", broke), [])
        self.assertEqual(self.values("bankrupt lost", []), [])
        self.assertAlmostEqual(self.values("all lost", [])[0][4], -95, delta=1)

    def test_watch_ranks_and_leaves_out_old_filings(self):
        archive = Archive({1: Shop(lambda n: 100, lambda n: 0.4, lambda n: 50 * 1.01 ** n).facts(8),
                           2: Shop(lambda n: 100, lambda n: 0.4, lambda n: 50 * 1.10 ** n).facts(8), 3: Shop(lambda n: 100, lambda n: 0.4, lambda n: 50).facts(5)})
        companies = [Company(k, str(k), 5651, "apparel", 2011) for k in (1, 2, 3)]
        self.assertEqual([w.name for w in watch.warnings(archive, companies, TAGS, D(2018, 3, 1))], ["2", "1"])


class List(unittest.TestCase):
    def test_groups_and_cohorts(self):
        self.assertEqual([group_of(c) for c in (2320, 5651, 5712, 5731, 5945, 5331, 5411, 5812, 5912)],
                         ["apparel", "apparel", "home", "electronics", "toys", "general", None, None, None])
        self.assertEqual(joined({2011: 1e6, 2015: 3e8, 2019: 9e9}), 2015)
        self.assertIsNone(joined({2011: 1e6}))

    def test_a_dead_company_stays_on_the_list(self):
        class Frames(Archive):
            def inventories(self, tag, moment):
                return {7: 5e8} if moment == "CY2011Q4I" else {}
        self.assertEqual([(c.cik, c.joined) for c in universe.draw_up(Frames({}, {7: [["bankruptcy", "2013-01-01"]]}), TAGS)], [(7, 2011)])

    def test_bankruptcy_reports_are_recognised(self):
        recent = {"form": ["8-K", "8-K", "10-K"], "filingDate": ["2020-05-15", "2020-01-02", "2019-04-01"], "items": ["1.03,9.01", "2.02", ""]}
        d = {"name": "X", "sic": "5311", "sicDescription": "", "fiscalYearEnd": "0131", "tickers": [], "filings": {"recent": recent}}
        self.assertEqual(_trim_profile(d)["filings"], [["bankruptcy", "2020-05-15"], ["10-K", "2019-04-01"]])


class Prices(unittest.TestCase):
    def test_yearly_change_and_gaps(self):
        series = {m: 100 * 1.01 ** m for m in range(30) if m != 20}
        self.assertAlmostEqual(p.yearly(series)[12], (1.01 ** 12 - 1) * 100)
        self.assertNotIn(20, p.yearly(series))
        self.assertEqual(p.filled({0: 1.0, 3: 2.0, 8: 3.0}), {0: 1.0, 1: 1.0, 2: 1.0, 3: 2.0, 4: 2.0, 5: 2.0, 8: 3.0})

    def test_the_usual_drift_is_not_discounting(self):
        self.assertTrue(all(abs(v) < 1e-12 for v in p.unusual({m: -8.0 for m in range(100)}).values()))

    def test_unusual_uses_no_later_month(self):
        rnd = random.Random(5)
        series = {m: rnd.gauss(0, 1) for m in range(100)}
        changed = {m: v + (50 if m > 80 else 0) for m, v in series.items()}
        self.assertEqual({m: v for m, v in p.unusual(series).items() if m <= 80}, {m: v for m, v in p.unusual(changed).items() if m <= 80})

    def test_parsers(self):
        self.assertEqual(parse_index(["observation_date,X", "2025-09-01,1.5", "2025-10-01,", "2025-11-01,."]), {p.month(2025, 9): 1.5})
        text = "notes\n\n  Average Value Weighted Returns -- Monthly\n,Toys ,Rtail\n192607,  8.65, -99.99\n192608, 1.0, 2.0\n\n  Equal\n,Toys ,Rtail\n192607, 5, 5\n"
        self.assertEqual(parse_returns(text, ("Toys", "Rtail")), {"Toys": {p.month(1926, 7): 8.65, p.month(1926, 8): 1.0}, "Rtail": {p.month(1926, 8): 2.0}})


class Trading(unittest.TestCase):
    rule = trading.Rule("relative price", "long and short")

    def test_the_publication_delay(self):
        # prices of month 10 fall: published in month 11, traded at its end, first earned in month 12
        signals = {"A": {m: (-1.0 if m >= 10 else 1.0) for m in range(20)}}
        months = trading.run(self.rule, signals, {"A": {m: 1.0 for m in range(20)}}, 5, 15)
        self.assertEqual([m for m, r in months.items() if r.positions[0] < 0], [12, 13, 14, 15])

    def test_costs_by_hand(self):
        signals = {"A": {0: 1.0, 1: 1.0, 2: -1.0, 3: -1.0}}
        months = trading.run(self.rule, signals, {"A": {m: 0.0 for m in range(6)}}, 2, 5)
        carry = 0.5 / 12
        self.assertEqual([round(r.costs, 9) for r in months.values()], [round(x, 9) for x in (0.2 + carry, carry, 0.4 + carry, carry)])
        hold = trading.run(trading.Rule("relative price", "avoid or hold"), signals, {"A": {m: 0.0 for m in range(6)}}, 2, 5)
        self.assertEqual([round(r.costs, 9) for r in hold.values()], [0.2, 0, 0.2, 0])

    def test_later_data_never_changes_earlier_results(self):
        rnd = random.Random(2)
        make = lambda: {i: {m: rnd.gauss(0, 1) for m in range(60)} for i in "AB"}
        signals, excess = make(), make()
        changed = {i: {m: v if m < 40 else -9 * v for m, v in s.items()} for i, s in signals.items()}
        a, b = trading.run(self.rule, signals, excess, 5, 59), trading.run(self.rule, changed, excess, 5, 59)
        self.assertEqual([a[m] for m in range(5, 42)], [b[m] for m in range(5, 42)])
        self.assertNotEqual(a[42], b[42])

    def test_an_old_signal_expires(self):
        months = trading.run(self.rule, {"A": {0: 1.0}}, {"A": {m: 1.0 for m in range(20)}}, 2, 10)
        self.assertEqual([m for m, r in months.items() if r.positions[0]], [2, 3, 4, 5])

    def test_return_windows(self):
        rows = study.return_rows({"A": {24010: -1.0}}, {"A": {m: float(m) for m in range(24000, 24020)}}, 2, 4)
        self.assertEqual(rows, [(24010, -1.0, 24012.0 + 24013 + 24014)])

    def test_six_candidates(self):
        self.assertEqual(len(trading.CANDIDATES), 6)


if __name__ == "__main__":
    unittest.main()
