"""Who gets the cash: sequential notes, reserve account, overcollateralisation, trigger. All amounts are whole cents."""
from dataclasses import dataclass


@dataclass(frozen=True)
class Tranche:
    name: str
    size: int
    coupon: float


@dataclass(frozen=True)
class Structure:
    tranches: tuple                 # most senior first
    reserve: int = 0                # funded at closing, refilled to this
    overcollateral: int = 0         # pool less notes that principal payments aim for
    loss_trigger: tuple = ()        # ((from month, highest cumulative net loss), ...) in month order

    def trigger_limit(self, month):
        limits = [limit for start, limit in self.loss_trigger if start <= month]
        return limits[-1] if limits else None


@dataclass(frozen=True)
class MonthPaid:
    collected: int
    reserve_before: int
    servicing: int
    interest: tuple                 # per tranche
    principal: tuple
    residual: int                   # to the owner of the deal: excess spread and released reserve
    reserve_after: int
    pool_balance: int
    notes: tuple                    # per tranche, after payment
    turbo: bool

    @property
    def leak(self):
        """Cash in less cash out. Always zero."""
        return (self.collected + self.reserve_before - self.servicing - sum(self.interest) - sum(self.principal) - self.residual
                - self.reserve_after)


@dataclass(frozen=True)
class Outcome:
    structure: Structure
    months: list
    unpaid: tuple                   # per tranche, principal and interest still owed when the cash ends

    def flows(self, i):
        """[(month, cents)] of tranche i."""
        return [(k, m.interest[i] + m.principal[i]) for k, m in enumerate(self.months, 1)]

    def principal(self, i):
        return [(k, m.principal[i]) for k, m in enumerate(self.months, 1)]

    @property
    def triggered(self):
        return next((k for k, m in enumerate(self.months, 1) if m.turbo), None)


def _repay(notes, principal, amount):
    """Hands out up to `amount`, most senior note first, and returns what was used."""
    left = amount
    for i, note in enumerate(notes):
        paid = min(left, note)
        notes[i] -= paid
        principal[i] += paid
        left -= paid
    return amount - left


def distribute(structure, pool_months, original):
    """Each month, from collections plus the reserve:
      1 servicing
      2 for each tranche from the top: its interest, then principal until the notes down to it are no larger than the pool
      3 refill the reserve
      4 principal until the overcollateral target is met, or with everything left once the loss trigger has been hit (it stays hit)
      5 the rest to the owner
    Unpaid interest and fees are carried forward, interest with interest. Principal always goes to the most senior note left."""
    tranches = structure.tranches
    notes, owed = [t.size for t in tranches], [0] * len(tranches)
    reserve, fee_owed, lost, turbo, out = structure.reserve, 0, 0, False, []
    for k, month in enumerate(pool_months, 1):
        before, cash = reserve, month.cash + reserve
        principal, interest = [0] * len(tranches), [0] * len(tranches)
        lost += month.defaulted - month.recovery
        limit = structure.trigger_limit(k)
        turbo = turbo or (limit is not None and lost > limit * original)

        fee_owed += month.servicing
        servicing = min(cash, fee_owed)
        fee_owed -= servicing
        cash -= servicing
        due = [o + round((n + o) * t.coupon / 12) for t, n, o in zip(tranches, notes, owed)]
        for i in range(len(tranches)):
            interest[i] = min(cash, due[i])
            owed[i] = due[i] - interest[i]
            cash -= interest[i]
            cash -= _repay(notes, principal, min(cash, max(0, sum(notes[:i + 1]) - month.balance)))
        reserve = min(cash, structure.reserve, sum(notes))
        cash -= reserve
        wanted = sum(notes) if turbo else max(0, sum(notes) - max(0, month.balance - structure.overcollateral))
        cash -= _repay(notes, principal, min(cash, wanted))
        released = reserve - min(reserve, sum(notes))
        reserve -= released
        out.append(MonthPaid(month.cash, before, servicing, tuple(interest), tuple(principal), cash + released, reserve, month.balance,
                             tuple(notes), turbo))
    return Outcome(structure, out, tuple(n + o for n, o in zip(notes, owed)))
