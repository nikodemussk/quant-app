"""Series from FRED, Federal Reserve Bank of St. Louis: latest vintage only, no key needed."""
import csv
import datetime as dt
import io
import os
import time
import urllib.error
import urllib.request

PAGE = "https://fred.stlouisfed.org/graph/fredgraph.csv?id={name}"
PAUSE = 30  # seconds before the only second attempt


def parse(text):
    """{date: value}; FRED leaves missing values empty or writes a dot."""
    rows = list(csv.reader(io.StringIO(text)))
    if not rows or len(rows[0]) != 2 or "date" not in rows[0][0].lower():
        raise ValueError("this is not a FRED series")
    return {dt.date.fromisoformat(d): float(v) for d, v in rows[1:] if v not in ("", ".")}


class Fred:
    """Series archive port. A series already on disk is not downloaded again."""

    def __init__(self, folder):
        self._folder = folder

    def series(self, name):
        path = os.path.join(self._folder, name + ".csv")
        if not os.path.exists(path):
            text = self._download(PAGE.format(name=name))
            parse(text)
            os.makedirs(self._folder, exist_ok=True)
            with open(path + ".part", "w", encoding="utf-8") as f:
                f.write(text)
            os.replace(path + ".part", path)
        with open(path, encoding="utf-8") as f:
            return parse(f.read())

    @staticmethod
    def _download(url):
        for attempt in (1, 2):
            try:
                with urllib.request.urlopen(url, timeout=40) as r:
                    return r.read().decode("utf-8")
            except (urllib.error.URLError, OSError):
                if attempt == 2:
                    raise
                time.sleep(PAUSE)
