"""Use case: the companies of the list ranked by today's warning signs of discounting, from their latest filings. A reading list, not a signal."""
import datetime as dt
from dataclasses import dataclass
from typing import Optional

from ..domain import filings as f


@dataclass(frozen=True)
class Warning:
    name: str
    group: str
    end: dt.date
    filed: dt.date
    excess_stock: float             # points
    margin_change: Optional[float]  # points


def warnings(filing_archive, companies, tags, today, oldest=130):
    """Highest excess of inventory growth over sales growth first; companies whose latest quarter was filed longer ago than `oldest` days are left out."""
    out = []
    for c in companies:
        q = f.latest_known(f.quarters(filing_archive.facts(c.cik), tags), today, oldest)
        if q and q.excess_stock is not None:
            out.append(Warning(c.name, c.group, q.end, q.filed, q.excess_stock * 100, None if q.margin_change is None else q.margin_change * 100))
    return sorted(out, key=lambda w: -w.excess_stock)
