"""Does the leader's last move improve a forecast of the follower's next one? Works from sums, so a day is seven numbers."""
from dataclasses import astuple, dataclass


@dataclass(frozen=True)
class Sums:
    """y = follower's next return, a = leader's last return, b = follower's last return."""
    n: int
    yy: float
    aa: float
    bb: float
    ab: float
    ay: float
    by: float

    def __add__(self, other):
        return Sums(*(x + y for x, y in zip(astuple(self), astuple(other))))


@dataclass(frozen=True)
class Forecast:
    leader: float
    own: float

    def squared_error(self, s):
        p, q = self.leader, self.own
        return s.yy - 2 * p * s.ay - 2 * q * s.by + p * p * s.aa + q * q * s.bb + 2 * p * q * s.ab


def fit(s):
    """(forecast from both moves, forecast from the follower's own move alone), least squares without a constant."""
    det = s.aa * s.bb - s.ab * s.ab
    alone = Forecast(0.0, s.by / s.bb if s.bb else 0.0)
    if det <= 1e-12 * s.aa * s.bb:
        return alone, alone
    return Forecast((s.ay * s.bb - s.by * s.ab) / det, (s.by * s.aa - s.ay * s.ab) / det), alone


def gain(s, both, alone):
    """Share of the squared error that knowing the leader removes, on data not used for the fit. Negative = it hurts."""
    return (alone.squared_error(s) - both.squared_error(s)) / s.yy if s.yy else 0.0
