"""Fiscal years and quarters, found from the dates of the facts.

The filing's own `fy` and `fp` labels describe the filing, not the period, and are not used."""
import collections
import datetime as dt
from dataclasses import dataclass

from .facts import NEAR
from .lines import ANCHORS

YEAR = (340, 385)      # days: 52 or 53 weeks, or 365 or 366 days
QUARTER = (60, 125)    # days: 12 to 17 weeks
ANNUAL_FORMS = ("10-K", "20-F", "40-F")
ONE_DAY = dt.timedelta(1)


@dataclass(frozen=True)
class Year:
    """A fiscal year: its start and the ends of what was reported so far. `closed` when the annual report is there."""
    start: dt.date
    ends: tuple
    closed: bool

    @property
    def end(self):
        return self.ends[-1]

    def quarters(self):
        """[(number of the end, start, end)] of the quarters between the reported ends."""
        starts = (self.start,) + tuple(e + ONE_DAY for e in self.ends)
        return [(i, s, e) for i, (s, e) in enumerate(zip(starts, self.ends)) if QUARTER[0] <= (e - s).days + 1 <= QUARTER[1]]


def near(a, b):
    return abs((a - b).days) <= NEAR


def clusters(dates):
    """The most frequent date of each group of dates that lie within NEAR days of each other."""
    counts = collections.Counter(dates)
    kept = []
    for date, _ in sorted(counts.items(), key=lambda kv: (-kv[1], kv[0])):
        if not any(near(date, k) for k in kept):
            kept.append(date)
    return sorted(kept)


def closed_years(facts):
    """[(start, end)] of the fiscal years in annual reports. A period only one tag speaks of is a slip, unless there is nothing better."""
    annual = [f for f in facts if f.form.startswith(ANNUAL_FORMS) and YEAR[0] <= f.days <= YEAR[1]]
    tags = collections.defaultdict(set)
    for f in annual:
        tags[f.start, f.end].add(f.tag)
    most = max(map(len, tags.values()), default=0)
    out = []
    for (start, end), names in sorted(tags.items(), key=lambda kv: (-len(kv[1]), kv[0][1])):
        if len(names) >= min(2, most) and not any(near(end, e) for _, e in out):
            out.append((start, end))
    return sorted(out, key=lambda y: y[1])


def interim_ends(facts, start, before):
    """Ends of the periods that began with the fiscal year and ended before the date `before`."""
    return clusters([f.end for f in facts if f.start and near(f.start, start) and QUARTER[0] <= f.days < YEAR[0] and f.end < before])


def open_year_start(facts, after):
    """Start of the year in progress: the longest period under a year that ends on the newest quarter's day."""
    later = [f for f in facts if f.start and QUARTER[0] <= f.days < YEAR[0] and (after is None or (f.end - after).days > NEAR)
             and not f.form.startswith(ANNUAL_FORMS) and (after is None or f.start > after - dt.timedelta(NEAR))]
    if not later:
        return None
    newest = max(f.end for f in later)
    return min(f.start for f in later if near(f.end, newest))


def fiscal_years(book):
    """All fiscal years, oldest first; the last one may still be open."""
    facts = book.of(ANCHORS)
    closed = closed_years(facts)
    out = [Year(s, tuple(interim_ends(facts, s, e - dt.timedelta(NEAR))) + (e,), True) for s, e in closed]
    start = open_year_start(facts, closed[-1][1] if closed else None)
    if start:
        ends = interim_ends(facts, start, dt.date.max)
        if ends:
            out.append(Year(start, tuple(ends), False))
    return out
