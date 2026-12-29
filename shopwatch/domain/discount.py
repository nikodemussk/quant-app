"""How deep goods are discounted, against the advertised list price and against their own usual price, and for how long."""
import datetime as dt
from dataclasses import dataclass
from statistics import mean, median

ON_SALE = 0.05         # a cut below 5% is noise or rounding
USUAL_DAYS = 90        # the usual price is the item's median over these days, today excluded
USUAL_MINIMUM = 30     # with fewer observed days there is no usual price
ABSURD = 20            # a list price above 20 times the price is an error, not a discount
FEWEST_ITEMS = 5       # below this, a published share or median would give away single prices
LONGEST_GAP = 3        # days without an observation that do not end a sale
LONG_SALE = 28         # days


@dataclass(frozen=True)
class Streak:
    since: dt.date
    last: dt.date

    @property
    def days(self):
        return (self.last - self.since).days + 1


def list_depth(price, list_price):
    """Cut against the advertised list price; None when there is none, or a nonsensical one."""
    if list_price is None or list_price > ABSURD * price:
        return None
    return max(0.0, 1 - price / list_price)


def own_depth(price, currency, past, day):
    """Cut against the item's own median price of the 90 days before `day`. `past` is {date: (price, currency)}."""
    start = day - dt.timedelta(USUAL_DAYS)
    usual = [p for d, (p, c) in past.items() if start <= d < day and c == currency]
    return max(0.0, 1 - price / median(usual)) if len(usual) >= USUAL_MINIMUM else None


def on_sale(depths):
    """By either measure: a list price can be inflated, and a usual price sinks to the sale price after about 45 days."""
    return any(d is not None and d >= ON_SALE - 1e-9 for d in depths)


def extend(streak, selling_low, day):
    if not selling_low:
        return None
    if streak and 0 <= (day - streak.last).days <= LONGEST_GAP + 1:
        return Streak(streak.since, day)
    return Streak(day, day)


def summary(depths):
    """Share of the basket on sale, median depth of what is on sale, and mean depth of everything; None for too few items."""
    known = [d for d in depths if d is not None]
    if len(known) < FEWEST_ITEMS:
        return None
    cut = [d for d in known if on_sale([d])]
    return {"known": len(known), "share": round(len(cut) / len(known), 6), "median_depth": round(median(cut), 6) if cut else 0.0,
            "mean_depth": round(mean(known), 6)}


def persistence(streaks, seen):
    """How long the goods now on sale have been on sale. `seen`: all items observed today."""
    if seen < FEWEST_ITEMS:
        return None
    days = [s.days for s in streaks]
    return {"on_sale": len(days), "median_days": median(days) if days else 0, "share_long": round(sum(d >= LONG_SALE for d in days) / seen, 6)}
