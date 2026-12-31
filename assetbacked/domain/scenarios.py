"""Example deals and what might happen to them. Every number is an assumption unless its source says otherwise; none comes from a real deal."""
from dataclasses import dataclass

from .collateral import AutoLoss, AutoPool, CardLoss, CardPool
from .structure import Structure, Tranche

MILLION = 100_000_000  # cents
FITCH = "Fitch, October 2010, projection for prime auto ABS"
ASSUMED = "assumed"


@dataclass(frozen=True)
class Scenario:
    name: str
    auto: AutoLoss
    card: CardLoss
    sources: tuple          # (parameter, value, source)


# Coupons are set so that the notes start near par on the Treasury curve of 28 December 2026.
AUTO_POOL = AutoPool(1000 * MILLION, 0.08, 60, 6, 0.01)
AUTO_NOTES = Structure((Tranche("A", 900 * MILLION, 0.054), Tranche("B", 50 * MILLION, 0.057), Tranche("C", 30 * MILLION, 0.062)),
                       reserve=5 * MILLION, overcollateral=30 * MILLION, loss_trigger=((1, 0.015), (13, 0.025), (25, 0.035)))
CARD_NOTES = Structure((Tranche("A", 830 * MILLION, 0.053), Tranche("B", 80 * MILLION, 0.056), Tranche("C", 90 * MILLION, 0.061)))
CARD_POOL = CardPool(1000 * MILLION, 36, sum(t.size * t.coupon for t in CARD_NOTES.tranches) / (1000 * MILLION))
REQUIRED_SPREAD = {"auto": (0.006, 0.009, 0.014), "card": (0.005, 0.008, 0.013)}  # assumed; no free price to check them against
TIMING = (0.40, 0.30, 0.20, 0.10)


def ramp(base, peak, up=12, hold=12, down=24):
    """Charge-off rate by month: straight up, held, straight down."""
    return (tuple(base + (peak - base) * (k + 1) / up for k in range(up)) + (peak,) * hold
            + tuple(peak + (base - peak) * (k + 1) / down for k in range(down)))


def scenario(name, auto, charge_offs, card_yield, payment_rate, sources):
    rest = (("auto recovery", auto.recovery, sources[1]), ("auto recovery lag, months", auto.recovery_lag, ASSUMED),
            ("auto prepayment, ABS", auto.speed, ASSUMED), ("auto default timing", auto.timing, ASSUMED),
            ("card yield", card_yield, ASSUMED), ("card payment rate", payment_rate, ASSUMED))
    return Scenario(name, auto, CardLoss(charge_offs, card_yield, payment_rate),
                    (("auto net loss", auto.net_loss, sources[0]), ("card charge-offs, peak", max(charge_offs), sources[2])) + rest)


# CORCCACBS, FRED latest vintage read on 29 December 2026. `python3 -m assetbacked calibrate` prints both again.
CARD_BASE = 0.034
CARD_PEAK = 0.1054
FRED_BASE = "mean of CORCCACBS, 2015 to 2019"
FRED_PEAK = "highest quarter of CORCCACBS, 2009 Q4"

BASE = scenario("base", AutoLoss(0.014, 0.51, 4, 0.013, TIMING), (CARD_BASE,), 0.20, 0.25,
                (FITCH + ", 2009 loans, 1.3% to 1.5%", "S&P, September 2024, prime, 51.4%", FRED_BASE))
RECESSION = scenario("recession", AutoLoss(0.029, 0.45, 6, 0.011, TIMING), ramp(CARD_BASE, CARD_PEAK), 0.18, 0.18,
                     (FITCH + ", 2007 and 2008 loans, 2.8% to 3%", ASSUMED, FRED_PEAK))
SEVERE = scenario("severe", AutoLoss(0.058, 0.40, 9, 0.009, TIMING), ramp(CARD_BASE, 1.5 * CARD_PEAK), 0.16, 0.14,
                  ("assumed: twice the recession", ASSUMED, "assumed: 1.5 times the recession"))
SCENARIOS = (BASE, RECESSION, SEVERE)
