"""The SEC's `frames` (one reported number for every company in one period) and its lists of filings."""
import datetime as dt
import json
import os

from ..domain.departure import DEALS, LEAVING, REPORTS, Filing
from ..domain.ranking import Accounts
from .web import cached

FRAME = "https://data.sec.gov/api/xbrl/frames/{taxonomy}/{tag}/{unit}/{period}.json"
CONCEPT = "https://data.sec.gov/api/xbrl/companyconcept/CIK{cik:010d}/us-gaap/{tag}.json"
SUBMISSIONS = "https://data.sec.gov/submissions/CIK{cik:010d}.json"
TELLING = ("1.03", "2.01", "3.01", "5.01")                  # 8-K items: bankruptcy, a completed deal, delisting, change of control

# What each number may be called, best name first
STOCKS = {"assets": ("Assets",), "current_assets": ("AssetsCurrent",), "current_debts": ("LiabilitiesCurrent",),
          "long_debt": ("LongTermDebtNoncurrent", "LongTermDebt", "LongTermDebtAndCapitalLeaseObligations")}
FLOWS = {"income": ("NetIncomeLoss", "ProfitLoss"),
         "cash_flow": ("NetCashProvidedByUsedInOperatingActivities", "NetCashProvidedByUsedInOperatingActivitiesContinuingOperations"),
         "revenue": ("Revenues", "RevenueFromContractWithCustomerExcludingAssessedTax", "RevenueFromContractWithCustomerIncludingAssessedTax",
                     "SalesRevenueNet", "SalesRevenueGoodsNet"),
         "gross_profit": ("GrossProfit",), "cost": ("CostOfRevenue", "CostOfGoodsAndServicesSold", "CostOfGoodsSold"),
         "bought_back": ("PaymentsForRepurchaseOfCommonStock",), "issued": ("ProceedsFromIssuanceOfCommonStock",),
         "dividends": ("PaymentsOfDividendsCommonStock", "PaymentsOfDividends")}
SHARES = "CommonStockSharesOutstanding"
AVERAGES = ("WeightedAverageNumberOfDilutedSharesOutstanding", "WeightedAverageNumberOfSharesOutstandingBasic")


def parse_frame(body):
    """{company number: (value, end date, accession number)}; rows that are not what they should be are left out."""
    out = {}
    for row in json.loads(body).get("data", []):
        try:
            value, end = float(row["val"]), dt.date.fromisoformat(row["end"])
            out[int(row["cik"])] = (value, end, str(row["accn"]))
        except (KeyError, TypeError, ValueError):
            continue
    return out


def wanted(form, items):
    return form.startswith(REPORTS + LEAVING + DEALS) or (form.startswith("8-K") and any(i in items for i in TELLING))


def shorten(body):
    """Keeps only the industry, names and the few filings that tell whether and why a company left the market."""
    full = json.loads(body)
    recent = full.get("filings", {}).get("recent", {})
    rows = zip(*(recent.get(k, []) for k in ("form", "filingDate", "reportDate", "accessionNumber", "items")))
    kept = {k: full.get(k) for k in ("cik", "name", "sic", "sicDescription", "tickers", "exchanges", "entityType")}
    kept["oldest"] = min(recent.get("filingDate", []), default="")
    kept["filings"] = [r for r in rows if wanted(r[0], r[4] or "")]
    return json.dumps(kept).encode()


def parse_first_reports(body):
    """{calendar year: value filed first in a 10-K}, for whole years (or their last day) that end with the calendar year."""
    first = {}
    for row in json.loads(body).get("units", {}).get("USD", []):
        try:
            end, filed, value = dt.date.fromisoformat(row["end"]), str(row["filed"]), float(row["val"])
            start = dt.date.fromisoformat(row["start"]) if "start" in row else None
        except (KeyError, TypeError, ValueError):
            continue
        whole = start is None or 350 <= (end - start).days <= 380
        if whole and year_end(end) and str(row.get("form", "")).startswith("10-K"):
            year = end.year - (end.month == 1)
            if year not in first or filed < first[year][0]:
                first[year] = (filed, value)
    return {year: value for year, (_, value) in first.items()}


def year_end(day):
    return (day.month, day.day) >= (12, 15) or (day.month, day.day) <= (1, 10)


def middle(day):
    return (6, 15) <= (day.month, day.day) <= (7, 10)


class SecFrames:
    """Accounts archive port. Only years that end with the calendar year, so that all companies' dates agree."""

    def __init__(self, folder):
        self._folder = folder

    def frame(self, tag, period, unit="USD", taxonomy="us-gaap"):
        url = FRAME.format(taxonomy=taxonomy, tag=tag, unit=unit, period=period)
        body = cached(url, os.path.join(self._folder, "frames", f"{tag}-{unit}-{period}.json.gz"))
        return parse_frame(body) if body else {}

    def _first(self, tags, period, fits):
        """{company: value} under the first name it uses."""
        out = {}
        for tag in tags:
            for cik, (value, end, _) in self.frame(tag, period).items():
                if fits(end):
                    out.setdefault(cik, value)
        return out

    def accounts(self, year):
        columns = {k: self._first(tags, f"CY{year}Q4I", year_end) for k, tags in STOCKS.items()}
        columns.update({k: self._first(FLOWS[k], f"CY{year}", year_end) for k in FLOWS if k != "dividends"})
        cost = columns.pop("cost")
        for cik, revenue in columns["revenue"].items():
            if cik in cost:
                columns["gross_profit"].setdefault(cik, revenue - cost[cik])
        return {cik: Accounts(**{k: column.get(cik) for k, column in columns.items()}) for cik in columns["assets"]}

    def dividends(self, year):
        return self._first(FLOWS["dividends"], f"CY{year}", year_end)

    def floats(self, year):
        """{company: (dollars, accession number)} at the end of June."""
        frame = self.frame("EntityPublicFloat", f"CY{year}Q2I", taxonomy="dei")
        return {cik: (value, accession) for cik, (value, end, accession) in frame.items() if middle(end) and value > 0}

    def shares(self, year):
        """({company: count on the balance sheet at the end of June}, {company: average count of the second quarter})"""
        balance = {c: v for c, (v, end, _) in self.frame(SHARES, f"CY{year}Q2I", "shares").items() if middle(end) and v > 0}
        averages = [self.frame(tag, f"CY{year}Q2", "shares") for tag in AVERAGES]
        return balance, tuple({c: v for c, (v, end, _) in frame.items() if middle(end) and v > 0} for frame in averages)

    def first_reported(self, cik, number):
        """{year: value} from the earliest yearly report that holds the number, under the first name it is reported by."""
        out = {}
        for tag in STOCKS.get(number) or FLOWS[number]:
            body = cached(CONCEPT.format(cik=cik, tag=tag), os.path.join(self._folder, "concepts", f"{cik}-{tag}.json.gz"))
            found = parse_first_reports(body) if body else {}
            for year, value in found.items():
                out.setdefault(year, value)
        return out

    def buyback_prices(self, year):
        """{company: average price paid for its own shares in the second quarter}, an independent look at prices."""
        frame = self.frame("TreasuryStockAcquiredAverageCostPerShare", f"CY{year}Q2", "USD-per-shares")
        return {c: v for c, (v, end, _) in frame.items() if middle(end) and v > 0}


class SecCompanies:
    """Company archive port."""

    def __init__(self, folder):
        self._folder = folder

    def company(self, cik):
        path = os.path.join(self._folder, "companies", f"{cik}.json.gz")
        body = cached(SUBMISSIONS.format(cik=cik), path, keep=shorten)
        if not body:
            return None
        kept = json.loads(body)
        kept["filings"] = tuple(Filing(form, dt.date.fromisoformat(filed), period or "", accession, items or "")
                                for form, filed, period, accession, items in kept["filings"])
        return kept
