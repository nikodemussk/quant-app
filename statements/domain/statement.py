"""The normalised statements: every line for a fiscal year, a quarter or the last twelve months, with the filings each number came from."""
import datetime as dt
from dataclasses import dataclass

from .facts import NEAR
from .lines import LINES
from .periods import ONE_DAY, fiscal_years, near


@dataclass(frozen=True)
class Item:
    value: float
    sources: tuple      # the facts it was made from
    how: str = "reported"


def by_arithmetic(value, items, how):
    return Item(value, tuple(f for i in items for f in i.sources), how)


class Reader:
    """Finds a line for a period among the tags that may hold it."""

    def __init__(self, book):
        self._book = book

    def balance(self, name, day):
        return self._pick(LINES[name], [(1, None, day)], together=False)

    def period(self, name, *terms, together=False, how="reported"):
        """Sum of sign x value over the terms (sign, start, end). together: use figures that were filed at the same time."""
        line = LINES[name]
        if line.kind == "average" and len(terms) > 1:
            return None
        return self._pick(line, terms, together, how)

    def _pick(self, line, terms, together, how="reported"):
        for tags in (line.tags, line.fallback):
            whole = [i for i in (self._sum([t], terms, together, how) for t in tags) if i]
            if whole:
                return max(whole, key=lambda i: i.value) if line.largest else whole[0]
        # No single tag covers all the terms: the company changed tags between filings.
        return self._sum(line.tags + line.fallback, terms, together, how, line.largest) if len(terms) > 1 else None

    def _sum(self, tags, terms, together, how, largest=False):
        chosen = []
        for _, start, end in terms:
            options = [v for v in (self._book.versions(t, start, end) for t in tags) if v]
            if not options:
                return None
            facts = [self._version(v, chosen, together) for v in options]
            chosen.append(max(facts, key=lambda f: f.value) if largest else facts[0])
        return Item(sum(sign * f.value for (sign, _, _), f in zip(terms, chosen)), tuple(chosen), how)

    @staticmethod
    def _version(versions, chosen, together):
        """The newest version; or, together, the first version of the first term and what was on file with it for the others."""
        if not together:
            return versions[-1]
        if not chosen:
            return versions[0]
        return next((f for f in reversed(versions) if f.filed <= chosen[0].filed), versions[0])


class Statement:
    """One period and the balance sheet at its end. s["revenue"] is an Item, or None if it was not reported."""

    def __init__(self, reader, start, end, label, flow):
        self.start, self.end, self.label = start, end, label
        self._reader, self._flow, self._known = reader, flow, {}

    @property
    def days(self):
        return (self.end - self.start).days + 1

    def __getitem__(self, name):
        if name not in self._known:
            self._known[name] = self._find(name)
        return self._known[name]

    def value(self, name):
        item = self[name]
        return None if item is None else item.value

    def _find(self, name):
        if name == "debt":
            return self._debt()
        found = self._reader.balance(name, self.end) if LINES[name].kind == "balance" else self._flow(name)
        if found or name not in ("revenue", "cost_of_sales", "gross_profit", "liabilities", "total_equity"):
            return found
        return getattr(self, "_" + name)()

    def _revenue(self):
        """Some banks report no total."""
        interest, other = self["net_interest_income"], self["other_income"]
        return by_arithmetic(interest.value + other.value, (interest, other), "net interest income + other income") if interest and other else None

    def _cost_of_sales(self):
        sales, profit = self["revenue"], self._flow("gross_profit")
        return by_arithmetic(sales.value - profit.value, (sales, profit), "revenue - gross profit") if sales and profit else None

    def _gross_profit(self):
        sales, cost = self["revenue"], self._flow("cost_of_sales")
        return by_arithmetic(sales.value - cost.value, (sales, cost), "revenue - cost of sales") if sales and cost else None

    def _total_equity(self):
        """Equity including minority interest: many companies have none and report only the shareholders' part."""
        own, minority = self["equity"], self["minority"]
        return by_arithmetic(own.value + minority.value, (own, minority), "equity + minority interest") if own and minority else own

    def _liabilities(self):
        total, equity, redeemable = self["balance_total"], self["total_equity"], self["temporary_equity"]
        if not (total and equity):
            return None
        parts = (total, equity) + ((redeemable,) if redeemable else ())
        return by_arithmetic(total.value - sum(p.value for p in parts[1:]), parts, "balance sheet total - equity")

    def _debt(self):
        """The reported kinds of debt added up. A kind that is not reported cannot be told from one that is zero, so this is a lower bound."""
        long = self["long_debt"]
        if long:
            due = (self["short_debt"],) if self["short_debt"] else (self["long_debt_due"], self["borrowings"])
        else:
            long = self["all_long_debt"]
            due = (self["borrowings"],)
        parts = [p for p in (long,) + due if p] if long else []
        return by_arithmetic(sum(p.value for p in parts), parts, "reported debt added up") if parts else None


class Company:
    """A company's statements as they could be read on one day."""

    def __init__(self, book):
        self.currency = book.currency
        self._reader = Reader(book)
        self.fiscal_years = fiscal_years(book)
        self.years = [self._year(y) for y in self.fiscal_years if y.closed]
        self.quarters = self._unique([self._quarter(y, *q) for y in self.fiscal_years for q in y.quarters()])
        self.trailing = self._unique([self._trailing(y, i) for y in self.fiscal_years for i in range(len(y.ends))])

    @staticmethod
    def _unique(statements):
        """Sorted by end. When the fiscal year changed, two years can contain the same quarter."""
        out = []
        for s in sorted((s for s in statements if s), key=lambda s: s.end):
            if not out or not near(out[-1].end, s.end):
                out.append(s)
        return out

    def _year(self, y):
        return Statement(self._reader, y.start, y.end, f"year to {y.end}", lambda name: self._reader.period(name, (1, y.start, y.end)))

    def _quarter(self, y, i, start, end):
        read = self._reader.period

        def flow(name):
            found = read(name, (1, start, end))
            if i == 0 or (found and not self._is_the_year(name, found, y, i)):
                return found
            found = read(name, (1, y.start, end), (-1, y.start, y.ends[i - 1]), together=True, how="year to date less the quarters before")
            if found or i != 3 or len(y.quarters()) != 4:
                return found
            before = [(-1, s, e) for _, s, e in y.quarters()[:3]]
            return read(name, (1, y.start, end), *before, together=True, how="year less three quarters")
        return Statement(self._reader, start, end, f"quarter to {end}", flow)

    def _is_the_year(self, name, quarter, y, i):
        """Some annual reports tag the year's figure as the last quarter's as well (Tractor Supply, 2025)."""
        year = self._reader.period(name, (1, y.start, y.end)) if y.closed and i == len(y.ends) - 1 and LINES[name].kind == "flow" else None
        return bool(year and quarter.value and year.value == quarter.value)

    def _trailing(self, y, i):
        end = y.ends[i]
        if y.closed and i == len(y.ends) - 1:
            return self._year(y)
        last = next((p for p in reversed(self.fiscal_years) if p.closed and near(p.end + ONE_DAY, y.start)), None)
        if last is None:
            return None
        same = next((e for e in last.ends[:-1] if abs((e - last.start).days - (end - y.start).days) <= NEAR), None)
        read = self._reader.period

        def flow(name):
            if LINES[name].kind == "average":
                return next((read(name, (1, s, e)) for n, s, e in y.quarters() if n == i), None)
            if same is None:
                return None
            return read(name, (1, last.start, last.end), (1, y.start, end), (-1, last.start, same),
                        how="last year + this year to date - last year to date")
        start = (same + ONE_DAY) if same else end - dt.timedelta(364)
        return Statement(self._reader, start, end, f"twelve months to {end}", flow)

    @staticmethod
    def year_before(statements, statement, years=1):
        """The statement that ended a year (52 or 53 weeks) earlier, if there is one."""
        target = statement.end - dt.timedelta(round(365.25 * years))
        close = [s for s in statements if abs((s.end - target).days) <= NEAR + 5]
        return min(close, key=lambda s: abs((s.end - target).days), default=None)
