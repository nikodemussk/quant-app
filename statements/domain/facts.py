"""Facts as filed: one value, for one tag and period, in one filing. Nothing here interprets them."""
import datetime as dt
from dataclasses import dataclass

NEAR = 10  # days: a period may be dated by the calendar in one filing and by the last Saturday in another


@dataclass(frozen=True, slots=True)
class Fact:
    tag: str
    start: dt.date | None  # None: a balance on one day
    end: dt.date
    value: float
    filed: dt.date
    form: str
    accession: str

    @property
    def days(self):
        return (self.end - self.start).days + 1 if self.start else 0


class FactBook:
    """All facts of one company, in one currency. For each tag and period it keeps every version, oldest first."""

    def __init__(self, facts=(), currency="USD"):
        self.currency = currency
        self._index = {}
        for f in sorted(facts, key=lambda f: (f.filed, f.accession)):
            self._index.setdefault(f.tag, {}).setdefault(f.end, {}).setdefault(f.start, []).append(f)

    def as_of(self, day):
        """What was on file by the end of that day."""
        known = FactBook(currency=self.currency)
        for tag, ends in self._index.items():
            for end, starts in ends.items():
                for start, versions in starts.items():
                    kept = [f for f in versions if f.filed <= day]
                    if kept:
                        known._index.setdefault(tag, {}).setdefault(end, {})[start] = kept
        return known

    def versions(self, tag, start, end):
        """Every version of the fact for this period, dates within NEAR days counting as the same; [] if never reported."""
        ends = self._index.get(tag)
        if not ends:
            return []
        exact = ends.get(end, {}).get(start)
        if exact:
            return exact
        best, best_gap = [], None
        for shift in range(-NEAR, NEAR + 1):
            for found, versions in ends.get(end + dt.timedelta(shift), {}).items():
                if (found is None) != (start is None) or (start and abs((found - start).days) > NEAR):
                    continue
                gap = abs(shift) + (abs((found - start).days) if start else 0)
                if best_gap is None or gap < best_gap:
                    best, best_gap = versions, gap
        return best

    def of(self, tags):
        """All facts of these tags."""
        return [f for t in tags for starts in self._index.get(t, {}).values() for versions in starts.values() for f in versions]

    def filings(self):
        """{accession: (filed, form)} of everything in the book."""
        return {f.accession: (f.filed, f.form) for f in self.of(self._index)}
