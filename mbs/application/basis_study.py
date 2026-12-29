"""Research question: how well do mortgage rates follow Treasury yields, that is, what does a Treasury hedge leave over?

Fixed before the results were seen: hedge ratios from 2000 to 2014, leftover risk from 2015 on, horizons of 1, 4 and 13 weeks."""
import datetime as dt
from dataclasses import dataclass

from ..domain.basis import aligned_levels, changes, hedge_ratios, leftover
from .analysis import MORTGAGE

FIT = (dt.date(2000, 1, 1), dt.date(2014, 12, 31))
TEST = (dt.date(2015, 1, 1), dt.date.max)
PARTS = ((dt.date(2015, 1, 1), dt.date(2019, 12, 31)), (dt.date(2020, 1, 1), dt.date(2021, 12, 31)), (dt.date(2022, 1, 1), dt.date.max))
HORIZONS = (1, 4, 13)
HEDGES = {"10-year": ("DGS10",), "2-, 5- and 10-year": ("DGS2", "DGS5", "DGS10")}


@dataclass(frozen=True)
class Finding:
    hedge: str
    weeks: int
    ratios: list
    fit: object
    test: object
    parts: tuple


def within(rows, period):
    return [row for row in rows if period[0] <= row[0] <= period[1]]


def judge(name, weeks, rows, build=changes):
    fit, test = build(within(rows, FIT), weeks), build(within(rows, TEST), weeks)
    ratios = hedge_ratios(fit)
    return Finding(name, weeks, ratios, leftover(fit, ratios), leftover(test, ratios), tuple(leftover(within(test, p), ratios) for p in PARTS))


def study(archive):
    mortgage = archive.series(MORTGAGE)
    return [judge(name, weeks, aligned_levels(mortgage, [archive.series(s) for s in names])) for name, names in HEDGES.items() for weeks in HORIZONS]


def with_last_week(rows, weeks):
    """Weekly changes that also list the week before's yield changes: is the survey late?"""
    weekly = changes(rows, weeks)
    return [(day, m, now + before) for (previous, _, before), (day, m, now) in zip(weekly, weekly[1:]) if (day - previous).days <= 10]


def lateness(archive):
    """The 10-year hedge with last week's yield change added, which nobody could hedge with but which shows the delay."""
    rows = aligned_levels(archive.series(MORTGAGE), [archive.series("DGS10")])
    return judge("10-year, this week and last", 1, rows, with_last_week)


def same_day(archive):
    """The careless alignment, for comparison: the yield of the publication day, which the survey cannot contain."""
    ten = archive.series("DGS10")
    rows = [(d, m, (ten[d],)) for d, m in sorted(archive.series(MORTGAGE).items()) if d in ten]
    return judge("10-year, publication day", 1, rows)
