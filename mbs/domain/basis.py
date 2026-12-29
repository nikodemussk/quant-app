"""Do mortgage rates follow Treasury yields? Aligns a weekly survey with daily yields and measures what a hedge leaves over.

The survey is an average over days that end before it is published, so a yield from publication day is already too late.
- From 17 November 2022: loan applications from the Thursday before to the Wednesday before publication.
- Earlier: lenders were asked from Monday to Wednesday.
Each survey is compared with the average yield over its own days."""
import datetime as dt
from dataclasses import dataclass
from statistics import fmean

from .hedging import solve

NEW_METHOD = dt.date(2022, 11, 17)
DAY = dt.timedelta(1)


def survey_days(published):
    """(first, last) day the survey dated `published` covers. Old surveys dated Friday or Saturday are taken to have closed on Wednesday."""
    if published >= NEW_METHOD:
        return published - 7 * DAY, published - DAY
    monday = published - published.weekday() * DAY
    return monday, min(published - DAY, monday + 2 * DAY)


def aligned_levels(mortgage, yields):
    """[(date, mortgage rate, (average yield over the survey days, one per series))]. A week with a missing yield is left out."""
    rows = []
    for published in sorted(mortgage):
        first, last = survey_days(published)
        days = [first + i * DAY for i in range((last - first).days + 1)]
        found = [[series[d] for d in days if d in series] for series in yields]
        if all(found):
            rows.append((published, mortgage[published], tuple(fmean(f) for f in found)))
    return rows


def changes(rows, weeks):
    """Non-overlapping changes over `weeks` surveys, as [(end date, mortgage change, (yield changes))]; gaps in the record are skipped."""
    out = []
    for i in range(0, len(rows) - weeks, weeks):
        (start, m0, y0), (end, m1, y1) = rows[i], rows[i + weeks]
        if abs((end - start).days - 7 * weeks) <= 3:
            out.append((end, m1 - m0, tuple(b - a for a, b in zip(y0, y1))))
    return out


def hedge_ratios(sample):
    """Least squares without a constant: a hedge cannot hold a constant."""
    k = len(sample[0][2])
    return solve([[sum(x[i] * x[j] for _, _, x in sample) for j in range(k)] for i in range(k)],
                 [sum(x[i] * y for _, y, x in sample) for i in range(k)])


@dataclass(frozen=True)
class Leftover:
    count: int
    unhedged: float   # root mean square change, in the unit of the rates
    hedged: float

    @property
    def removed(self):
        """Share of the variance the hedge removed; below zero it added risk."""
        return 1 - (self.hedged / self.unhedged) ** 2


def leftover(sample, ratios):
    """What the hedge leaves on data it was not estimated on."""
    residuals = [y - sum(b * v for b, v in zip(ratios, x)) for _, y, x in sample]
    return Leftover(len(sample), fmean(y * y for _, y, _ in sample) ** 0.5, fmean(r * r for r in residuals) ** 0.5)
