"""A futures curve by position (1 = next to expire) and the return of holding one position through its rolls."""
import datetime as dt
from collections import defaultdict

EXPIRES_ON_DAY_FROM_END = 3  # natural gas: trading ends three business days before the delivery month


def expiry_days(days):
    """Last trading day of each month's expiring contract, from the exchange's own trading days."""
    months = defaultdict(list)
    for d in sorted(days):
        months[d.year, d.month].append(d)
    complete = sorted(months)[:-1]  # the last month may still be running
    return {months[m][-EXPIRES_ON_DAY_FROM_END] for m in complete if len(months[m]) >= EXPIRES_ON_DAY_FROM_END}


def holding_returns(held, following):
    """({date: return}, roll dates) of always holding `held`, moving into it from `following` when a contract expires.

    The day after an expiry every position names a later contract: what was `following` yesterday is `held` today."""
    days = sorted(set(held) & set(following))
    expired = expiry_days(days)
    returns, rolls = {}, set()
    for before, day in zip(days, days[1:]):
        rolled = before in expired
        base = following[before] if rolled else held[before]
        if base > 0 and held[day] > 0 and day - before <= dt.timedelta(10):
            returns[day] = held[day] / base - 1
            if rolled:
                rolls.add(day)
    return returns, rolls
