"""Choose on the early days, test once on the later ones. The rules are those of docs/ETF.md."""
from dataclasses import dataclass

from ..domain.evidence import Evidence, best, weigh
from ..domain.information import fit, gain
from ..domain.study import HORIZONS_MS, LATENCIES_US, MIN_DAYS, MIN_ROUND_TRIPS, PAIRS, PULLS, SETTINGS, Setting, early, rebate

BONFERRONI = 1 - 0.05 / (len(PAIRS) * len(LATENCIES_US))


@dataclass(frozen=True)
class Tested:
    choice: object            # None: no setting traded enough to be chosen
    training: float           # mean of the choice on the early days
    evidence: Evidence
    strict: Evidence          # the interval that allows for the number of tests
    daily: tuple
    detail: tuple             # one entry per later day


def split(results):
    """({early day: results}, {later day: results})"""
    return ({d: r for d, r in results.items() if early(d)}, {d: r for d, r in results.items() if not early(d)})


def _tested(choice, training, daily, detail=()):
    return Tested(choice, training, weigh(daily), weigh(daily, BONFERRONI), tuple(daily), tuple(detail))


def choose_setting(training, pair, latency) -> Setting | None:
    def series(s):
        return [r.trading[pair, s, latency] for r in training.values()]

    def enough(s):
        trips = [x.round_trips for x in series(s)]
        return sum(trips) >= MIN_ROUND_TRIPS and sum(n > 0 for n in trips) >= MIN_DAYS
    return best(SETTINGS, lambda s: [x.net for x in series(s)], enough)


def lagging_quotes(results):
    """{(pair, latency): Tested} and {latency: Tested for all pairs together}"""
    training, later = split(results)
    cells, totals = {}, {}
    for latency in LATENCIES_US:
        for pair in PAIRS:
            s = choose_setting(training, pair, latency)
            if s is None:
                cells[pair, latency] = _tested(None, 0.0, [0.0] * len(later))
                continue
            detail = [r.trading[pair, s, latency] for r in later.values()]
            mean = sum(r.trading[pair, s, latency].net for r in training.values()) / len(training)
            cells[pair, latency] = _tested(s, mean, [x.net for x in detail], detail)
        row = [cells[p, latency] for p in PAIRS]
        totals[latency] = _tested(None, sum(x.training for x in row), [sum(day) for day in zip(*(x.daily for x in row))])
    return cells, totals


def prediction(results):
    """{(leader, follower, horizon): (forecast from both, Tested share of squared error removed)}, in both directions"""
    training, later = split(results)
    out = {}
    for pair in PAIRS:
        for a, b in ((pair.leader, pair.follower), (pair.follower, pair.leader)):
            for h in HORIZONS_MS:
                days = [r.prediction[a, b, h] for r in training.values()]
                pooled = sum(days[1:], days[0])
                both, alone = fit(pooled)
                out[a, b, h] = both, _tested(None, gain(pooled, both, alone), [gain(r.prediction[a, b, h], both, alone) for r in later.values()])
    return out


def pulled_quotes(results):
    """{pair: (Tested daily worth of the fills the signal would have avoided, their shares, all shares, worth of all fills)}"""
    training, later = split(results)

    def worth(r, pair, pull):
        x = r.resting[pair, pull]
        return x.worth + rebate(pair.follower) * x.shares
    out = {}
    for pair in PAIRS:
        def early_mean(p, pair=pair):
            return sum(worth(r, pair, p) for r in training.values()) / len(training)
        pull = min(PULLS, key=early_mean)
        tested = _tested(pull, early_mean(pull), [worth(r, pair, pull) for r in later.values()])
        out[pair] = (tested, sum(r.resting[pair, pull].shares for r in later.values()), sum(r.resting[pair, None].shares for r in later.values()),
                     sum(worth(r, pair, None) for r in later.values()))
    return out
