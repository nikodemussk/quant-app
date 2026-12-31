"""What each trading day brought and showed, per basis point of rate risk (DV01), at four points of the curve."""
import datetime as dt
from dataclasses import dataclass

from .curve import par_dv01, par_yield, value

TENORS = (2, 5, 10, 30)
DAYS_A_YEAR = 365.25
CARRY_HORIZON = 0.25  # years


@dataclass(frozen=True)
class Day:
    date: dt.date
    returns: tuple   # excess return since the day before, in bp per unit of DV01: +1 is what a fall of 1 bp in the yield earns
    yields: tuple    # par yields, in bp
    carry: tuple     # carry and roll of the next three months if the curve stands still, less financing; same unit as returns
    dv01: tuple      # of a par bond of 1


def financing(funds_rate, days):
    return funds_rate * days / 360


def excess_return(before, after, years, days, funds_rate):
    """Buy a par bond on the curve `before`, value it `days` later on the curve `after`, pay for the loan."""
    return value(after, par_yield(before, years), years, days / DAYS_A_YEAR) - 1 - financing(funds_rate, days)


def build_days(curves, funds):
    """Days in order. The first one only starts the series: nothing was held before it."""
    dates, out = sorted(curves), []
    for i, date in enumerate(dates):
        curve = curves[date]
        yields = tuple(par_yield(curve, t) for t in TENORS)
        dv01 = tuple(par_dv01(y, t) for y, t in zip(yields, TENORS))
        carry = tuple((value(curve, y, t, CARRY_HORIZON) - 1 - financing(funds[date], CARRY_HORIZON * DAYS_A_YEAR)) / d
                      for y, t, d in zip(yields, TENORS, dv01))
        returns = (0.0,) * len(TENORS)
        if i:
            held, gap = dates[i - 1], (date - dates[i - 1]).days
            returns = tuple(excess_return(curves[held], curve, t, gap, funds[held]) / d for t, d in zip(TENORS, out[-1].dv01))
        out.append(Day(date, returns, tuple(y * 1e4 for y in yields), carry, dv01))
    return out
