"""Daily temperatures from NOAA's public station archive (GHCN-Daily on Amazon's open data)."""
import csv
import datetime as dt
import os
import urllib.request

from ..domain.geography import DemandCentre, Location, Station, nearest_station
from ..domain.weather import degree_days, national_demand

BASE = "https://noaa-ghcn-pds.s3.amazonaws.com/"
FIRST_YEAR = 1986  # ten years of climate before the first trade
VALUE, QUALITY = 3, 5  # columns: id, date, element, tenths of a degree C, measurement flag, quality flag, source, time


def download(url, path):
    """Fetches once; a file appears only when it is complete."""
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with urllib.request.urlopen(url, timeout=120) as r:
            body = r.read()
        with open(path + ".tmp", "wb") as f:
            f.write(body)
        os.replace(path + ".tmp", path)
    return path


def load_centres(path):
    with open(path, newline="", encoding="utf-8") as f:
        return [DemandCentre(r["name"], Location(float(r["latitude"]), float(r["longitude"])), float(r["people"])) for r in csv.DictReader(f)]


def parse_inventory(lines):
    """US stations with both daily extremes; fixed columns: id, latitude, longitude, element, first and last year."""
    years, places = {}, {}
    for line in lines:
        element = line[31:35]
        if not line.startswith("US") or element not in ("TMAX", "TMIN"):
            continue
        sid = line[:11]
        places[sid] = Location(float(line[12:20]), float(line[21:30]))
        years.setdefault(sid, {})[element] = (int(line[36:40]), int(line[41:45]))
    return [Station(s, places[s], max(y[0] for y in e.values()), min(y[1] for y in e.values())) for s, e in years.items() if len(e) == 2]


def parse_station(lines):
    """{date: degree days} from the rows that passed NOAA's quality checks."""
    extremes = {}
    for row in csv.reader(lines):
        if row[2] in ("TMAX", "TMIN") and not row[QUALITY] and row[1] >= str(FIRST_YEAR):
            extremes.setdefault(row[1], {})[row[2]] = int(row[VALUE]) / 10 * 9 / 5 + 32
    return {dt.date(int(d[:4]), int(d[4:6]), int(d[6:])): degree_days(t["TMAX"], t["TMIN"]) for d, t in extremes.items() if len(t) == 2}


class NoaaWeather:
    """Weather archive port: the best station for every demand centre."""

    def __init__(self, folder, centres, last_year):
        self._folder, self._centres, self._last_year = folder, centres, last_year

    def stations(self):
        with open(download(BASE + "ghcnd-inventory.txt", os.path.join(self._folder, "ghcnd-inventory.txt")), encoding="ascii") as f:
            known = parse_inventory(f)
        return {c: s for c in self._centres if (s := nearest_station(c, known, FIRST_YEAR, self._last_year))}

    def demand(self):
        by_centre = {}
        for centre, station in self.stations().items():
            path = download(f"{BASE}csv/by_station/{station.id}.csv", os.path.join(self._folder, station.id + ".csv"))
            with open(path, newline="", encoding="utf-8") as f:
                by_centre[centre.name] = parse_station(f)
        return national_demand(by_centre, {c.name: c.people for c in self._centres})
