"""Published rates from the St. Louis Fed's FRED, kept in a folder that git ignores."""
import csv
import datetime as dt
import os
import time
import urllib.error
import urllib.request

ADDRESS = "https://fred.stlouisfed.org/graph/fredgraph.csv?id={name}"


def parse(text):
    """{date: rate as a fraction}. FRED leaves holidays empty, or marks them with a point."""
    rows = list(csv.reader(text.splitlines()))
    if not rows or len(rows[0]) != 2 or "date" not in rows[0][0].lower():
        raise ValueError("not a FRED file")
    return {dt.date.fromisoformat(day): float(value) / 100 for day, value in rows[1:] if value not in ("", ".")}


def download(address, path):
    """Fetch once, and once more after 30 seconds. A refusal after that is final."""
    for attempt in (1, 2):
        try:
            with urllib.request.urlopen(address, timeout=60) as answer:
                text = answer.read().decode("utf-8")
            parse(text)
            break
        except (urllib.error.URLError, TimeoutError):
            if attempt == 2:
                raise
            time.sleep(30)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".tmp", "w", encoding="utf-8") as f:
        f.write(text)
    os.replace(path + ".tmp", path)


class FredRates:
    """Rate archive port. A cached file is used as it is; `refresh` fetches again."""

    def __init__(self, folder, refresh=False):
        self._folder, self._refresh, self._read = folder, refresh, {}

    def series(self, name):
        if name not in self._read:
            path = os.path.join(self._folder, name + ".csv")
            if self._refresh or not os.path.exists(path):
                download(ADDRESS.format(name=name), path)
            with open(path, encoding="utf-8") as f:
                self._read[name] = parse(f.read())
        return self._read[name]
