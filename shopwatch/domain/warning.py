"""The rule for the warning `persistent discounting`, worked out from the published daily figures alone.

All must hold, for one company, role and source, over the last 56 days in eight blocks of seven:
  enough data   at least 7 blocks with 4 valid days each, in both years. A day is valid with 10 or more items seen, 70% of the basket seen, and
                a known discount for 70% of those seen. At least 70% of the products are the same as a year before.
  more          the share of the basket on sale is at least 10 points above the same block 364 days before, in at least 6 blocks
  deeper        the mean cut over the whole basket is at least 2 points above last year's
  real          if prices of a year ago are known, matched prices are lower than then: otherwise only the list prices went up
A single event such as Black Friday fills one block, or two when it moves by a week, so it cannot raise the warning."""
import datetime as dt
from dataclasses import dataclass
from statistics import mean

from .index import YEAR

BLOCKS, BLOCK_DAYS = 8, 7
VALID_DAYS, BLOCKS_KNOWN, BLOCKS_ABOVE = 4, 7, 6
FEWEST_SEEN, COVERAGE, SAME_BASKET = 10, 0.7, 0.7
SHARE_ABOVE, DEPTH_ABOVE = 0.10, 0.02
NO_DATA, NO_SEASON, QUIET, WARNING = "not enough data", "not comparable yet", "no warning", "persistent discounting"


@dataclass(frozen=True)
class Status:
    state: str
    reason: str
    measure: str = "list"


def valid(record, measure):
    part = record.get(measure)
    return bool(part and record["seen"] >= FEWEST_SEEN and record["seen"] >= COVERAGE * record["listed"] and part["known"] >= COVERAGE * record["seen"])


def blocks(records, as_of, measure):
    """Eight blocks, newest first: (mean share, mean depth), or None when a block has too few valid days."""
    out = []
    for b in range(BLOCKS):
        dates = (as_of - dt.timedelta(b * BLOCK_DAYS + d) for d in range(BLOCK_DAYS))
        good = [records[d][measure] for d in dates if d in records and valid(records[d], measure)]
        out.append((mean(r["share"] for r in good), mean(r["mean_depth"] for r in good)) if len(good) >= VALID_DAYS else None)
    return out


def same_basket(records, baskets, as_of):
    """Smallest overlap (shared products over all products) between today's basket and those in use a year before."""
    last = max(d for d in records if d <= as_of)
    then = {records[d]["basket"] for d in records if 0 <= (as_of - dt.timedelta(YEAR) - d).days < BLOCKS * BLOCK_DAYS}
    now = set(baskets[records[last]["basket"]])
    return min((len(now & set(baskets[b])) / len(now | set(baskets[b])) for b in then), default=0.0)


def judge(records, baskets, as_of):
    """`records`: {date: daily figures} of one series. `baskets`: {id: product names}. Days after `as_of` are ignored."""
    records = {d: r for d, r in records.items() if d <= as_of}
    now, measure = blocks(records, as_of, "list"), "list"
    if sum(b is not None for b in now) < BLOCKS_KNOWN:
        now, measure = blocks(records, as_of, "own"), "own"
    known = sum(b is not None for b in now)
    if known < BLOCKS_KNOWN:
        return Status(NO_DATA, f"{known} of the last {BLOCKS} weeks have enough valid days; {BLOCKS_KNOWN} are needed")
    then = blocks(records, as_of - dt.timedelta(YEAR), measure)
    pairs = [(a, b) for a, b in zip(now, then) if a and b]
    if len(pairs) < BLOCKS_KNOWN:
        return Status(NO_SEASON, f"{len(pairs)} of {BLOCKS} weeks have the same week of last year; {BLOCKS_KNOWN} are needed", measure)
    overlap = same_basket(records, baskets, as_of)
    if overlap < SAME_BASKET:
        return Status(NO_SEASON, f"only {overlap:.0%} of the products are the same as a year ago", measure)
    return compare_years(pairs, latest_yearly(records, as_of), measure)


def latest_yearly(records, as_of):
    """The year-on-year price ratio of the last seven days, or None."""
    found = [records[d]["yoy"] for d in sorted(records) if (as_of - d).days < BLOCK_DAYS and records[d].get("yoy")]
    return found[-1]["ratio"] if found else None


def compare_years(pairs, price_ratio, measure):
    above = sum(a[0] - b[0] >= SHARE_ABOVE - 1e-9 for a, b in pairs)
    deeper = mean(a[1] for a, _ in pairs) - mean(b[1] for _, b in pairs)
    facts = f"share on sale 10 points or more above last year in {above} of {len(pairs)} weeks, mean cut {deeper * 100:+.1f} points"
    if above < BLOCKS_ABOVE or deeper < DEPTH_ABOVE - 1e-9:
        return Status(QUIET, facts, measure)
    if price_ratio is not None and price_ratio >= 1:
        return Status(QUIET, facts + f", but the same goods cost {price_ratio - 1:+.1%} against last year: only list prices rose", measure)
    return Status(WARNING, facts + ("" if price_ratio is None else f", same goods {price_ratio - 1:+.1%} against last year"), measure)
