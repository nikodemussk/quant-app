"""Makes the DBN test files in this folder with Databento's own encoder, so that the C++ reader is checked against
somebody else's idea of the format. All data is invented. Only needed to change the files, not to run the tests:

  pip install --target DIR databento-dbn && PYTHONPATH=DIR python3 tests/fixtures/make_dbn_fixtures.py
  PYTHONPATH=DIR python3 tests/fixtures/make_dbn_fixtures.py --check FILE.dbn     (decode any file with the same package)

mbo_v1/v2/v3.dbn   the same short scenario in each version of the format; mbo_v3_ts_out.dbn has send times appended
mbo_random.dbn     about a thousand random but consistent records
mbo_random.txt     the book after each event of it, kept by the plain rules (A adds, C subtracts, M sets, R clears, T and
                   F change nothing): time, best bid and size, best ask and size, all bid size, all ask size
"""
import datetime as dt
import pathlib
import random
import sys

import databento_dbn as dbn

HERE = pathlib.Path(__file__).resolve().parent
MIDNIGHT = int(dt.datetime(2026, 1, 6, 5, tzinfo=dt.timezone.utc).timestamp()) * 10**9  # New York midnight
SEC, TICK, LAST, SNAP = 10**9, 15_625_000, 128, 32 | 8
UNDEF = 2**63 - 1


class Interval:
    def __init__(self, start_date, end_date, symbol):
        self.start_date, self.end_date, self.symbol = start_date, end_date, symbol


class Mapping:
    def __init__(self, raw_symbol, intervals):
        self.raw_symbol, self.intervals = raw_symbol, intervals


def metadata(version, ts_out=False):
    day = lambda symbol: [Interval(dt.date(2026, 1, 6), dt.date(2026, 1, 7), symbol)]
    return bytes(dbn.Metadata(
        dataset="GLBX.MDP3", start=MIDNIGHT - 5 * 3600 * SEC, end=MIDNIGHT + 19 * 3600 * SEC, version=version, ts_out=ts_out,
        stype_in=dbn.SType.RAW_SYMBOL, stype_out=dbn.SType.INSTRUMENT_ID, schema=dbn.Schema.MBO,
        symbols=["ZNH6", "ZNM6", "ZNH6-ZNM6"], not_found=["ZNX6"],
        mappings=[Mapping("ZNH6", day("42")), Mapping("ZNM6", day("43")), Mapping("ZNH6-ZNM6", day("44"))]))


def record(action, side, ticks, size, order, at, flags=0, instrument=42, recv=None, ts_out=None):
    extra = {} if ts_out is None else {"ts_out": ts_out}
    return dbn.MBOMsg(publisher_id=1, instrument_id=instrument, ts_event=MIDNIGHT + at, order_id=order,
                      price=UNDEF if ticks is None else ticks * TICK, size=size, action=dbn.Action(action), side=dbn.Side(side),
                      ts_recv=MIDNIGHT + (at + 1000 if recv is None else recv), flags=flags, channel_id=0, ts_in_delta=1, sequence=7, **extra)


def scenario(ts_out=None):
    """Every kind of record once. 110 points are 7040 ticks. tests/futures_tests.cpp spells out what must come of it."""
    r = lambda *a, **k: record(*a, ts_out=ts_out, **k)
    ago, start = -30 * 86400 * SEC, -5 * 3600 * SEC
    t = 9 * 3600 * SEC
    return [
        r("R", "N", None, 0, 0, start, SNAP, recv=start),
        r("A", "B", 7040, 10, 101, ago, SNAP, recv=start),
        r("A", "B", 7040, 20, 102, ago + 5, SNAP, recv=start),
        r("A", "A", 7041, 15, 103, ago + 9, SNAP | LAST, recv=start),
        r("A", "B", 7039, 7, 104, t, LAST),
        r("A", "B", 7040, 5, 900, t, LAST, instrument=43),  # another contract
        # A seller takes 14 at 110: 10 from order 101, 4 from 102. One order goes, the other shrinks.
        r("T", "A", 7040, 14, 0, t + 1),
        r("F", "B", 7040, 10, 101, t + 1),
        r("F", "B", 7040, 4, 102, t + 1),
        r("C", "B", 7040, 10, 101, t + 1),
        r("M", "B", 7040, 16, 102, t + 1, LAST),
        # A buyer takes 6 at 110-005: 5 from order 103, 1 from an implied order.
        r("T", "B", 7041, 6, 0, t + 2),
        r("F", "A", 7041, 5, 103, t + 2),
        r("C", "A", 7041, 5, 103, t + 2, LAST),
        r("M", "B", 7040, 12, 102, t + 3, LAST),   # smaller: keeps its place
        r("M", "B", 7040, 13, 102, t + 4, LAST),   # larger: to the back
        r("M", "B", 7039, 13, 102, t + 5, LAST),   # another price
        r("C", "B", 7039, 3, 102, t + 6, LAST),    # part of it cancelled
        r("T", "N", 7041, 2, 0, t + 7, LAST),      # implied against implied
        r("N", "N", None, 0, 0, t + 8, LAST),
    ]


def random_day(rng, events):
    """Random records and the book the plain rules give after each event."""
    book, records, lines = {}, [], []
    at, next_id = -5 * 3600 * SEC, 1
    pick = lambda side: rng.choice([i for i, o in book.items() if o[0] == side] or [None])

    def new_order(flags=0):
        nonlocal next_id
        side = rng.choice("BA")
        ticks = 7040 - rng.randint(0, 5) if side == "B" else 7041 + rng.randint(0, 5)
        size = rng.randint(1, 40)
        book[next_id] = [side, ticks, size]
        event.append(["A", side, ticks, size, next_id, flags])
        next_id += 1

    for n in range(events):
        event = []
        at += rng.randint(1, 20 * SEC)
        kind = rng.random()
        if n == 0 or kind < 0.003:
            book.clear()
            event.append(["R", "N", None, 0, 0, SNAP])
            for _ in range(rng.randint(0, 30)):
                new_order(SNAP)
        elif kind < 0.45 or len(book) < 6:
            new_order()
        elif kind < 0.6:
            i = rng.choice(list(book))
            side, ticks, size = book[i]
            cut = size if rng.random() < 0.7 else rng.randint(1, size)
            event.append(["C", side, ticks, cut, i, 0])
            book[i][2] -= cut
        elif kind < 0.75:
            i = rng.choice(list(book))
            side, ticks, size = book[i]
            if rng.random() < 0.5:
                ticks += rng.randint(-1, 0) if side == "B" else rng.randint(0, 1)
            book[i] = [side, ticks, rng.randint(1, 50)]
            event.append(["M", side, ticks, book[i][2], i, 0])
        else:
            resting = rng.choice("BA")
            after, traded = [], 0
            taker = "A" if resting == "B" else "B"
            for _ in range(rng.randint(1, 3)):
                i = pick(resting)
                if i is None or any(e[4] == i for e in event):
                    continue
                side, ticks, size = book[i]
                q = rng.randint(1, size)
                event.append(["T", taker, ticks, q + (rng.randint(1, 5) if rng.random() < 0.1 else 0), 0, 0])
                event.append(["F", side, ticks, q, i, 0])
                refill = rng.random() < 0.1
                book[i][2] = rng.randint(1, 20) if refill else size - q
                if refill or (q < size and rng.random() < 0.5):
                    after.append(["M", side, ticks, book[i][2], i, 0])
                else:
                    after.append(["C", side, ticks, q, i, 0])
            event += after
        for i in [i for i, o in book.items() if o[2] == 0]:
            del book[i]
        if not event:
            continue
        event[-1][5] |= LAST
        records += [record(*e[:5], at, e[5], recv=at) for e in event]
        level = lambda side, best: sum(o[2] for o in book.values() if o[0] == side and o[1] == best)
        bids, asks = [o[1] for o in book.values() if o[0] == "B"], [o[1] for o in book.values() if o[0] == "A"]
        bid, ask = max(bids, default=0), min(asks, default=0)
        total = lambda side: sum(o[2] for o in book.values() if o[0] == side)
        lines.append(f"{at} {bid} {level('B', bid)} {ask} {level('A', ask)} {total('B')} {total('A')}\n")
    return records, lines


def check(path):
    decoder = dbn.DBNDecoder()
    decoder.write(pathlib.Path(path).read_bytes())
    meta, *records = decoder.decode()
    print(f"{path}: version {meta.version}, {meta.dataset}, {meta.schema}, {len(records)} records, mappings {meta.mappings}")
    print("first", records[0], "\nlast", records[-1])


def main():
    if sys.argv[1:2] == ["--check"]:
        return check(sys.argv[2])
    for version in (1, 2, 3):
        (HERE / f"mbo_v{version}.dbn").write_bytes(metadata(version) + b"".join(map(bytes, scenario())))
    (HERE / "mbo_v3_ts_out.dbn").write_bytes(metadata(3, True) + b"".join(map(bytes, scenario(ts_out=MIDNIGHT))))
    records, lines = random_day(random.Random(7), 700)
    (HERE / "mbo_random.dbn").write_bytes(metadata(3) + b"".join(map(bytes, records)))
    (HERE / "mbo_random.txt").write_text("".join(lines))


main()
