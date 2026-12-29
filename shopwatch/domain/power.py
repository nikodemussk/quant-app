"""How many quarters and companies the planned test needs, and its verdict. Student's t is integrated here: no tables."""
import math
from dataclasses import dataclass
from statistics import NormalDist, mean, stdev

LEVEL, POWER = 0.05, 0.80
MEMORY = 0.20  # assumed correlation between neighbouring quarters: the same companies come back
STEPS = 400
_PHI = NormalDist().cdf


@dataclass(frozen=True)
class Assumptions:
    link: float               # true mean rank correlation in a quarter, with the expected sign
    link_spread: float = 0.10  # how much the true correlation itself moves from quarter to quarter (sd)
    memory: float = MEMORY


def widening(memory):
    """How much larger the variance of a mean is when neighbours are alike (first-order autocorrelation)."""
    return (1 + memory) / (1 - memory)


def _above(limit, shift, df):
    """P(T > limit) for Student's t with `df` degrees of freedom, shifted by `shift` standard errors (Simpson over the estimated sd)."""
    log_scale = math.log(2) + df / 2 * math.log(df / 2) - math.lgamma(df / 2)
    top = 1 + 9 / math.sqrt(df)
    total = 0.0
    for i in range(1, STEPS + 1):
        s = top * i / STEPS
        density = math.exp(log_scale + (df - 1) * math.log(s) - df * s * s / 2)
        total += (1 if i == STEPS else 4 if i % 2 else 2) * density * _PHI(shift - limit * s)
    return total * top / STEPS / 3


def t_limit(df, level=LEVEL):
    """Two-sided critical value."""
    low, high = 0.0, 700.0
    for _ in range(60):
        middle = (low + high) / 2
        low, high = (middle, high) if _above(middle, 0.0, df) > level / 2 else (low, middle)
    return (low + high) / 2


def power(quarters, companies, a):
    """Chance that the 95% interval of the mean quarterly correlation lies wholly above zero."""
    variance = (1 / (companies - 1) + a.link_spread ** 2) * widening(a.memory) / quarters
    return _above(t_limit(quarters - 1), a.link / math.sqrt(variance), quarters - 1)


def quarters_needed(companies, a, target=POWER, most=200):
    """Fewest quarters that reach the target, or None beyond `most`."""
    low, high = 2, most
    if power(high, companies, a) < target:
        return None
    while high - low > 1:
        middle = (low + high) // 2
        low, high = (low, middle) if power(middle, companies, a) >= target else (middle, high)
    return high


def verdict(quarterly, level=LEVEL):
    """(mean, low, high, words) for one correlation per quarter, signed so that the hypothesis expects a positive number. Widened for
    neighbouring quarters that resemble each other: by the assumed memory, or by the measured one when that is larger."""
    if len(quarterly) < 3:
        raise ValueError("at least three quarters")
    centre = mean(quarterly)
    off = [x - centre for x in quarterly]
    squares = sum(x * x for x in off)
    measured = sum(a * b for a, b in zip(off, off[1:])) / squares if squares else 0.0
    error = stdev(quarterly) * math.sqrt(widening(min(max(measured, MEMORY), 0.9)) / len(quarterly))
    half = t_limit(len(quarterly) - 1, level) * error
    low, high = centre - half, centre + half
    return centre, low, high, "supported" if low > 0 else "refuted" if high < 0 else "not settled"
