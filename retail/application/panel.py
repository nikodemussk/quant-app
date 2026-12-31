"""Puts filings, shelf prices and market values side by side: rows of (period, cause, effect) for each question."""
import datetime as dt
from dataclasses import dataclass

from ..domain import filings as f
from ..domain import prices as p
from ..domain.evidence import clamp, middle

NEXT, YEAR_ON = f.QUARTER, f.A_YEAR_APART
MOST_EXCESS, MOST_MARGIN, MOST_INCOME = 50, 15, 30   # points; larger values are cut to these, so that a merger cannot decide the result
SHELF = {"apparel": "CPIAPPNS", "toys": "CUUR0000SERE01", "home": "CUUR0000SAH3", "electronics": "CUUR0000SERAC", "general": "CUUR0000SACL1E"}
IMPORTS = {"apparel": "IR400", "toys": "IR411", "home": "IR410", "electronics": "IR412", "general": "IR4"}
ALL_PRICES = "CPIAUCNS"
LOST = -0.95                     # assumed return of a share whose company reports bankruptcy
ENDED_WITHIN = dt.timedelta(550) # a bankruptcy this soon after the starting date explains the missing next value
STILL_THERE = dt.timedelta(400)  # a company that reports later than this has not vanished; its next value is only missing or not due


@dataclass(frozen=True)
class Row:
    company: object
    quarter: f.Quarter
    later: tuple          # all quarters of the company

    @property
    def period(self):
        """Calendar quarter that holds the middle of the fiscal quarter."""
        day = self.quarter.end - dt.timedelta(45)
        return day.year * 4 + (day.month - 1) // 3

    @property
    def excess(self):
        return points(self.quarter.excess_stock, MOST_EXCESS)

    @property
    def margin_change(self):
        return points(self.quarter.margin_change, MOST_MARGIN)

    @property
    def income_change(self):
        return points(self.quarter.income_change, MOST_INCOME)

    def then(self, days, what):
        """A property of the quarter that ends that many days later, or None if there is none."""
        q = f.ahead(self.later, self.quarter, days)
        return getattr(Row(self.company, q, self.later), what) if q else None


def points(share, limit):
    return None if share is None else clamp(share * 100, limit)


def load(filing_archive, companies, tags, until=dt.date.max):
    """[Row], one for each company and quarter after the company joined the list. A parent and its subsidiary that file the same sales count once."""
    rows, seen = [], set()
    for c in companies:
        quarters = tuple(q for q in f.quarters(filing_archive.facts(c.cik), tags) if q.filed <= until)
        mine = [q for q in quarters if q.end.year > c.joined and (q.end, q.now.sales) not in seen]
        seen.update((q.end, q.now.sales) for q in mine)
        rows += [Row(c, q, quarters) for q in mine]
    return rows


def shelf_signals(price_archive, group):
    """{measure: {month: %}}: shelf prices against general prices, and against import prices."""
    shelf = p.yearly(price_archive.index(SHELF[group]))
    return {"relative": p.gap(shelf, p.yearly(price_archive.index(ALL_PRICES))),
            "squeeze": p.gap(shelf, p.yearly(p.filled(price_archive.index(IMPORTS[group]))))}


def price_rows(rows, signals, measure, effect):
    """(quarter, price change over the year in the months of the fiscal quarter, effect in the same fiscal quarter)."""
    out = []
    for r in rows:
        day = r.quarter.end - dt.timedelta(45)
        centre = p.month(day.year, day.month)
        out.append((r.period, p.span_mean(signals[r.company.group][measure], centre - 1, centre + 1), getattr(r, effect)))
    return out


def value_rows(filing_archive, companies, tags, vanished):
    """What happened to market value over the year after each yearly date: (year, excess stock, margin change, margin change during the year, return).

    The first two were filed before the date. The return is the change of the outside shareholders' value less the median of the listed retailers that
    year. vanished: "bankrupt lost" gives a bankrupt company -95% and leaves out one that was taken over; "all lost" gives both -95%;
    "left out" drops both."""
    known = {c: (f.quarters(filing_archive.facts(c.cik), tags), f.floats(filing_archive.facts(c.cik), tags)) for c in companies}
    newest = max(q.filed for quarters, _ in known.values() for q in quarters)
    raw = []
    for c, (quarters, values) in known.items():
        ends = [dt.date.fromisoformat(d) for form, d in filing_archive.profile(c.cik)["filings"] if form == "bankruptcy"]
        last_report = max((q.filed for q in quarters), default=dt.date.min)
        for v in values:
            q = f.latest_known(quarters, v.day)
            if q is None or v.day.year <= c.joined:
                continue
            later = next((w for w in values if 300 <= (w.day - v.day).days <= 430), None)
            growth = later.value / v.value - 1 if later else _fate(v.day, ends, last_report, newest, vanished)
            during = f.latest_known(quarters, later.day + dt.timedelta(60)) if later else None
            if growth is not None:
                raw.append((v.day.year, points(q.excess_stock, MOST_EXCESS), points(q.margin_change, MOST_MARGIN),
                            points(during.margin_change, MOST_MARGIN) if during else None, max(LOST, min(2.0, growth)) * 100, c.name))
    typical = {y: middle(r[4] for r in raw if r[0] == y) for y in {r[0] for r in raw}}
    crowded = {y for y in typical if sum(r[0] == y for r in raw) >= 8}
    return [(y, x, m, d, g - typical[y], name) for y, x, m, d, g, name in raw if y in crowded]


def _fate(day, bankruptcies, last_report, newest, vanished):
    """Return over the year of a company without a next yearly value; None leaves it out."""
    if any(day <= b <= day + ENDED_WITHIN for b in bankruptcies):
        return None if vanished == "left out" else LOST
    gone = last_report < min(day + STILL_THERE, newest - dt.timedelta(200))
    return LOST if vanished == "all lost" and gone else None
