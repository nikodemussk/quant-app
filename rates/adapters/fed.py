"""The Federal Reserve's fitted curve, and yields and the funds rate from FRED."""
import csv
import datetime as dt
import os
import urllib.request

from ..domain.curve import Curve

CURVE = "https://www.federalreserve.gov/data/yield-curve-tables/feds200628.csv"
SERIES = "https://fred.stlouisfed.org/graph/fredgraph.csv?id={name}"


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


def parse_curves(lines):
    """{date: Curve} for days with a 30-year yield. The table starts after a few lines of notes."""
    lines = iter(lines)
    header = next(line for line in lines if line.startswith("Date,"))
    out = {}
    for row in csv.DictReader(lines, fieldnames=header.strip().split(",")):
        if row["SVENY30"] not in ("NA", "", None):
            betas = (float(row[f"BETA{i}"]) / 100 for i in range(4))
            out[dt.date.fromisoformat(row["Date"])] = Curve(*betas, float(row["TAU1"]), float(row["TAU2"]))
    return out


def parse_series(lines):
    """{date: fraction} from FRED's two columns, date and percent; missing days are empty."""
    rows = csv.reader(lines)
    next(rows)
    return {dt.date.fromisoformat(d): float(v) / 100 for d, v in rows if v not in ("", ".")}


class FedCurves:
    """Curve archive port."""

    def __init__(self, folder):
        self._folder = folder

    def curves(self):
        with open(download(CURVE, os.path.join(self._folder, "feds200628.csv")), encoding="utf-8") as f:
            return parse_curves(f)


class FredRates:
    """Rate archive port."""

    def __init__(self, folder):
        self._folder = folder

    def _series(self, name):
        with open(download(SERIES.format(name=name), os.path.join(self._folder, name + ".csv")), encoding="utf-8") as f:
            return parse_series(f)

    def funds_rate(self):
        return self._series("DFF")

    def par_yields(self, years):
        return self._series(f"DGS{years}")
