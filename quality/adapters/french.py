"""Ken French's data library: monthly value-weighted returns of portfolios sorted on one characteristic."""
import io
import os
import re
import zipfile

from .web import cached

FILE = "https://mba.tuck.dartmouth.edu/pages/faculty/ken.french/ftp/{name}_CSV.zip"
FACTORS = "F-F_Research_Data_5_Factors_2x3"
LARGEST = 30_000_000
MISSING = (-99.99, -999.0)


def parse_first_table(text):
    """{column: {(year, month): fraction}} of the first monthly table, which holds the value-weighted returns."""
    header, out = None, {}
    for line in text.splitlines():
        cells = [c.strip() for c in line.split(",")]
        if re.fullmatch(r"\d{6}", cells[0]) and header:
            month = (int(cells[0][:4]), int(cells[0][4:]))
            for name, cell in zip(header, cells[1:]):
                if float(cell) not in MISSING:
                    out[name][month] = float(cell) / 100
        elif out and any(out.values()):
            break
        elif line.startswith(",") and header is None:
            header = cells[1:]
            out = {name: {} for name in header}
    return out


class FrenchLibrary:
    """Sort archive port."""

    def __init__(self, folder):
        self._folder = folder

    def table(self, name):
        body = cached(FILE.format(name=name), os.path.join(self._folder, "french", name + ".zip.gz"))
        with zipfile.ZipFile(io.BytesIO(body)) as z:
            with z.open(z.infolist()[0]) as f:
                return parse_first_table(f.read(LARGEST).decode("latin-1"))

    def factors(self):
        """{"Mkt-RF": .., "RF": ..} and the other factors, by month."""
        return self.table(FACTORS)
