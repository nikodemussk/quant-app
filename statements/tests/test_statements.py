"""Expected values are worked out by hand from a small invented shop, or are known properties of the published formulas."""
import datetime as dt
import io
import json
import random
import tempfile
import unittest
import urllib.error
from dataclasses import replace

from statements.adapters import tests_text, text
from statements.adapters.sec import AGENT, Sec, parse_facts, parse_profile
from statements.adapters.table import Table
from statements.application import analysis, validation
from statements.application.ports import Listing, NoStatements, Profile
from statements.domain.facts import Fact, FactBook
from statements.domain.identities import all_checks, cause
from statements.domain.kinds import BANK, INSURER, MANUFACTURER, OTHER, RETAILER, kind_of
from statements.domain.measures import View, dupont, growth
from statements.domain.scores import BENEISH, altman, beneish, piotroski, zone
from statements.domain.statement import Company

D = dt.date
WEEK = dt.timedelta(7)
ONE = dt.timedelta(1)
FLOWS = {"revenue": "Revenues", "cost": "CostOfRevenue", "profit": "NetIncomeLoss", "operating": "OperatingIncomeLoss", "interest": "InterestExpense",
         "cash_in": "NetCashProvidedByUsedInOperatingActivities",
         "capex": "PaymentsToAcquirePropertyPlantAndEquipment",
         "wear": "DepreciationDepletionAndAmortization", "sga": "SellingGeneralAndAdministrativeExpense"}
BALANCES = {"cash": "CashAndCashEquivalentsAtCarryingValue", "stock": "InventoryNet", "owed": "AccountsReceivableNetCurrent", "current": "AssetsCurrent",
            "fixed": "PropertyPlantAndEquipmentNet", "assets": "Assets", "due": "LiabilitiesCurrent", "debt": "LongTermDebtNoncurrent",
            "liabilities": "Liabilities", "equity": "StockholdersEquity",
            "retained": "RetainedEarningsAccumulatedDeficit", "total": "LiabilitiesAndStockholdersEquity"}
QUARTER = {"revenue": 100, "cost": 60, "profit": 5, "operating": 10, "interest": 1, "cash_in": 8, "capex": 3, "wear": 2, "sga": 25}
SHEET = {"cash": 20, "stock": 50, "owed": 30, "current": 110, "fixed": 80, "assets": 200, "due": 60, "debt": 40,
         "liabilities": 110, "equity": 90, "retained": 70, "total": 200}
M = 1e6


def fact(tag, start, end, value, filed, form="10-Q"):
    return Fact(tag, start, end, value * M, filed, form, f"{filed}-{form}")


class Shop:
    """Files like a real company: quarter and year to date in 10-Qs (cash flow only to date), only the year in the 10-K."""

    def __init__(self, first=D(2017, 1, 29), weeks=(13, 13, 13, 13)):
        self.facts, self.start, self.weeks = [], first, weeks

    def year(self, quarters=((), (), (), ()), last_weeks=None, upto=4, shares=100):
        weeks = self.weeks[:3] + (last_weeks or self.weeks[3],)
        so_far, start = dict.fromkeys(FLOWS, 0), self.start
        for i in range(upto):
            changes = dict(quarters[i])
            values = {**QUARTER, **{k: v for k, v in changes.items() if k in FLOWS}}
            end = start + weeks[i] * WEEK - ONE
            filed, form = end + dt.timedelta(40), "10-K" if i == 3 else "10-Q"
            so_far = {k: so_far[k] + values[k] for k in FLOWS}
            for k, tag in FLOWS.items():
                self.facts.append(fact(tag, self.start, end, so_far[k], filed, form))
                if i in (1, 2) and k not in ("cash_in", "capex", "wear"):
                    self.facts.append(fact(tag, start, end, values[k], filed, form))
            self.facts.append(fact("WeightedAverageNumberOfDilutedSharesOutstanding", self.start if i == 3 else start, end, shares, filed, form))
            for k, tag in BALANCES.items():
                self.facts.append(fact(tag, None, end, {**SHEET, **changes}[k], filed, form))
            start = end + ONE
        self.start = start
        return self

    def company(self, day=D.max):
        return Company(FactBook(self.facts).as_of(day))


def three_years():
    return Shop().year().year().year()


class Periods(unittest.TestCase):
    def test_quarters_and_the_derived_fourth(self):
        c = Shop().year([{}, {"revenue": 110}, {"revenue": 120}, {"revenue": 170, "cash_in": 30}]).company()
        self.assertEqual([q.value("revenue") / M for q in c.quarters], [100, 110, 120, 170])
        self.assertEqual([q.value("operating_cash") / M for q in c.quarters], [8, 8, 8, 30])
        self.assertEqual(c.years[0].value("revenue"), 500 * M)
        self.assertIn("year to date less", c.quarters[3]["revenue"].how)

    def test_53_weeks_and_growth_per_day(self):
        c = Shop().year().year([{}, {}, {}, {"revenue": 100 * 14 / 13}], last_weeks=14).company()
        self.assertEqual([y.days for y in c.years], [364, 371])
        self.assertAlmostEqual(c.years[1].value("revenue") / c.years[0].value("revenue"), 1 + 1 / 52, places=6)
        self.assertAlmostEqual(growth(c.years[1], c.years[0], "revenue"), 0)

    def test_quarters_of_12_and_16_weeks(self):
        c = Shop(weeks=(12, 12, 12, 16)).year().year(upto=2).company()
        self.assertEqual([q.days for q in c.quarters], [84, 84, 84, 112, 84, 84])
        self.assertEqual(c.trailing[-1].value("revenue"), 400 * M)

    def test_trailing_twelve_months(self):
        shop = Shop().year([{"revenue": 90}, {}, {}, {}]).year([{"revenue": 130}], upto=1)
        self.assertEqual(shop.company().trailing[-1].value("revenue"), 430 * M)
        self.assertEqual(shop.company().trailing[-1].value("operating_cash"), 32 * M)

    def test_rolling_year_in_a_quarterly_report_is_not_a_fiscal_year(self):
        shop = Shop().year().year(upto=1)
        end = shop.start - ONE
        rolling = [fact(t, end - dt.timedelta(363), end, 999, end + dt.timedelta(40)) for t in ("Revenues", "NetIncomeLoss")]
        c = Company(FactBook(shop.facts + rolling))
        self.assertEqual(len(c.years), 1)
        self.assertEqual(c.trailing[-1].value("revenue"), 400 * M)

    def test_a_year_tagged_as_a_quarter_is_not_believed(self):
        shop = Shop().year()
        end = shop.start - ONE
        shop.facts.append(fact("Revenues", end - dt.timedelta(90), end, 400, end + dt.timedelta(40), "10-K"))
        self.assertEqual(shop.company().quarters[3].value("revenue"), 100 * M)


class Knowledge(unittest.TestCase):
    def test_only_what_was_filed(self):
        shop = Shop().year()
        year_end = shop.start - ONE
        self.assertEqual(shop.company(year_end + dt.timedelta(39)).years, [])
        self.assertEqual(len(shop.company(year_end + dt.timedelta(40)).years), 1)

    def test_later_facts_change_nothing_earlier(self):
        shop, day = three_years(), None
        day = shop.start + dt.timedelta(60)
        before = text.as_data(judged(shop.facts, day))
        wild = [Fact(f.tag, f.start, f.end, f.value * 7, day + ONE, "10-K", "later") for f in shop.facts]
        after = text.as_data(judged(shop.facts + wild + Shop(shop.start).year().facts, day))
        self.assertEqual(before, after)
        self.assertNotEqual(before, text.as_data(judged(shop.facts + wild, day + ONE)))

    def test_restated_year_does_not_distort_the_fourth_quarter(self):
        shop = Shop().year()
        end = shop.start - ONE
        shop.facts.append(fact("Revenues", D(2017, 1, 29), end, 300, end + dt.timedelta(400), "10-K"))  # a business sold later is taken out
        self.assertEqual(shop.company().years[0].value("revenue"), 300 * M)
        self.assertEqual(shop.company().quarters[3].value("revenue"), 100 * M)


class Lines(unittest.TestCase):
    def test_missing_is_not_zero(self):
        c = Company(FactBook([f for f in three_years().facts if f.tag not in ("InventoryNet", "InterestExpense", "LongTermDebtNoncurrent")]))
        self.assertIsNone(c.years[-1]["inventory"])
        self.assertIsNone(c.years[-1]["debt"])
        m = judged_company(c).measures
        for name in ("interest_cover", "days_of_inventory", "cash_conversion_days", "quick_ratio", "return_on_capital", "inventory_growth"):
            self.assertIsNone(m[name], name)

    def test_the_total_wins_over_a_part_of_revenue(self):
        shop = Shop().year()
        part = [replace(f, tag="SalesRevenueNet", value=f.value * 0.9) for f in shop.facts if f.tag == "Revenues"]
        self.assertEqual(Company(FactBook(shop.facts + part)).years[0].value("revenue"), 400 * M)

    def test_a_change_of_tag_between_quarter_and_year(self):
        shop = Shop().year()
        facts = [replace(f, tag="SalesRevenueNet") if f.tag == "Revenues" and f.form == "10-K" else f for f in shop.facts]
        self.assertEqual(Company(FactBook(facts)).quarters[3].value("revenue"), 100 * M)

    def test_liabilities_by_arithmetic_are_marked(self):
        y = Company(FactBook([f for f in Shop().year().facts if f.tag != "Liabilities"])).years[0]
        self.assertEqual((y.value("liabilities"), y["liabilities"].how), (110 * M, "balance sheet total - equity"))


def sheet(**values):
    """A statement with these lines and nothing else."""
    class Fixed:
        start, end, days = D(2020, 1, 1), D(2020, 12, 30), 365

        def value(self, name):
            return values.get(name)

        def __getitem__(self, name):
            return values.get(name)
    return Fixed()


class Scores(unittest.TestCase):
    def test_beneish_of_an_unchanged_company_is_minus_2_48(self):
        same = dict(receivables=30, revenue=400, gross_profit=160, current_assets=110, fixed_assets=80, assets=200, depreciation=8, sga=100,
                    long_debt=40, current_liabilities=60, net_income=20, operating_cash=20)
        self.assertAlmostEqual(beneish(sheet(**same), sheet(**same))[0], -2.48, places=6)
        self.assertAlmostEqual(beneish(sheet(**{**same, "operating_cash": 0}), sheet(**same))[0], -2.48 + 4.679 * 0.1, places=6)
        self.assertIsNone(beneish(sheet(**{**same, "receivables": None}), sheet(**same))[0])
        self.assertEqual(len(BENEISH), 8)

    def test_altman_variants(self):
        # parts: 0.25, 0.35, 0.2, book equity to debts 1, sales to assets 2
        s = sheet(current_assets=110, current_liabilities=60, retained=70, operating_income=40, assets=200, liabilities=100,
                  total_equity=100, revenue=400)
        self.assertAlmostEqual(altman(s, RETAILER).value, 6.56 * 0.25 + 3.26 * 0.35 + 6.72 * 0.2 + 1.05, places=9)
        self.assertAlmostEqual(altman(s, MANUFACTURER).value, 0.717 * 0.25 + 0.847 * 0.35 + 3.107 * 0.2 + 0.42 + 0.998 * 2, places=9)
        self.assertAlmostEqual(altman(s, MANUFACTURER, 300).value, 1.2 * 0.25 + 1.4 * 0.35 + 3.3 * 0.2 + 0.6 * 3 + 0.999 * 2, places=9)
        self.assertIsNone(altman(s, BANK))
        self.assertEqual([zone(z, 1.1, 2.6) for z in (1.0, 2.0, 3.0)], ["distress", "grey", "safe"])

    def test_piotroski(self):
        base = dict(assets=100, long_debt=20, current_assets=50, current_liabilities=40, revenue=100, gross_profit=30,
                    net_income=5, operating_cash=7, diluted_shares=10)
        better = {**base, "long_debt": 10, "current_assets": 60, "revenue": 110, "gross_profit": 35, "net_income": 8, "operating_cash": 12,
                  "diluted_shares": 9}
        worse = {**base, "long_debt": 30, "current_assets": 40, "revenue": 90, "gross_profit": 20, "net_income": -8, "operating_cash": -12,
                 "diluted_shares": 12}
        old = sheet(**base)
        self.assertEqual(piotroski(sheet(**better), old, old).points, 9)
        self.assertEqual(piotroski(sheet(**worse), old, old).points, 0)
        partial = piotroski(sheet(**better), old, None)
        self.assertFalse(partial.complete)
        self.assertIsNone(partial.signals["return on assets up"])

    def test_dupont_multiplies_to_return_on_equity(self):
        now = sheet(net_income=10, revenue=200, assets=100, equity=40)
        d = dupont(now, now)
        self.assertAlmostEqual(d["return_on_equity"], 0.25)
        self.assertEqual((d["net_margin"], d["asset_turnover"], d["leverage"]), (0.05, 2, 2.5))


SHOP = Listing("SHOP", 1, "Shop")


def judged(facts, day, sic=5331):
    return analysis.judge(SHOP, Profile("Shop", sic, "Retail", ("SHOP",), ()), FactBook(facts).as_of(day), day)


def judged_company(company, sic=5331):
    from statements.domain.findings import examine
    view = View.of(company)
    m, found = examine(view, kind_of(sic), "USD")
    return type("Judged", (), {"measures": m, "findings": found})


class Judgement(unittest.TestCase):
    def test_a_steady_shop(self):
        shop = three_years()
        a = judged(shop.facts, shop.start + dt.timedelta(60))
        self.assertEqual((a.codes, a.f.known), (set(), 9))
        self.assertAlmostEqual(a.measures["current_ratio"], 110 / 60)
        self.assertAlmostEqual(a.measures["days_of_inventory"], 50 / 240 * 364)
        self.assertAlmostEqual(a.measures["free_cash_flow"], 20 * M)
        self.assertEqual(a.measures["interest_cover"], 10)

    def test_discounting_ahead(self):
        q = {"revenue": 95, "cost": 65, "stock": 60}
        facts = Shop().year().year([q], upto=1).facts
        a = judged(facts, max(f.filed for f in facts))
        self.assertIn("discounting_ahead", a.codes)
        found = next(f for f in a.findings if f.code == "discounting_ahead")
        self.assertIn("+20.0% in a year against -5.0%", found.text)
        self.assertIn("40.0% to 31.6%", found.text)
        self.assertEqual({f.form for f in found.sources}, {"10-Q"})
        for change in ({**q, "stock": 49}, {**q, "cost": 57}):  # goods not piling up; margin holding
            facts = Shop().year().year([change], upto=1).facts
            self.assertNotIn("discounting_ahead", judged(facts, max(f.filed for f in facts)).codes)

    def test_losses_and_burn_are_capped_at_d(self):
        bad = {"profit": -5, "operating": -4, "cash_in": -5, "cash": 10}
        shop = Shop().year().year().year([bad] * 4)
        a = judged(shop.facts, shop.start + dt.timedelta(60))
        self.assertLessEqual({"loss", "cash_burn", "negative_fcf", "short_runway", "thin_cover", "heavy_debt"}, a.codes)
        self.assertIn(a.grade.letter, ("D", "E"))

    def test_too_thin(self):
        first = Shop().year()
        self.assertIn("no year-earlier period", judged(first.facts, first.start + dt.timedelta(60)).grade.why)
        old = three_years()
        self.assertIn("days old", judged(old.facts, old.start + dt.timedelta(400)).grade.why)
        self.assertIsNone(judged([], D(2020, 1, 1)).grade.letter)
        no_cash_flow = [f for f in old.facts if "OperatingActivities" not in f.tag]
        self.assertIn("operating cash was not reported", judged(no_cash_flow, old.start + dt.timedelta(60)).grade.why)

    def test_a_bank_gets_no_shop_measures(self):
        shop = three_years()
        a = judged(shop.facts, shop.start + dt.timedelta(60), sic=6021)
        self.assertEqual((a.kind, a.f, a.z, a.m), (BANK, None, None, None))
        self.assertNotIn("current_ratio", a.measures)
        self.assertIn("do not apply to a bank", text.report(a))
        self.assertIn(a.grade.letter, ("B", "C", "D"))

    def test_kinds(self):
        self.assertEqual([kind_of(s) for s in (6021, 6331, 5331, 3571, 7372, 0)], [BANK, INSURER, RETAILER, MANUFACTURER, OTHER, OTHER])

    def test_the_text_and_json_can_be_made(self):
        shop = three_years()
        a = judged(shop.facts, shop.start + dt.timedelta(60))
        self.assertIn("Not investment advice", text.report(a))
        self.assertIn("SHOP", text.comparison([a, a]))
        data = json.loads(json.dumps(text.as_data(a)))
        self.assertEqual(data["trailing"]["lines"]["revenue"]["value"], 400 * M)


class Identities(unittest.TestCase):
    def test_sound_books_pass_and_a_slip_is_caught(self):
        shop = three_years()
        book = FactBook(shop.facts)
        checks = all_checks(book, Company(book))
        self.assertTrue(checks and all(c.holds for c in checks))
        end = shop.start - ONE
        slip = [f if (f.tag, f.end) != ("Liabilities", end) else replace(f, value=f.value * 1000) for f in shop.facts]
        book = FactBook(slip)
        missed = [c for c in all_checks(book, Company(book)) if not c.holds]
        self.assertEqual([c.name for c in missed], ["assets = liabilities + equity + minority"])

    def test_restatement_is_named_as_the_cause(self):
        shop = Shop().year()
        end = shop.start - ONE
        shop.facts.append(fact("Assets", None, end, 180, end + dt.timedelta(400), "10-K"))
        book = FactBook(shop.facts)
        self.assertEqual({cause(c, book) for c in all_checks(book, Company(book)) if not c.holds}, {"one side restated later"})


class Validation(unittest.TestCase):
    def reading(self, ticker, warnings, healthy=True):
        return validation.Reading(Listing(ticker, 1, ticker), D(2020, 1, 1), "C", frozenset(warnings), healthy, not healthy)

    def test_rate_counts_filings_and_companies(self):
        rows = [self.reading("A", {"loss"}), self.reading("A", set()), self.reading("B", set()), self.reading("B", set())]
        r = validation.rate(rows, lambda x: "loss" in x.warnings, random.Random(1).choices)
        self.assertEqual((r.hits, r.filings, r.companies_hit, r.companies, r.share), (1, 4, 1, 2, 0.25))
        self.assertEqual((r.low, r.high), (0.0, 0.5))

    def test_pattern_needs_half_of_the_filings(self):
        a = [type("A", (), {"codes": set(c)}) for c in (("x", "y"), ("x",), ("x", "z"), ("y",))]
        self.assertEqual(validation.pattern_of(a), {"x", "y"})

    def test_healthy_and_failing_filings(self):
        shop = three_years()
        book = FactBook(shop.facts)
        archive = type("Archive", (), {"profile": lambda s, c: Profile("Shop", 5331, "", (), ()),
                                       "facts": lambda s, c: book})()
        table = type("T", (), {"listings": lambda s: [Listing("SHOP", 1, "Shop", "", D(2020, 3, 1))]})()
        rows = validation.readings(archive, table)
        self.assertEqual(len(rows), 12)
        for r in rows:
            self.assertEqual(r.failing, D(2018, 3, 2) <= r.day <= D(2020, 3, 1))
            self.assertEqual(r.healthy, r.day < D(2018, 3, 2))
        self.assertIn("Healthy filings", tests_text.alarms(rows, frozenset({"loss"}), SHOP))


class Adapters(unittest.TestCase):
    RAW = {"facts": {"us-gaap": {"Assets": {"units": {"USD": [
        {"end": "2020-12-31", "val": 5, "filed": "2021-02-01", "form": "10-K", "accn": "a"},
        {"end": "2020-12-31", "val": "x", "filed": "2021-02-01", "form": "10-K", "accn": "a"},
        {"end": "2020-12-31", "val": 7, "filed": "2020-02-01", "form": "10-K", "accn": "filed before its end"}, {"end": "nonsense"}, 3,
        {"end": "2020-12-31", "val": 9, "filed": "2021-04-01", "form": "DEF 14A", "accn": "proxy"}]}}}}}

    def test_facts_are_read_defensively(self):
        self.assertEqual([f.value for f in parse_facts(self.RAW).of(["Assets"])], [5])
        with self.assertRaisesRegex(NoStatements, "IFRS"):
            parse_facts({"facts": {"ifrs-full": {}}})
        self.assertEqual(parse_profile({"sic": "", "tickers": ["OK", "<b>"]}).tickers, ("OK",))

    def sec(self, answers, folder, waits):
        def opener(request, timeout):
            self.assertEqual(request.get_header("User-agent"), AGENT)
            self.assertNotIn("@", AGENT)
            answer = answers.pop(0)
            if isinstance(answer, int):
                raise urllib.error.HTTPError(request.full_url, answer, "", {}, None)
            return io.BytesIO(json.dumps(answer).encode())
        return Sec(folder, opener=opener, sleep=waits.append)

    def test_kept_on_disk(self):
        with tempfile.TemporaryDirectory() as folder:
            sec = self.sec([429, self.RAW], folder, waits := [])
            sec.facts(1)
            sec.facts(1)
            self.assertIn(5, waits)

    def test_stops_when_refused(self):
        with tempfile.TemporaryDirectory() as folder:
            sec = self.sec([403, 403, 403], folder, [])
            for _ in range(2):  # the second company is not even asked for
                with self.assertRaisesRegex(NoStatements, "refused"):
                    sec.facts(1)

    def test_table(self):
        table = Table()
        self.assertEqual(table.find("tgt").cik, 27419)
        self.assertEqual(len({x.cik for x in table.listings()}), len(table.listings()))
        with self.assertRaisesRegex(NoStatements, "--cik"):
            table.find("NOSUCH")


if __name__ == "__main__":
    unittest.main()
