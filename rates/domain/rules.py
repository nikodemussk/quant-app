"""Trading rules. Each turns the days known so far into a view: a direction in DV01 per tenor, and a conviction from 0 to 1."""
import math
from dataclasses import dataclass

from .market import TENORS

LOOKBACK = 252  # the most days any rule needs


@dataclass(frozen=True)
class View:
    direction: tuple
    conviction: float = 1.0


def sign(x):
    return (x > 0) - (x < 0)


def legs(**weights):
    """legs(y2=1, y10=-1) is a 2s10s steepener."""
    return tuple(float(weights.get(f"y{t}", 0)) for t in TENORS)


@dataclass(frozen=True)
class Trend:
    days: int

    @property
    def name(self):
        return f"trend {self.days}d"

    def view(self, known):
        if len(known) < self.days:
            return None
        recent = known[-self.days:]
        return View(tuple(sign(sum(d.returns[i] for d in recent)) / len(TENORS) for i in range(len(TENORS))))


@dataclass(frozen=True)
class Carry:
    name: str = "carry"

    def view(self, known):
        return View(tuple(sign(c) / len(TENORS) for c in known[-1].carry))


@dataclass(frozen=True)
class CurveCarry:
    """Equal and opposite DV01 in two tenors: long the one that carries more per unit of risk."""
    short_end: int
    long_end: int

    @property
    def name(self):
        return f"curve carry {self.short_end}s{self.long_end}s"

    def view(self, known):
        a, b = TENORS.index(self.short_end), TENORS.index(self.long_end)
        side = float(sign(known[-1].carry[a] - known[-1].carry[b]))
        return View(tuple(side * ((i == a) - (i == b)) for i in range(len(TENORS))))


@dataclass(frozen=True)
class Butterfly:
    """Buys the middle of the curve when its yield is high against the wings, compared with the last year."""
    left: int
    body: int
    right: int
    days: int = 252

    @property
    def name(self):
        return f"butterfly {self.left}-{self.body}-{self.right}"

    def view(self, known):
        if len(known) < self.days:
            return None
        left, body, right = (TENORS.index(t) for t in (self.left, self.body, self.right))
        gaps = [d.yields[body] - (d.yields[left] + d.yields[right]) / 2 for d in known[-self.days:]]
        mean = sum(gaps) / len(gaps)
        spread = math.sqrt(sum((g - mean) ** 2 for g in gaps) / len(gaps))
        if spread == 0:
            return None
        z = (gaps[-1] - mean) / spread
        shape = tuple(sign(z) * ((i == body) - 0.5 * (i in (left, right))) for i in range(len(TENORS)))
        return View(shape, min(1.0, abs(z) / 2))


@dataclass(frozen=True)
class Average:
    name: str
    parts: tuple

    def view(self, known):
        views = [p.view(known) for p in self.parts]
        if None in views:
            return None
        return View(tuple(sum(v.direction[i] for v in views) / len(views) for i in range(len(TENORS))))


@dataclass(frozen=True)
class Fixed:
    """Always the same direction: what a rule must beat."""
    name: str
    direction: tuple

    def view(self, _known):
        return View(self.direction)


CANDIDATES = (Trend(252), Trend(63), Carry(), CurveCarry(2, 10), CurveCarry(5, 30), Butterfly(2, 5, 10), Butterfly(5, 10, 30),
              Average("trend and carry", (Trend(252), Carry())))
ALWAYS_LONG = Fixed("always long", (0.25,) * 4)
STEEPENER = Fixed("always 2s10s steepener", legs(y2=1, y10=-1))
