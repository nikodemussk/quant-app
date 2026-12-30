"""Run: python3 -m unittest quality.tests.test_quality"""
import datetime as dt
import gzip
import json
import math
import random
import unittest

from ..adapters import sec, web
from ..adapters.french import parse_first_table
from ..application import companies, history
from ..application.companies import Panel, Year, run
from ..domain.departure import Filing, known_in_time, left_on, unreadable_because
from ..domain.evidence import regress, t_cdf, t_quantile, weigh_months, weigh_years
from ..domain.holding import Costs, leg_year, long_net, spread_net
from ..domain.ranking import RULES, Accounts, Known, combined, fifths, health, health_signals, net_payback, ranks
from ..domain.returns import (ACQUIRED, AFTERWARDS, CENTRAL, DROPPED, FAILED, HARSH_LONG, HARSH_SHORT, UNREPORTED, share_growth, value_ratio,
                              yearly_return)
from ..domain.sorts import CANDIDATES, SortCosts, break_even_side, spread, tilt

TODAY = dt.date(2026, 12, 29)
FREE = Costs(0.0, 0.0)


class EvidenceTest(unittest.TestCase):
    def test_students_t_against_printed_tables(self):
        for p, freedom, value in ((0.975, 13, 2.160), (0.995, 13, 3.012), (0.975, 1, 12.706), (0.95, 30, 1.697)):
            self.assertAlmostEqual(t_quantile(p, freedom), value, places=3)
        self.assertAlmostEqual(t_cdf(1.0, 1), 0.75, places=9)  # Cauchy

    def test_interval_of_three_years_by_hand(self):
        e = weigh_years([0.0, 0.1, 0.2])  # mean 0.1, deviation 0.1, t(2) = 4.3027
        self.assertAlmostEqual(e.high - e.yearly, 4.3027 * 0.1 / math.sqrt(3), places=5)
        self.assertEqual(e.verdict, "not settled")

    def test_more_tries_widen_the_interval(self):
        r = random.Random(3)
        months = [r.gauss(0.01, 0.03) for _ in range(200)]
        self.assertLess(weigh_months(months, tries=14).low, weigh_months(months).low)

    def test_intervals_hold_the_truth_about_as_often_as_they_say(self):
        r = random.Random(5)
        hits = sum(e.low <= 0.05 <= e.high for e in (weigh_years([r.gauss(0.05, 0.1) for _ in range(14)]) for _ in range(400)))
        self.assertTrue(365 <= hits <= 394, hits)

    def test_regression_on_a_line(self):
        rest, slope = regress([1.0, 3.0, 5.0], [0.0, 1.0, 2.0])
        self.assertAlmostEqual(rest, 1.0)
        self.assertAlmostEqual(slope, 2.0)


class SortsTest(unittest.TestCase):
    MONTH = {**{s.name: {"good": 0.02, "bad": 0.01} for s in CANDIDATES[-1].sorts}, "market": 0.015, "excess": 0.014}

    def test_costs_by_hand(self):
        rule, costs = CANDIDATES[0], SortCosts()  # 35% replaced and 10% upkeep, sold and bought: 0.9 x 0.10% a leg
        self.assertAlmostEqual(spread(self.MONTH, rule, costs), 0.01 - (2 * 0.0009 + 0.005) / 12)
        self.assertAlmostEqual(tilt(self.MONTH, rule, costs), 0.005 - 0.0009 / 12)

    def test_nothing_is_left_at_the_break_even_cost(self):
        rule = CANDIDATES[1]
        costs = SortCosts(side=break_even_side(0.03, rule, 2, SortCosts()))
        self.assertAlmostEqual(0.03 - 2 * costs.leg(rule) - costs.borrow, 0.0)

    def test_choice_never_sees_the_test_years(self):
        def months(after):
            r, out = random.Random(1), []
            for year in range(1963, 2027):
                for m in range(1, 13):
                    scale = after if year >= 2015 else 1.0
                    row = {s.name: {"good": r.gauss(0.01, 0.04) * scale, "bad": r.gauss(0.01, 0.04)} for s in CANDIDATES[-1].sorts}
                    out.append(((year, m), {**row, "market": 0.01, "excess": 0.01}))
            return out
        for form in history.FORMS:
            a, b = history.choose(months(1.0), form), history.choose(months(-50.0), form)
            self.assertEqual(a, b)

    def test_only_the_first_table_is_read_and_missing_months_left_out(self):
        text = "notes, 1963\n\n  Value Weighted -- Monthly\n,Lo 20,Hi 20\n196307,  1.50, -2.00\n196308, -99.99,  3.00\n\n  Equal\n,Lo 20,Hi 20\n196307, 9.0, 9.0\n"
        table = parse_first_table(text)
        self.assertEqual(table["Lo 20"], {(1963, 7): 0.015})
        self.assertAlmostEqual(table["Hi 20"][(1963, 7)], -0.02)


class ReturnsTest(unittest.TestCase):
    def test_plain_year(self):
        # value 100 to 105, shares down 4%, 2 of dividends: price 105/96 of before
        self.assertAlmostEqual(yearly_return(100.0, 105.0, 0.96, 0.96, 2.0), 105 / 96 - 1 + 0.02)

    def test_a_split_does_not_look_like_a_loss(self):
        self.assertAlmostEqual(yearly_return(100.0, 110.0, 2.0, 1.0, 0.0), 0.10)   # in the balance sheet only
        self.assertAlmostEqual(yearly_return(100.0, 110.0, 1.0, 0.25, 0.0), 0.10)  # restated averages, the year before
        self.assertAlmostEqual(yearly_return(100.0, 110.0, 7.0, None, 0.0), 0.10)  # one source and a jump

    def test_a_merger_paid_in_shares_is_not_a_gain(self):
        self.assertAlmostEqual(yearly_return(100.0, 200.0, 2.0, 1.9, 0.0), 200 / 190 - 1)

    def test_sources_that_disagree_wildly_are_both_ignored(self):
        self.assertEqual(share_growth(3.0, 0.3), 1.0)
        self.assertEqual(share_growth(None, None), 1.0)

    def test_wrong_scales(self):
        self.assertAlmostEqual(value_ratio(2e9, 2.2e6, 1.0), 1.1)    # reported in thousands
        self.assertAlmostEqual(value_ratio(2e3, 2.2e9, 1.0), 1.1)    # in millions the year before
        self.assertEqual(value_ratio(1e9, 9e9, 1.0), 5.0)            # capped
        self.assertAlmostEqual(value_ratio(1e9, 0.05e9, 1.0), 0.05)  # a real disaster stays one

    def test_assumptions_for_the_vanished(self):
        self.assertAlmostEqual(CENTRAL.value(ACQUIRED, 0.10, True), 0.35)
        self.assertEqual(CENTRAL.value(FAILED, 0.10, True), -0.90)
        self.assertEqual(HARSH_LONG.value(ACQUIRED, 0.10, True), -0.50)
        self.assertAlmostEqual(HARSH_LONG.value(ACQUIRED, 0.10, False), 0.35)
        self.assertEqual(HARSH_SHORT.value(FAILED, 0.10, False), 0.50)
        self.assertIsNone(DROPPED.value(FAILED, 0.10, True))
        for a in (CENTRAL, HARSH_LONG, HARSH_SHORT, DROPPED):
            self.assertAlmostEqual(a.value(UNREPORTED, 0.10, True), 0.10)


def filing(form, day, items="", accession="0000000001-20-000001", period="2019-12-31"):
    return Filing(form, dt.date.fromisoformat(day), period, accession, items)


class DepartureTest(unittest.TestCase):
    START, END = dt.date(2019, 6, 30), dt.date(2020, 6, 30)

    def why(self, *filings):
        return unreadable_because(filings, self.START, self.END, TODAY)

    def test_reasons(self):
        last = filing("10-Q", "2019-11-01")
        self.assertEqual(self.why(last, filing("DEFM14A", "2019-12-01"), filing("25-NSE", "2020-02-01")), ACQUIRED)
        self.assertEqual(self.why(last, filing("8-K", "2019-12-01", "1.03,2.04"), filing("25-NSE", "2020-02-01")), FAILED)
        self.assertEqual(self.why(last, filing("25", "2020-09-01")), AFTERWARDS)
        self.assertIsNone(self.why(filing("10-K", "2019-03-01"), filing("15-12B", "2019-05-01")))
        self.assertEqual(self.why(last, filing("10-Q", "2026-11-01")), UNREPORTED)

    def test_a_delisted_bond_is_not_a_departure(self):
        self.assertIsNone(left_on([filing("25-NSE", "2020-02-01"), filing("10-Q", "2026-11-01")], TODAY))

    def test_late_reports_were_not_known(self):
        late = [filing("10-K", "2020-07-15", accession="a-20-1")]
        self.assertFalse(known_in_time(late, "a-20-1", 2020))
        amended = [filing("10-K/A", "2020-09-15", accession="a-20-2"), filing("10-K", "2020-02-15", accession="a-20-1")]
        self.assertTrue(known_in_time(amended, "a-20-2", 2020))
        self.assertTrue(known_in_time([], "0000000001-20-000001", 2020))
        self.assertFalse(known_in_time([], "0000000001-21-000001", 2020))


def known(gross=50.0, cash=20.0, income=10.0, bought=0.0, value=100.0):
    return Known(Accounts(100.0, 30.0, 20.0, 10.0, income, cash, 120.0, gross, bought, 0.0),
                 Accounts(100.0, 25.0, 20.0, 20.0, 5.0, 8.0, 100.0, 35.0, 0.0, 5.0), value)


class RankingTest(unittest.TestCase):
    def test_a_healthy_company_answers_yes_nine_times(self):
        self.assertEqual(health_signals(known()), (True,) * 9)
        self.assertEqual(health(known()), (1.0, 0.2))
        self.assertIsNone(health(Known(Accounts(assets=100.0), Accounts(), 100.0)))

    def test_equal_scores_share_a_rank(self):
        self.assertEqual(ranks({"a": 1.0, "b": 2.0, "c": 2.0, "d": 3.0}), {"a": 0.0, "b": 0.5, "c": 0.5, "d": 1.0})

    def test_combined_rank_puts_the_better_company_first(self):
        found = combined({"good": known(60.0, 30.0, 10.0, 5.0), "bad": known(20.0, 5.0, 10.0, 0.0)})
        self.assertEqual((found["good"], found["bad"]), (1.0, 0.0))

    def test_fifths(self):
        best, worst = fifths({i: float(i) for i in range(11)})
        self.assertEqual((best, worst), ([10, 9], [0, 1]))

    def test_payback_without_reports_is_zero(self):
        self.assertEqual(net_payback(Known(Accounts(), Accounts(), 5.0)), 0.0)


class HoldingTest(unittest.TestCase):
    def test_every_change_is_charged(self):
        first = leg_year(["a", "b"], {"a": 0.0, "b": 0.0}, {})
        self.assertAlmostEqual(first.traded, 1.0)
        self.assertAlmostEqual(leg_year(["a", "b"], {"a": 0.0, "b": 0.0}, first.ended).traded, 0.0)
        self.assertAlmostEqual(leg_year(["a", "c"], {"a": 0.0, "c": 0.0}, first.ended).traded, 1.0)  # half sold, half bought
        self.assertAlmostEqual(long_net(first, Costs()), -0.0015)

    def test_weights_drift_and_are_brought_back(self):
        first = leg_year(["a", "b"], {"a": 1.0, "b": 0.0}, {})
        self.assertAlmostEqual(first.ended["a"], 2 / 3)
        self.assertAlmostEqual(leg_year(["a", "b"], {"a": 0.0, "b": 0.0}, first.ended).traded, 1 / 3)

    def test_spread_pays_both_legs_and_the_lender(self):
        long, short = leg_year(["a"], {"a": 0.10}, {}), leg_year(["b"], {"b": 0.04}, {})
        self.assertAlmostEqual(spread_net(long, short, Costs()), 0.06 - 0.003 - 0.005)


def years_with(edge, seed=2, count=100, years=14):
    """Companies whose gross profit does (or does not) decide their return."""
    r, out = random.Random(seed), []
    for y in range(years):
        firms = {c: known(gross=r.uniform(1, 99)) for c in range(count)}
        returns = {c: 0.05 + edge * (firms[c].now.gross_profit / 100 - 0.5) + r.gauss(0, 0.05) for c in firms}
        out.append(Year(2011 + y, firms, returns, {c: 1.0 for c in firms}))
    return out


class RunTest(unittest.TestCase):
    GROSS = RULES[0]

    def test_finds_a_planted_edge_and_no_other(self):
        found = weigh_years([r.spread for r in run(years_with(0.5), self.GROSS, costs=FREE).values()], tries=10)
        self.assertEqual(found.verdict, "supported")
        self.assertAlmostEqual(found.yearly, 0.5 * 0.8 * 0.98, delta=0.03)  # fifths of a uniform spread lie 0.8 of its width apart
        self.assertEqual(weigh_years([r.spread for r in run(years_with(0.0), self.GROSS, costs=FREE).values()], tries=10).verdict, "not settled")

    def test_later_years_do_not_change_earlier_ones(self):
        years = years_with(0.3)
        whole, part = run(years, self.GROSS), run(years[:5], self.GROSS)
        self.assertEqual([whole[y] for y in part], list(part.values()))

    def test_choice_of_companies_does_not_look_at_returns(self):
        year = years_with(0.3)[0]
        turned = Year(year.formed, year.companies, {c: -r for c, r in year.outcomes.items()}, year.sizes)
        a, b = run([year], self.GROSS, costs=FREE), run([turned], self.GROSS, costs=FREE)
        self.assertAlmostEqual(a[2011].spread, -b[2011].spread)

    def test_vanished_companies_count(self):
        year = years_with(0.0, count=50)[0]
        best, _ = fifths(self.GROSS.scores(year.companies))
        outcomes = {**year.outcomes, best[0]: FAILED}
        hurt = Year(year.formed, year.companies, outcomes, year.sizes)
        gap = run([year], self.GROSS, costs=FREE)[2011].long - run([hurt], self.GROSS, costs=FREE)[2011].long
        self.assertAlmostEqual(gap, (year.outcomes[best[0]] + 0.90) / 10)


class FakeFrames:
    """Three companies with the same accounts; everything after `changed_from` can be spoilt."""

    def __init__(self, spoilt_from=9999):
        self.spoilt = spoilt_from

    def floats(self, year):
        k = 7.0 if year >= self.spoilt else 1.0
        return {c: (1e9 * k * (1 + 0.1 * (year - 2010)), f"0000000001-{year - 1999}-000001") for c in (1, 2, 3)}

    def accounts(self, year):
        k = -3.0 if year >= self.spoilt else 1.0
        return {c: Accounts(1e9, 3e8, 2e8, 1e8, k * c * 1e7, k * 2e7, 1e9, k * c * 1e8, 0.0, 0.0) for c in (1, 2, 3)}

    def shares(self, year):
        return {c: 1e6 for c in (1, 2, 3)}, ({}, {})

    def dividends(self, year):
        return {1: 1e7}


class FakeCompanies:
    def company(self, cik):
        return {"sic": "6021" if cik == 3 else "3571", "filings": (filing("10-Q", "2026-11-01"),), "tickers": [], "name": str(cik)}


class PanelTest(unittest.TestCase):
    def test_eligible_companies_and_their_return(self):
        year = Panel(FakeFrames(), FakeCompanies(), TODAY).year(2012)
        self.assertEqual(set(year.companies), {1, 2})  # the bank is left out
        self.assertAlmostEqual(year.outcomes[2], 1.3 / 1.2 - 1)
        self.assertAlmostEqual(year.outcomes[1], 1.3 / 1.2 - 1 + 1e7 / 1.2e9)

    def test_what_is_known_at_formation_does_not_depend_on_that_year_or_later(self):
        a, b = (Panel(FakeFrames(spoilt), FakeCompanies(), TODAY).eligible(2012) for spoilt in (9999, 2012))
        self.assertEqual(a, b)

    def test_market_year_runs_from_july_to_june(self):
        months = [(y, m) for y in (2011, 2012) for m in range(1, 13)]
        factors = {"Mkt-RF": {m: 0.01 if m == (2012, 6) else 0.5 if m in ((2011, 6), (2012, 7)) else 0.0 for m in months},
                   "RF": {m: 0.0 for m in months}}
        self.assertAlmostEqual(companies.market_years(factors, (2011,))[2011][0], 0.01)

    def test_newest_formation(self):
        self.assertEqual(companies.newest_formation(dt.date(2026, 12, 29)), 2026)
        self.assertEqual(companies.newest_formation(dt.date(2026, 6, 30)), 2025)


class AdaptersTest(unittest.TestCase):
    def test_bad_rows_are_left_out(self):
        body = json.dumps({"data": [{"cik": 1, "val": 5, "end": "2019-06-28", "accn": "x"}, {"cik": 2, "val": "?", "end": "2019-06-28", "accn": "x"},
                                    {"val": 1}]})
        self.assertEqual(sec.parse_frame(body), {1: (5.0, dt.date(2019, 6, 28), "x")})

    def test_the_first_yearly_report_wins(self):
        rows = [{"start": "2019-01-01", "end": "2019-12-31", "val": v, "filed": f, "form": form} for v, f, form in
                ((12, "2021-02-01", "10-K"), (10, "2020-02-01", "10-K"), (9, "2020-01-15", "8-K"))]
        self.assertEqual(sec.parse_first_reports(json.dumps({"units": {"USD": rows}})), {2019: 10.0})

    def test_only_telling_filings_are_kept(self):
        self.assertTrue(sec.wanted("8-K", "2.01,9.01"))
        self.assertFalse(sec.wanted("8-K", "2.02,9.01"))
        self.assertFalse(sec.wanted("4", ""))

    def test_a_packed_bomb_is_refused(self):
        largest, web.LARGEST = web.LARGEST, 1000
        try:
            with self.assertRaises(ValueError):
                web.unpack(gzip.compress(b"0" * 5000))
        finally:
            web.LARGEST = largest


if __name__ == "__main__":
    unittest.main()
