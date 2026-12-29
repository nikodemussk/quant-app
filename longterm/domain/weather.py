"""Degree days, what is normal for a date, and how far the weather departs from it."""
import datetime as dt
import math
from collections import defaultdict

COMFORT_F = 65.0
MIN_WEIGHT_REPORTING = 0.7
CLIMATE_YEARS, CLIMATE_HALF_WINDOW = 10, 7
SCALE_DAYS = 3 * 365


def degree_days(max_f, min_f):
    """Heating plus cooling need of one day: either way people burn gas, at home or in a power station."""
    return abs((max_f + min_f) / 2 - COMFORT_F)


def national_demand(by_centre, people):
    """{date: people-weighted degree days}, for the days on which enough of the population is covered."""
    total = sum(people.values())
    need, weight = defaultdict(float), defaultdict(float)
    for centre, days in by_centre.items():
        for day, value in days.items():
            need[day] += people[centre] * value
            weight[day] += people[centre]
    return {d: need[d] / weight[d] for d in sorted(need) if weight[d] >= MIN_WEIGHT_REPORTING * total}


def _same_date(day, year):
    return dt.date(year, day.month, 28 if (day.month, day.day) == (2, 29) else day.day)


def normal(demand, day):
    """Average demand around this date in the ten years before, or None without most of them."""
    values = []
    for year in range(day.year - CLIMATE_YEARS, day.year):
        centre = _same_date(day, year)
        for offset in range(-CLIMATE_HALF_WINDOW, CLIMATE_HALF_WINDOW + 1):
            other = centre + dt.timedelta(offset)
            if other in demand and other < day:
                values.append(demand[other])
    enough = 0.8 * CLIMATE_YEARS * (2 * CLIMATE_HALF_WINDOW + 1)
    return sum(values) / len(values) if len(values) >= enough else None


def surprises(demand):
    """{date: demand less normal}. Uses earlier years only, so each value could have been computed on its day."""
    out = {}
    for day, value in demand.items():
        usual = normal(demand, day)
        if usual is not None:
            out[day] = value - usual
    return out


class WeatherView:
    """What could be known about recent weather on a given day."""

    def __init__(self, surprise_by_day, publication_lag_days=2):
        self._surprise = surprise_by_day
        self._lag = dt.timedelta(publication_lag_days)
        self._means = {}

    def _mean(self, last_day, days):
        key = (last_day, days)
        if key not in self._means:
            values = [self._surprise[d] for i in range(days) if (d := last_day - dt.timedelta(i)) in self._surprise]
            self._means[key] = sum(values) / len(values) if len(values) >= 0.8 * days else None
        return self._means[key]

    def score(self, today, days):
        """Mean surprise of the last `days` published days, in standard deviations of the three years before; or None."""
        last = today - self._lag
        now = self._mean(last, days)
        past = [m for i in range(days, SCALE_DAYS, 7) if (m := self._mean(last - dt.timedelta(i), days)) is not None]
        if now is None or len(past) < 50:
            return None
        spread = math.sqrt(sum(x * x for x in past) / len(past))
        return now / spread if spread > 0 else None
