"""Runs apps/etf_quotes on the recorded days and reads what it prints. Results are kept in a folder, so a second look costs nothing."""
import os
import subprocess
from concurrent.futures import ThreadPoolExecutor

from ..application.ports import DayOfTrading, DayResults, Quotes, Resting
from ..domain.information import Sums
from ..domain.study import HORIZONS_MS, LATENCIES_US, PAIRS, PULLS, SETTINGS, Pair, Pull, Setting


def _list(values):
    return ",".join(f"{v:g}" for v in sorted(set(values)))


def pairs_argument(pairs):
    return ",".join(f"{p.leader}:{p.follower}:{p.beta:g}" for p in pairs)


STUDY = ["--pairs", pairs_argument(PAIRS), "--windows-ms", _list(s.window_ms for s in SETTINGS), "--margins", _list(s.margin for s in SETTINGS),
         "--holds-s", _list(s.hold_s for s in SETTINGS), "--latencies-us", _list(LATENCIES_US), "--horizons-ms", _list(HORIZONS_MS),
         "--ticks", _list(p.ticks for p in PULLS), "--pull-windows-ms", _list(p.window_ms for p in PULLS)]


def run_engine(binary, folder, arguments):
    p = subprocess.run((["nice", "-n", "10"] if os.name == "posix" else []) + [binary, folder, *arguments], capture_output=True, text=True, check=False)
    if p.returncode:
        raise RuntimeError(f"{os.path.basename(folder)}: {p.stderr.strip()[-300:]}")
    return p.stdout


def parse(text, pairs=PAIRS):
    by_name = {(p.leader, p.follower): p for p in pairs}
    r = DayResults()
    for line in text.splitlines():
        kind, *c = line.split(",")
        if kind == "S":
            r.quotes[c[0]] = Quotes(c[1], *map(float, c[3:7]))
        elif kind == "A":
            gross, at_mid, fees = map(float, c[7:10])
            shares, forced, attempts, trips = map(int, c[10:14])
            r.trading[by_name[c[0], c[1]], Setting(int(c[2]), int(c[3]), int(c[4]), c[5]), int(c[6])] = DayOfTrading(
                gross - fees, at_mid, at_mid - gross, fees, trips, attempts, shares, forced)
        elif kind == "P":
            r.prediction[c[0], c[1], int(c[2])] = Sums(int(c[3]), *map(float, c[4:10]))
        elif kind == "M":
            ticks = float(c[3])
            r.resting[by_name[c[0], c[1]], Pull(int(c[2]), ticks) if ticks else None] = Resting(int(c[4]), float(c[5]))
    return r


class RecordedDays:
    def __init__(self, binary, data, cache):
        self.binary, self.data, self.cache = binary, data, cache

    def days(self):
        return sorted(d for d in os.listdir(self.data) if len(d) == 8 and d.isdigit())

    def _file(self, day):
        return os.path.join(self.cache, day + ".csv")

    def compute(self, jobs):
        """Run the days that have no result yet, a few at a time."""
        os.makedirs(self.cache, exist_ok=True)

        def one(day):
            text = run_engine(self.binary, os.path.join(self.data, day), STUDY)
            with open(self._file(day) + ".part", "w", encoding="utf-8") as f:
                f.write(text)
            os.replace(self._file(day) + ".part", self._file(day))
        with ThreadPoolExecutor(jobs) as pool:
            list(pool.map(one, [d for d in self.days() if not os.path.exists(self._file(d))]))

    def results(self, day) -> DayResults:
        with open(self._file(day), encoding="utf-8") as f:
            return parse(f.read())
