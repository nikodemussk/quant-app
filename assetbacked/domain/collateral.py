"""What borrowers pay each month. Money is whole cents, so nothing is lost to rounding further down."""
from dataclasses import dataclass


@dataclass(frozen=True)
class PoolMonth:
    interest: int
    scheduled: int   # principal paid on time
    prepaid: int     # principal paid early
    defaulted: int   # balance written off
    recovery: int    # cash from earlier defaults
    purchased: int   # new receivables bought with collections (revolving pools only)
    servicing: int   # fee due to the servicer
    balance: int     # performing balance after this month

    @property
    def principal(self):
        return self.scheduled + self.prepaid

    @property
    def cash(self):
        """What reaches the noteholders' waterfall."""
        return self.interest + self.principal + self.recovery - self.purchased


def smm_from_abs(speed, age):
    """Share of the loans still there that prepay in their month number `age` (first month = 1).

    The ABS convention counts prepayments as a constant share of the ORIGINAL number of loans, so the share of the survivors rises:
    SMM = ABS / (1 - ABS (age - 1)). Once nothing is left it stays 1."""
    left = 1 - speed * (age - 1)
    return 1.0 if speed and left <= speed else speed / left


def abs_from_smm(smm, age):
    return smm / (1 + smm * (age - 1))


def level_payment(balance, monthly_rate, months):
    return balance / months if monthly_rate == 0 else balance * monthly_rate / (1 - (1 + monthly_rate) ** -months)


@dataclass(frozen=True)
class AutoLoss:
    """How the borrowers behave. Net loss is a share of the balance at closing, after recoveries."""
    net_loss: float
    recovery: float          # share of a defaulted balance that comes back
    recovery_lag: int        # months from default to cash
    speed: float             # voluntary prepayments, ABS convention; defaults come on top
    timing: tuple            # share of all defaults in year 1, 2, ...; adds up to 1

    def __post_init__(self):
        if abs(sum(self.timing) - 1) > 1e-9:
            raise ValueError("default timing must add up to 1")
        if not 0 <= self.recovery < 1:
            raise ValueError("recovery must be in [0, 1)")

    @property
    def gross_loss(self):
        return self.net_loss / (1 - self.recovery)


@dataclass(frozen=True)
class AutoPool:
    """Identical fixed-rate loans with level payments."""
    balance: int
    rate: float
    months: int              # still to pay
    age: int = 0             # already paid
    servicing_fee: float = 0.01

    def project(self, loss):
        """Default first, then the others pay interest and principal, then some prepay. A defaulted loan pays nothing that month.
        If defaults would exceed what is left, they stop there, so the net loss reached can be below the one asked for."""
        if len(loss.timing) * 12 > self.months:
            raise ValueError("the default timing runs past the last payment")
        out, balance, defaults = [], self.balance, []
        for k in range(1, self.months + loss.recovery_lag + 1):
            opening, year = balance, (k - 1) // 12
            share = loss.timing[year] / 12 if year < len(loss.timing) else 0.0
            defaulted = min(opening, round(self.balance * loss.gross_loss * share))
            defaults.append(defaulted)
            performing, left = opening - defaulted, self.months - k + 1
            interest = round(performing * self.rate / 12)
            scheduled = prepaid = 0
            if left >= 1:
                scheduled = performing if left == 1 else min(performing, round(level_payment(performing, self.rate / 12, left) - performing * self.rate / 12))
                prepaid = round((performing - scheduled) * smm_from_abs(loss.speed, self.age + k))
            balance = performing - scheduled - prepaid
            recovery = round(defaults[k - 1 - loss.recovery_lag] * loss.recovery) if k > loss.recovery_lag else 0
            out.append(PoolMonth(interest, scheduled, prepaid, defaulted, recovery, 0, round(opening * self.servicing_fee / 12), balance))
        return out


@dataclass(frozen=True)
class CardLoss:
    charge_offs: tuple       # yearly rate by month, net of recoveries; the last one continues
    portfolio_yield: float   # finance charges and fees, a year
    payment_rate: float      # share of the balance repaid each month

    def scaled(self, multiple):
        return CardLoss(tuple(min(12.0, c * multiple) for c in self.charge_offs), self.portfolio_yield, self.payment_rate)


@dataclass(frozen=True)
class CardPool:
    """The investors' share of a card trust, held level while it revolves, then repaid as cardholders pay.

    It stops revolving at the planned month, or the month after excess spread (yield less charge-offs, servicing and note coupons)
    averaged below zero over three months. While it revolves, collections buy new receivables and excess spread replaces those written off.
    The last 0.1% is collected at once."""
    balance: int
    revolving_months: int
    funding_cost: float      # average note coupon
    servicing_fee: float = 0.02
    limit: int = 240

    def early_amortisation(self, loss):
        """Month in which the trigger is hit, or None."""
        spreads = []
        for k in range(1, self.revolving_months + 1):
            spreads.append(loss.portfolio_yield - loss.charge_offs[min(k, len(loss.charge_offs)) - 1] - self.servicing_fee - self.funding_cost)
            if k >= 3 and sum(spreads[-3:]) < -1e-12:  # zero itself does not count, whatever the rounding
                return k
        return None

    def project(self, loss):
        stop = self.early_amortisation(loss) or self.revolving_months
        out, balance = [], self.balance
        for k in range(1, self.limit + 1):
            opening = balance
            charge_off = min(opening, round(opening * loss.charge_offs[min(k, len(loss.charge_offs)) - 1] / 12))
            interest, fee = round(opening * loss.portfolio_yield / 12), round(opening * self.servicing_fee / 12)
            paid, purchased = round((opening - charge_off) * loss.payment_rate), 0
            if k <= stop:
                spare = max(0, interest - fee - round(opening * self.funding_cost / 12))
                purchased = paid + min(spare, self.balance - opening + charge_off)
            elif opening - charge_off - paid < self.balance // 1000 or k == self.limit:
                paid = opening - charge_off
            balance = opening - charge_off - paid + purchased
            out.append(PoolMonth(interest, 0, paid, charge_off, 0, purchased, fee, balance))
            if balance == 0:
                break
        return out


def net_loss(months, original):
    """Share of the closing balance actually lost."""
    return sum(m.defaulted - m.recovery for m in months) / original
