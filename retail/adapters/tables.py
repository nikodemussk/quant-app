"""Price indices from FRED and industry returns from Ken French's library. Each file is fetched once."""
import csv
import io
import os
import urllib.request
import zipfile

from ..domain.prices import month

FRED = "https://fred.stlouisfed.org/graph/fredgraph.csv?id={name}"
FRENCH = "https://mba.tuck.dartmouth.edu/pages/faculty/ken.french/ftp/{name}.zip"
MOST_BYTES = 50_000_000


def download(url, path):
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with urllib.request.urlopen(url, timeout=120) as r:
            body = r.read(MOST_BYTES + 1)
        if len(body) > MOST_BYTES:
            raise ValueError("answer too large: " + url)
        with open(path + ".tmp", "wb") as f:
            f.write(body)
        os.replace(path + ".tmp", path)
    return path


def parse_index(lines):
    """{month: level} from FRED's two columns; missing months are empty."""
    rows = csv.reader(lines)
    next(rows)
    return {month(int(d[:4]), int(d[5:7])): float(v) for d, v in rows if v not in ("", ".")}


def parse_returns(text, columns):
    """{column: {month: %}} from the first monthly table of a library file (value-weighted in the industry file)."""
    lines = iter(text.splitlines())
    header = next(line for line in lines if line.startswith(",") and all(c in [x.strip() for x in line.split(",")] for c in columns))
    where = {c: [x.strip() for x in header.split(",")].index(c) for c in columns}
    out = {c: {} for c in columns}
    for line in lines:
        cells = [x.strip() for x in line.split(",")]
        if len(cells[0]) != 6 or not cells[0].isdigit():
            break
        for c, i in where.items():
            if float(cells[i]) > -99:
                out[c][month(int(cells[0][:4]), int(cells[0][4:]))] = float(cells[i])
    return out


class PriceIndices:
    """Price archive port."""

    def __init__(self, folder):
        self._folder = folder

    def index(self, name):
        with open(download(FRED.format(name=name), os.path.join(self._folder, "fred", name + ".csv")), encoding="utf-8") as f:
            return parse_index(f)


class FrenchLibrary:
    """Return archive port."""

    def __init__(self, folder):
        self._folder = folder

    def _table(self, name, columns):
        with zipfile.ZipFile(download(FRENCH.format(name=name), os.path.join(self._folder, "french", name + ".zip"))) as z:
            inside = z.infolist()[0]
            if inside.file_size > MOST_BYTES:
                raise ValueError("file too large: " + name)
            with z.open(inside) as f:
                return parse_returns(io.TextIOWrapper(f, encoding="latin-1").read(), columns)

    def industries(self, names):
        return self._table("49_Industry_Portfolios_CSV", names)

    def market(self):
        factors = self._table("F-F_Research_Data_Factors_CSV", ("Mkt-RF", "RF"))
        return {m: r + factors["RF"][m] for m, r in factors["Mkt-RF"].items()}
