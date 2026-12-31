"""Values the two example deals in every scenario."""
from dataclasses import dataclass, replace

from ..domain.collateral import net_loss
from ..domain.scenarios import AUTO_NOTES, AUTO_POOL, CARD_NOTES, CARD_POOL
from ..domain.structure import distribute
from ..domain.valuation import average_life, first_loss, spread_at, spread_duration, value_at_spread, yield_at


@dataclass(frozen=True)
class TrancheValue:
    name: str
    size: int
    unpaid: int
    life: float
    yield_at_par: float
    spread_at_par: float
    spread_duration: float
    price: float                # per 100, at the required spread


def run_auto(loss, structure=AUTO_NOTES, pool=AUTO_POOL):
    months = pool.project(loss)
    return distribute(structure, months, pool.balance), months


def run_card(loss, structure=CARD_NOTES, pool=CARD_POOL):
    months = pool.project(loss)
    return distribute(structure, months, pool.balance), months


def value(outcome, curve, required):
    out = []
    for i, t in enumerate(outcome.structure.tranches):
        flows = outcome.flows(i)
        out.append(TrancheValue(t.name, t.size, outcome.unpaid[i], average_life(outcome.principal(i)), yield_at(flows, t.size),
                                spread_at(flows, curve, t.size), spread_duration(flows, curve, required[i]),
                                100 * value_at_spread(flows, curve, required[i]) / t.size))
    return out


@dataclass(frozen=True)
class BreakEven:
    tranche: str
    multiple: float             # None: no loss even if every borrower defaults on the given timing
    level: float                # auto: cumulative net loss reached; card: peak yearly charge-off rate


def break_even_auto(loss, structure=AUTO_NOTES, pool=AUTO_POOL):
    def scaled(multiple):
        return replace(loss, net_loss=loss.net_loss * multiple)

    out = []
    for i, t in enumerate(structure.tranches):
        multiple = first_loss(lambda x: run_auto(scaled(x), structure, pool)[0].unpaid[i], 1 / loss.gross_loss, 0.5, 1e-4)
        level = None if multiple is None else net_loss(pool.project(scaled(multiple)), pool.balance)
        out.append(BreakEven(t.name, multiple, level))
    return out


def break_even_card(loss, structure=CARD_NOTES, pool=CARD_POOL):
    out = []
    for i, t in enumerate(structure.tranches):
        multiple = first_loss(lambda x: run_card(loss.scaled(x), structure, pool)[0].unpaid[i], 12 / max(loss.charge_offs), 0.25, 1e-4)
        out.append(BreakEven(t.name, multiple, None if multiple is None else max(loss.scaled(multiple).charge_offs)))
    return out
