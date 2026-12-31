"""How fast borrowers repay early. Transparent, and NOT CALIBRATED: docs/MBS.md lists where each number comes from.

  CPR = season x (turnover x its ramp + refinancing x S(incentive) x its ramp x burnout)

A model for asking "what if", not a forecast. Prices, durations and hedge ratios inherit every assumption below."""
import math
from dataclasses import dataclass

from .cashflows import smm_from_cpr

# January to December, as published in a MathWorks example. Not checked against data.
SEASONS = (0.94, 0.76, 0.73, 0.96, 0.98, 0.92, 0.99, 1.10, 1.18, 1.21, 1.23, 0.97)
MAX_CPR = 0.95


@dataclass(frozen=True)
class PrepaymentModel:
    turnover: float = 0.06          # CPR from moving house, whatever the rate: the PSA plateau, a convention
    turnover_ramp: int = 30         # months until it is reached: the PSA ramp, a convention
    refinancing: float = 0.45       # assumed: extra CPR when everybody gains from refinancing
    midpoint: float = 0.0075        # assumed: incentive at which half of that is reached
    width: float = 0.0025           # assumed: how gradual the S-curve is
    refinancing_ramp: int = 12      # assumed: new loans refinance slowly at first
    burnout_floor: float = 0.3      # assumed: refinancing left when nearly all quick borrowers have gone
    lag: int = 1                    # assumed: months from the rate to the prepayment
    seasons: tuple = SEASONS

    def cpr(self, incentive, age, month, survived):
        """Yearly rate. `incentive`: borrowers' rate less today's mortgage rate; `age`: the loans' month, 1 = first;
        `survived`: share of the loans not prepaid so far."""
        s_curve = 1 / (1 + math.exp(min(700.0, (self.midpoint - incentive) / self.width)))
        burnout = self.burnout_floor + (1 - self.burnout_floor) * survived
        speed = (self.turnover * min(1.0, age / self.turnover_ramp)
                 + self.refinancing * s_curve * min(1.0, age / self.refinancing_ramp) * burnout)
        return min(MAX_CPR, self.seasons[(month - 1) % 12] * speed)

    def smms(self, pool, mortgage_rates):
        """Monthly rates along one path; mortgage_rates[k] is known at the start of the k-th month."""
        survived, smms = pool.survived, []
        for k in range(pool.remaining):
            rate = mortgage_rates[max(0, k - self.lag)]
            smm = smm_from_cpr(self.cpr(pool.wac - rate, pool.age + k + 1, pool.first_month + k, survived))
            survived *= 1 - smm
            smms.append(smm)
        return smms


@dataclass(frozen=True)
class ConstantSpeed:
    """Prepayments that ignore the rate: a yardstick, and what the tests can work out by hand."""
    yearly: float = 0.0

    def smms(self, pool, mortgage_rates):
        return [smm_from_cpr(self.yearly)] * pool.remaining
