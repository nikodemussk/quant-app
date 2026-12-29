"""Cash flows of an agency pass-through: scheduled amortisation, prepayments, the fee strip and the payment delay.

Time is counted in 30-day months from settlement on the first day of a month, so accrued interest is zero."""
from dataclasses import dataclass

NO_DELAY = 31  # stated delay days count both ends: 31 means paid on the first day after the month of interest
PSA_PEAK_CPR, PSA_RAMP_MONTHS = 0.06, 30


def smm_from_cpr(cpr):
    """Monthly prepayment rate from a yearly one."""
    return 1 - (1 - cpr) ** (1 / 12)


def cpr_from_smm(smm):
    return 1 - (1 - smm) ** 12


def psa_cpr(speed, age):
    """Yearly prepayment rate in a loan's `age`-th month (1 = first) at `speed` PSA: 100 rises 0.2% a month to 6% in month 30."""
    return min(1.0, speed / 100 * PSA_PEAK_CPR * min(age, PSA_RAMP_MONTHS) / PSA_RAMP_MONTHS)


@dataclass(frozen=True)
class Pool:
    coupon: float          # paid to the investor, a year
    wac: float             # paid by the borrowers, a year; the difference is servicing and guarantee fee
    remaining: int = 360   # months left
    age: int = 0           # months since the loans were made
    first_month: int = 1   # calendar month of the first cash flow, 1 = January
    delay_days: int = 55   # stated delay of UMBS: interest for a month is paid on the 25th of the next
    survived: float = 1.0  # share of the loans that has not prepaid so far; below 1 the pool starts partly burnt out

    def __post_init__(self):
        if not (0 <= self.coupon <= self.wac and self.wac > 0 and self.remaining > 0 and self.age >= 0
                and 0 < self.survived <= 1 and NO_DELAY <= self.delay_days <= NO_DELAY + 30 and 1 <= self.first_month <= 12):
            raise ValueError(f"impossible pool: {self}")

    @property
    def delay(self):
        """Months between the end of a month and the payment for it."""
        return (self.delay_days - NO_DELAY) / 30

    def scheduled_shares(self):
        """Share of the balance repaid on schedule in each month: that of a level-payment loan at the borrowers' rate."""
        c = self.wac / 12
        return [c / ((1 + c) ** (self.remaining - k) - 1) for k in range(self.remaining)]


@dataclass(frozen=True)
class CashFlow:
    interest: float   # to the investor
    fees: float       # kept by servicer and guarantor
    scheduled: float
    prepaid: float
    balance: float    # after the payment

    @property
    def to_investor(self):
        return self.interest + self.scheduled + self.prepaid


def project(pool, smms, balance=1.0):
    """Cash flows given one monthly prepayment rate per remaining month."""
    flows = []
    for share, smm in zip(pool.scheduled_shares(), smms, strict=True):
        scheduled = balance * share
        prepaid = (balance - scheduled) * smm
        interest, paid = balance * pool.coupon / 12, balance * pool.wac / 12
        balance -= scheduled + prepaid
        flows.append(CashFlow(interest, paid - interest, scheduled, prepaid, balance))
    return flows


def average_life(flows):
    """Years until a unit of principal comes back, on average, without the payment delay."""
    principal = [f.scheduled + f.prepaid for f in flows]
    return sum(k * p for k, p in enumerate(principal, 1)) / sum(principal) / 12
