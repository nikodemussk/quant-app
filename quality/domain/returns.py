"""An approximate yearly return from what companies report about themselves, and assumptions for those that vanished."""
import math
from dataclasses import dataclass
from typing import Optional

LIKELY = 1.4           # a change in shares beyond this factor in a year is a split, unless two sources agree
AGREE = 0.2            # how far two sources may differ (in logs) and still agree
SUSPECT = (0.1, 5.0)   # value ratios outside this are checked for a wrong scale, then capped
SCALES = (1e3, 1e6, 1e-3, 1e-6)
MOST_DIVIDENDS = 0.15  # of the float; more is a reporting problem or a break-up


def share_growth(balance, average):
    """Factor by which the share count really grew. Each argument is a ratio of counts a year apart, or None.

    A split shows in the balance-sheet counts in the year it happens, but in the averages (restated later) in another year.
    So the source closer to no change is right, and a jump is believed only if both report it.
    """
    found = [g for g in (balance, average) if g is not None and g > 0]
    if not found:
        return 1.0
    best = min(found, key=lambda g: abs(math.log(g)))
    if abs(math.log(best)) <= math.log(LIKELY):
        return best
    return best if len(found) == 2 and abs(math.log(found[0] / found[1])) <= AGREE else 1.0


def value_ratio(start, end, growth):
    """Price after a year over price before, with wrong scales mended and the rest capped."""
    r = end / start / growth
    low, high = SUSPECT
    if not low <= r <= high:
        r = next((r * k for k in SCALES if 1 / high <= r * k <= high), r)
    return min(r, high)


def yearly_return(start, end, balance, average, dividends):
    """Float at both ends, two ratios of share counts, and the dollars of dividends of the year."""
    paid = min(max(dividends, 0.0) / start, MOST_DIVIDENDS)
    return value_ratio(start, end, share_growth(balance, average)) - 1 + paid


# Why a company has no readable return
ACQUIRED, FAILED, UNCLEAR, AFTERWARDS, UNREPORTED = "acquired", "failed", "left, unclear why", "left after the year", "not reported"
LEFT_IN_YEAR = (ACQUIRED, FAILED, UNCLEAR)


@dataclass(frozen=True)
class Assumption:
    """What vanished companies earned. Numbers in `over` are added to the average of all readable companies of that year."""
    name: str
    over: dict
    fixed: dict
    long_loss: Optional[float] = None   # return of everything held long that left within the year
    short_gain: Optional[float] = None  # return of everything held short that left within the year
    dropped: bool = False               # leave them out, as a careless study would

    def value(self, reason, average, held_long):
        if reason in LEFT_IN_YEAR:
            if self.dropped:
                return None
            forced = self.long_loss if held_long else self.short_gain
            if forced is not None:
                return forced
        return self.fixed[reason] if reason in self.fixed else average + self.over.get(reason, 0.0)


CENTRAL = Assumption("central", {ACQUIRED: 0.25}, {FAILED: -0.90, UNCLEAR: -0.30})
HARSH_LONG = Assumption("harsh for longs", CENTRAL.over, CENTRAL.fixed, long_loss=-0.50)
HARSH_SHORT = Assumption("harsh for shorts", CENTRAL.over, CENTRAL.fixed, short_gain=0.50)
DROPPED = Assumption("vanished left out", CENTRAL.over, CENTRAL.fixed, dropped=True)
ASSUMPTIONS = (CENTRAL, HARSH_LONG, HARSH_SHORT, DROPPED)
