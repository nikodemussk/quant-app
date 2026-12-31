"""The published history, which can only grow, and the working file, which forgets.

`history.jsonl`: daily figures and basket lists, each line carrying the hash of the line before it. Changing, removing or inserting a line breaks the chain.
Cutting lines off the end does not: note the head hash that `report` prints somewhere else. It guards against fooling yourself, not against someone
determined to rewrite the whole file.
`working.json`: single prices until their retention ends, streaks and shops to stay away from. Replaced as a whole, readable by its owner only."""
import contextlib
import datetime as dt
import hashlib
import json
import os

from ..domain.discount import LONGEST_GAP, Streak

START = "0" * 64


class Broken(Exception):
    pass


def digest(entry):
    return hashlib.sha256(json.dumps(entry, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


class History:
    def __init__(self, path, clock=lambda: dt.datetime.now(dt.timezone.utc)):
        self._path, self._clock, self.entries = path, clock, []
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                for n, line in enumerate(f, 1):
                    self.entries.append(self._checked(line, n))

    def _checked(self, line, n):
        try:
            entry = json.loads(line)
            found = entry.pop("hash")
            good = line.endswith("\n") and entry["prev"] == self.head and entry["n"] == n and digest(entry) == found
        except (ValueError, KeyError, TypeError, AttributeError):
            good = False
        if not good:
            raise Broken(f"REFUSED: line {n} of the history breaks the hash chain: it was edited or cut off")
        return {**entry, "hash": found}

    @property
    def head(self):
        return self.entries[-1]["hash"] if self.entries else START

    def append(self, records):
        """All records in one write, so that a source's day is there completely or not at all."""
        utc, new, prev = self._clock().strftime("%Y-%m-%dT%H:%M:%SZ"), [], self.head
        for r in records:
            entry = {"n": len(self.entries) + len(new) + 1, "utc": utc, **r, "prev": prev}
            prev = digest(entry)
            new.append({**entry, "hash": prev})
        os.makedirs(os.path.dirname(self._path), exist_ok=True)
        with open(self._path, "a", encoding="utf-8") as f:
            f.write("".join(json.dumps(e) + "\n" for e in new))
            f.flush()
            os.fsync(f.fileno())
        self.entries += new


class WorkingFile:
    """`keep(source, item)` gives the hours a single price may be kept."""

    def __init__(self, path, keep):
        self._path, self._keep = path, keep
        self._data = {"prices": {}, "streaks": {}, "tried": {}, "away": {}}
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                self._data |= json.load(f)

    @property
    def away(self):
        return self._data["away"]

    def erase_expired(self, now):
        """Prices past their retention, and streaks that can no longer continue."""
        for source, items in self._data["prices"].items():
            for name in list(items):
                hours = dt.timedelta(hours=self._keep(source, tuple(name.split(" "))))
                items[name] = [x for x in items[name] if now - dt.datetime.fromisoformat(x[0]) < hours]
                if not items[name]:
                    del items[name]
        for source, items in self._data["streaks"].items():
            self._data["streaks"][source] = {k: s for k, s in items.items() if (now.date() - dt.date.fromisoformat(s[1])).days <= LONGEST_GAP + 1}

    def remember(self, source, item, now, offer):
        kept = self._data["prices"].setdefault(source, {}).setdefault(" ".join(item), [])
        kept[:] = [x for x in kept if x[0][:10] != now.date().isoformat()] + [[now.isoformat(timespec="seconds"), offer.price, offer.currency]]

    def prices(self, source, item):
        return {dt.date.fromisoformat(t[:10]): (p, c) for t, p, c in self._data["prices"].get(source, {}).get(" ".join(item), [])}

    def streaks(self, source):
        return {tuple(k.split(" ")): Streak(*map(dt.date.fromisoformat, s)) for k, s in self._data["streaks"].get(source, {}).items()}

    def set_streak(self, source, item, streak):
        items = self._data["streaks"].setdefault(source, {})
        if streak:
            items[" ".join(item)] = [streak.since.isoformat(), streak.last.isoformat()]
        else:
            items.pop(" ".join(item), None)

    def tried(self, source):
        day = self._data["tried"].get(source)
        return dt.date.fromisoformat(day) if day else None

    def mark_tried(self, source, day):
        self._data["tried"][source] = day.isoformat()

    def save(self):
        os.makedirs(os.path.dirname(self._path), exist_ok=True)
        with open(os.open(self._path + ".tmp", os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), "w", encoding="utf-8") as f:
            json.dump(self._data, f)
        os.replace(self._path + ".tmp", self._path)


@contextlib.contextmanager
def only_one(path):
    """One collector at a time: two would fork the chain and halve the waiting times. The system drops the lock when the process ends."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "a+b") as f:
        try:
            if os.name == "nt":
                import msvcrt
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise Broken("another collector is running") from None
        yield
