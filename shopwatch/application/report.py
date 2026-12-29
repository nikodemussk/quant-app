"""Use case: what the published figures say today, series by series. Reads only what is stored; contacts nothing."""
import datetime as dt
from dataclasses import dataclass

from ..domain.index import chained, geks, weekly
from ..domain.warning import Status, judge
from .collect import prices_by_day

GEKS_WEEKS = 13


@dataclass(frozen=True)
class Series:
    company: str
    role: str
    source: str
    last: dict             # the newest daily figures
    days: int
    status: Status
    chain: tuple | None    # (first date, level now): day-to-day links; can drift
    quarter: tuple | None  # (first date, level now): GEKS over the last weeks; free of drift, revised as weeks are added


def series_of(entries):
    out = {}
    for e in entries:
        if e["kind"] == "day":
            out.setdefault((e["company"], e["role"], e["source"]), {})[dt.date.fromisoformat(e["day"])] = e
    return out


def report(entries, companies, desk, today):
    baskets = {e["id"]: e["products"] for e in entries if e["kind"] == "basket"}
    by_ticker = {c.ticker: c for c in companies}
    return [Series(company, role, source, records[max(records)], len(records), judge(records, baskets, today), chain_level(records),
                   quarter_level(by_ticker.get(company), role, source, desk))
            for (company, role, source), records in sorted(series_of(entries).items())]


def chain_level(records):
    """Follows the links back from the newest day until one is missing."""
    day, ratios = max(records), []
    while day in records and records[day]["link"]:
        ratios.append(records[day]["link"]["ratio"])
        day = dt.date.fromisoformat(records[day]["link"]["since"])
    return (day, chained(ratios)[-1]) if ratios else None


def quarter_level(company, role, source, desk):
    if company is None:
        return None
    days = prices_by_day(desk, source, company, company.basket(role, source))
    points = weekly(days, max(days), GEKS_WEEKS) if days else []
    levels = geks([p for _, p in points]) if len(points) > 1 else None
    return (points[0][0], levels[-1]) if levels else None
