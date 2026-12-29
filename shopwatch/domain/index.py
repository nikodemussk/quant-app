"""Matched-model price indices: only items seen on both days count, so a changed assortment is not mistaken for a changed price.

Prices are {item: (price, currency)} per day. All means are geometric and unweighted (Jevons), because quantities sold are not visible."""
import datetime as dt
import math

from .discount import FEWEST_ITEMS

YEAR = 364  # 52 weeks: the same weekday, and nearly the same place in the season


def compare(before, after, fewest=FEWEST_ITEMS):
    """(matched items, price ratio), or None with too few matched items."""
    logs = [math.log(after[i][0] / before[i][0]) for i in before.keys() & after.keys() if before[i][1] == after[i][1]]
    return (len(logs), math.exp(math.fsum(logs) / len(logs))) if len(logs) >= fewest else None


def year_on_year(days, day, fewest=FEWEST_ITEMS):
    """Direct comparison with 52 weeks before: one step, so nothing can drift."""
    before = days.get(day - dt.timedelta(YEAR))
    return compare(before, days[day], fewest) if before and day in days else None


def since_last(days, day, longest_gap=3, fewest=FEWEST_ITEMS):
    """(date compared with, matched items, ratio) against the last observed day."""
    past = [d for d in days if 0 < (day - d).days <= longest_gap]
    step = compare(days[max(past)], days[day], fewest) if past and day in days else None
    return (max(past), *step) if step else None


def chained(ratios):
    """Index levels, starting at 1. Drifts when items leave or enter during a sale."""
    levels = [1.0]
    for r in ratios:
        levels.append(levels[-1] * r)
    return levels


def geks(points, fewest=FEWEST_ITEMS):
    """Index level of each period against the first, using every period as a bridge (Gini, Elteto, Koves, Szulc).

    `points` is a list of price maps. Transitive by construction: if all prices return to where they were, so does the index, whatever came and
    went in between. None if some pair of periods shares too few items."""
    logs = []
    for a in points:
        row = [compare(a, b, fewest) for b in points]
        if None in row:
            return None
        logs.append([math.log(r) for _, r in row])
    n = len(points)
    return [math.exp(math.fsum(logs[0][k] + logs[k][t] for k in range(n)) / n) for t in range(n)]


def weekly(days, last, weeks):
    """The price maps of the same weekday, oldest first; weeks without an observation are left out."""
    dates = [last - dt.timedelta(7 * k) for k in range(weeks - 1, -1, -1)]
    return [(d, days[d]) for d in dates if d in days]
