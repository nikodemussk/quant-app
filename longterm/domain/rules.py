"""Trading rules: each turns what is known on a day into a view between -1 (short) and +1 (long)."""
from dataclasses import dataclass


def clamp(x, low=-1.0, high=1.0):
    return max(low, min(high, x))


@dataclass(frozen=True)
class WeatherRule:
    """Direction +1: demand above normal is not yet fully in the price. -1: the market has overreacted to it."""
    days: int
    direction: int

    @property
    def name(self):
        return f"weather {self.days}d {'follow' if self.direction > 0 else 'fade'}"

    def view(self, today, weather, _past_returns):
        score = weather.score(today, self.days)
        return None if score is None else self.direction * clamp(score)


@dataclass(frozen=True)
class TrendRule:
    """Follows the price itself: the comparison any weather rule has to beat."""
    days: int = 252

    @property
    def name(self):
        return f"trend {self.days}d"

    def view(self, _today, _weather, past_returns):
        if len(past_returns) < self.days:
            return None
        growth = 1.0
        for r in past_returns[-self.days:]:
            growth *= 1 + r
        return 1.0 if growth > 1 else -1.0


@dataclass(frozen=True)
class AlwaysLong:
    name: str = "always long"

    def view(self, _today, _weather, _past_returns):
        return 1.0
