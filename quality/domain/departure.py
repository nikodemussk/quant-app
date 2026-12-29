"""When and why a company stopped being listed, read from the kinds of filings it made (never from its results)."""
import datetime as dt
from dataclasses import dataclass

from .returns import ACQUIRED, AFTERWARDS, FAILED, UNCLEAR, UNREPORTED

REPORTS = ("10-K", "10-Q", "20-F", "40-F")
LEAVING = ("25", "15-")
DEALS = ("DEFM14", "PREM14", "SC 14D9", "SC TO-T", "8-K12")
SILENCE = dt.timedelta(120)  # without a leaving form, a company is taken to have left this long after its last report
BEFORE = dt.timedelta(400)   # how far back a deal or a bankruptcy explains the departure
AFTER = dt.timedelta(30)
DEADLINE = (6, 25)           # a yearly report filed later than this was not known at the end of June


@dataclass(frozen=True)
class Filing:
    form: str
    filed: dt.date
    period: str     # the date the report is about, as text
    accession: str
    items: str      # numbers of the events in an 8-K


def left_on(filings, today):
    """The day it left, or None if it still reports."""
    reports = [f.filed for f in filings if f.form.startswith(REPORTS)]
    if not reports:
        return None
    last = max(reports)
    leaving = [f.filed for f in filings if f.form.startswith(LEAVING) and f.filed >= last]
    if leaving:
        return min(leaving)
    return last + SILENCE if last + SILENCE < today - SILENCE else None


def why(filings, left):
    near = [f for f in filings if left - BEFORE <= f.filed <= left + AFTER]
    if any("1.03" in f.items for f in near):
        return FAILED
    if any(f.form.startswith(DEALS) or "5.01" in f.items for f in near):
        return ACQUIRED
    return UNCLEAR


def unreadable_because(filings, start, end, today):
    """Why a company held from `start` to `end` has no readable return; None if it had already left at the start."""
    left = left_on(filings, today)
    if left is None:
        return UNREPORTED
    if left <= start:
        return None
    return AFTERWARDS if left > end else why(filings, left)


def known_in_time(filings, accession, year):
    """Was the yearly report behind these numbers public before the end of June of `year`?"""
    deadline = dt.date(year, *DEADLINE)
    source = next((f for f in filings if f.accession == accession), None)
    if source is None:  # older than the list of filings we have; the accession number still holds the year
        return 2000 + int(accession.split("-")[1]) % 100 <= year
    return source.filed <= deadline or any(f.form.startswith("10-K") and f.period == source.period and f.filed <= deadline for f in filings)
