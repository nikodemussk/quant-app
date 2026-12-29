"""Where demand is: places, and the weather station that speaks for each."""
import math
from dataclasses import dataclass

EARTH_RADIUS_KM = 6371.0


@dataclass(frozen=True)
class Location:
    latitude: float
    longitude: float

    def distance_km(self, other):
        a1, a2 = math.radians(self.latitude), math.radians(other.latitude)
        half_dlat, half_dlon = (a2 - a1) / 2, math.radians(other.longitude - self.longitude) / 2
        h = math.sin(half_dlat) ** 2 + math.cos(a1) * math.cos(a2) * math.sin(half_dlon) ** 2
        return 2 * EARTH_RADIUS_KM * math.asin(math.sqrt(h))


@dataclass(frozen=True)
class DemandCentre:
    name: str
    location: Location
    people: float


@dataclass(frozen=True)
class Station:
    id: str
    location: Location
    first_year: int
    last_year: int

    def covers(self, first_year, last_year):
        return self.first_year <= first_year and self.last_year >= last_year


def nearest_station(centre, stations, first_year, last_year, within_km=50.0):
    """The closest station with a long enough record, or None."""
    near = [(centre.location.distance_km(s.location), s.id, s) for s in stations if s.covers(first_year, last_year)]
    distance, _, station = min(near, default=(math.inf, "", None))
    return station if distance <= within_km else None
