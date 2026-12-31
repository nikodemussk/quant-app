"""Turns the numbers a company filed into quarters, each compared with the same quarter a year before AS PRINTED IN THE SAME REPORT.

That way a change of accounting does not look like a change of margin, and nothing filed later is used."""
import datetime as dt
from dataclasses import dataclass
from typing import Optional

QUARTER = (75, 118)     # days; some retailers have a 16-week quarter
NINE_MONTHS = (245, 295)
YEAR = (340, 380)
A_YEAR_APART = (350, 380)


@dataclass(frozen=True)
class Fact:
    start: Optional[dt.date]  # None for a balance on one day
    end: dt.date
    value: float
    report: str
    form: str
    filed: dt.date

    @property
    def days(self):
        return (self.end - self.start).days + 1


@dataclass(frozen=True)
class Tags:
    """Names of the lines to read, best first."""
    sales: tuple
    cost: tuple
    stock: tuple
    gross: str = "GrossProfit"
    income: str = "OperatingIncomeLoss"


@dataclass(frozen=True)
class Period:
    days: int
    sales: float
    gross: Optional[float]
    income: Optional[float]

    @property
    def margin(self):
        return None if self.gross is None else self.gross / self.sales

    @property
    def income_margin(self):
        return None if self.income is None else self.income / self.sales


@dataclass(frozen=True)
class Quarter:
    end: dt.date
    filed: dt.date
    now: Period
    before: Period              # the same quarter a year earlier
    stock: Optional[float]
    stock_before: Optional[float]

    @property
    def sales_growth(self):
        """Per day, because some years have a 53rd week."""
        return (self.now.sales / self.now.days) / (self.before.sales / self.before.days) - 1

    @property
    def excess_stock(self):
        """Inventory growth less sales growth."""
        if not self.stock or not self.stock_before:
            return None
        return self.stock / self.stock_before - 1 - self.sales_growth

    @property
    def margin_change(self):
        return None if self.now.margin is None or self.before.margin is None else self.now.margin - self.before.margin

    @property
    def income_change(self):
        """Change of operating income over the year, as a share of last year's sales."""
        if self.now.income is None or self.before.income is None:
            return None
        return (self.now.income - self.before.income) / self.before.sales


def quarters(facts, tags):
    """[Quarter] in order of time from {tag: [Fact]}. Each comes from the first report that covered it."""
    reports = _by_report(facts)
    out = {}
    for name in sorted(reports, key=lambda r: reports[r]["filed"]):
        report = reports[name]
        pair = _from_quarterly(report, tags) if report["form"] == "10-Q" else _from_yearly(report, reports, tags)
        if pair is None:
            continue
        end, now, before = pair
        if end not in out and _plausible(now) and _plausible(before) and 0.2 < now.sales / before.sales < 5:
            stock, earlier = _stocks(facts, tags, report["filed"], end)
            out[end] = Quarter(end, report["filed"], now, before, stock, earlier)
    return [out[e] for e in sorted(out)]


def ahead(all_quarters, quarter, days):
    """The quarter that ends the given (shortest, longest) number of days later, or None."""
    return next((q for q in all_quarters if days[0] <= (q.end - quarter.end).days <= days[1]), None)


def latest_known(all_quarters, day, oldest=200):
    """The newest quarter already filed on that day, unless the filing is older than `oldest` days."""
    known = [q for q in all_quarters if q.filed <= day and (day - q.filed).days <= oldest]
    return max(known, key=lambda q: q.end) if known else None


def _by_report(facts):
    reports = {}
    for tag, rows in facts.items():
        for f in rows:
            if f.form in ("10-Q", "10-K"):
                reports.setdefault(f.report, {"form": f.form, "filed": f.filed, "lines": {}})["lines"].setdefault(tag, []).append(f)
    return reports


def _spans(report, tag, length):
    return [f for f in report["lines"].get(tag, ()) if f.start and length[0] <= f.days <= length[1]]


def _pair(report, tag, length, end=None):
    """This year's and last year's value of one line in one report, or None."""
    spans = _spans(report, tag, length)
    if not spans:
        return None
    now = next((f for f in spans if f.end == end), None) if end else max(spans, key=lambda f: f.end)
    if now is None:
        return None
    before = next((f for f in spans if A_YEAR_APART[0] <= (now.end - f.end).days <= A_YEAR_APART[1]), None)
    return (now, before) if before else None


def _from_quarterly(report, tags):
    for sales_tag in tags.sales:
        sales = _pair(report, sales_tag, QUARTER)
        if sales and (report["filed"] - sales[0].end).days < 150:
            line = lambda tag: _values(_pair(report, tag, QUARTER, sales[0].end))
            return (sales[0].end,) + _periods([s.days for s in sales], _values(sales), line, tags)
    return None


def _from_yearly(report, reports, tags):
    """The last quarter is the year less its first nine months, line by line and with the same line names in both reports."""
    for sales_tag in tags.sales:
        year = _pair(report, sales_tag, YEAR)
        if not year or (report["filed"] - year[0].end).days > 200:
            continue
        nine_report = _nine_months(reports, sales_tag, year[0], report["filed"])
        if nine_report is None:
            continue
        nine = _pair(nine_report, sales_tag, NINE_MONTHS)

        def line(tag, whole_end=year[0].end, part_end=nine[0].end):
            return _less(_values(_pair(report, tag, YEAR, whole_end)), _values(_pair(nine_report, tag, NINE_MONTHS, part_end)))
        days = [y.days - n.days for y, n in zip(year, nine)]
        if all(QUARTER[0] <= d <= QUARTER[1] for d in days):
            return (year[0].end,) + _periods(days, _less(_values(year), _values(nine)), line, tags)
    return None


def _nine_months(reports, tag, year, filed):
    for r in reports.values():
        if r["form"] == "10-Q" and r["filed"] <= filed:
            pair = _pair(r, tag, NINE_MONTHS)
            if pair and abs((pair[0].start - year.start).days) <= 7:
                return r
    return None


def _periods(days, sales, line, tags):
    gross = line(tags.gross)
    if gross is None:
        cost = next((c for c in map(line, tags.cost) if c), None)
        gross = _less(sales, cost)
    income = line(tags.income)
    return tuple(Period(days[i], sales[i], gross and gross[i], income and income[i]) for i in (0, 1))


def _values(pair):
    return None if pair is None else tuple(f.value for f in pair)


def _less(a, b):
    return None if a is None or b is None else tuple(x - y for x, y in zip(a, b))


def _plausible(p):
    return p.sales > 0 and (p.gross is None or -0.5 < p.gross / p.sales < 0.99)


def _stocks(facts, tags, filed, end):
    """Inventory at the end of the quarter and a year before, both from what had been filed by then, and under the same name."""
    for tag in tags.stock:
        known = [f for f in facts.get(tag, ()) if f.start is None and f.filed <= filed]
        now = [f for f in known if f.end == end]
        before = [f for f in known if A_YEAR_APART[0] <= (end - f.end).days <= A_YEAR_APART[1]]
        if now and before:
            return max(now, key=lambda f: f.filed).value, max(before, key=lambda f: (f.end, f.filed)).value
    return None, None


@dataclass(frozen=True)
class Float:
    """Market value of the shares outsiders hold, on the last day of the second quarter, printed in the yearly report."""
    day: dt.date
    value: float
    filed: dt.date


def floats(facts, tags, tag="EntityPublicFloat"):
    """[Float] in order of time. Reports often print a wrong date for it; then half a year before the year's end is used."""
    out = {}
    for name, report in sorted(_by_report(facts).items(), key=lambda kv: kv[1]["filed"]):
        year = next((max(s, key=lambda f: f.end) for s in (_spans(report, t, YEAR) for t in tags.sales) if s), None)
        printed = report["lines"].get(tag)
        if report["form"] != "10-K" or not year or not printed:
            continue
        f = printed[-1]
        day = f.end if 120 <= (year.end - f.end).days <= 260 else year.end - dt.timedelta(182)
        if 0.0005 < f.value / year.value < 200 and day not in out:  # outside: thousands or millions printed as dollars
            out[day] = Float(day, f.value, report["filed"])
    return [out[d] for d in sorted(out)]
