"""Does unemployment lead card charge-offs, and does that help to forecast them? The plan and its rules are in docs/ABS.md."""
from dataclasses import dataclass

from ..domain.forecast import LAGS, Model, errors, quarter, quarterly, quarterly_mean, root_mean_square
from ..domain.regression import mean

CARD_LOSSES, CONSUMER_LOSSES, CARD_ARREARS, UNEMPLOYMENT = "CORCCACBS", "CORCACBS", "DRCCLACBS", "UNRATE"
LAST_ESTIMATION = quarter(2009, 4)
BEGINNING, END = quarter(1900, 1), quarter(2100, 1)
PERIODS = (("2010 on", quarter(2010, 1), END), ("2010-2019", quarter(2010, 1), quarter(2019, 4)),
           ("2020-2021", quarter(2020, 1), quarter(2021, 4)), ("2022 on", quarter(2022, 1), END))


@dataclass(frozen=True)
class Score:
    period: str
    quarters: int
    naive: float               # root mean square errors, percentage points
    momentum: float            # the model without its leader
    model: float
    against_naive: object      # squared error saved, with its interval
    against_momentum: object


def load(archive, target=CARD_LOSSES, leader=UNEMPLOYMENT):
    shape = quarterly_mean if leader == UNEMPLOYMENT else quarterly
    return quarterly(archive.series(target)), shape(archive.series(leader))


def lead(target, leader):
    """(first, last quarter, number, coefficients), estimation quarters only."""
    model = Model()
    cases = model.cases(target, leader, BEGINNING, LAST_ESTIMATION)
    return cases[0][0], cases[-1][0], len(cases), model.estimate(cases)


def forecast(target, leader, horizon=1):
    """Freezes both models on the estimation quarters and scores them on every later one."""
    found = {}
    for uses_leader in (True, False):
        model = Model(horizon, uses_leader)
        # The momentum model sees the same quarters as the full one.
        both = {c[0] for c in Model(horizon).cases(target, leader, BEGINNING, END)}
        cases = [c for c in model.cases(target, leader, BEGINNING, END) if c[0] in both]
        frozen = model.estimate([c for c in cases if c[0] <= LAST_ESTIMATION])
        later = [c for c in cases if c[0] > LAST_ESTIMATION]
        found[uses_leader], naive = errors(later, frozen), errors(later, ())
    scores = []
    for name, first, last in PERIODS:
        quarters = [q for q in naive if first <= q <= last]
        full, plain, none = ([e[q] for q in quarters] for e in (found[True], found[False], naive))
        lags = LAGS + horizon - 1
        scores.append(Score(name, len(quarters), root_mean_square(none), root_mean_square(plain), root_mean_square(full),
                            mean([a * a - b * b for a, b in zip(none, full)], lags), mean([a * a - b * b for a, b in zip(plain, full)], lags)))
    return scores, naive, found[True]
