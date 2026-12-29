"""Use cases: build the market once, test a rule over a period, choose a rule, and say what to hold today."""
import datetime as dt
from dataclasses import dataclass

from ..domain.evidence import weigh
from ..domain.futures import holding_returns
from ..domain.position import RiskPolicy, daily_results
from ..domain.rules import AlwaysLong, TrendRule, WeatherRule
from ..domain.weather import WeatherView, surprises

HELD_POSITION = 2  # the second contract: liquid, and clear of the squeezes of an expiring one
TRAINING = (dt.date(1997, 1, 1), dt.date(2010, 12, 31))
TEST = (dt.date(2011, 1, 1), dt.date(2024, 4, 5))
CANDIDATES = tuple(WeatherRule(days, direction) for days in (7, 14, 30) for direction in (1, -1))
COMPARISONS = (TrendRule(), AlwaysLong())


@dataclass(frozen=True)
class Market:
    weather: WeatherView
    returns: dict
    rolls: set


def load_market(weather_archive, price_archive):
    returns, rolls = holding_returns(price_archive.contract(HELD_POSITION), price_archive.contract(HELD_POSITION + 1))
    return Market(WeatherView(surprises(weather_archive.demand())), returns, rolls)


def test_rule(market, rule, period, policy=RiskPolicy()):
    first, last = period
    # Positions are carried from before the period, but no later day is ever visible.
    results = daily_results(rule, market.weather, {d: r for d, r in market.returns.items() if d <= last}, market.rolls, policy)
    return weigh([r for d, r in results.items() if d >= first])


def choose(market, candidates=CANDIDATES, period=TRAINING):
    """The candidate with the best return per unit of risk in training, and every score."""
    scores = {rule: test_rule(market, rule, period) for rule in candidates}
    return max(scores, key=lambda rule: scores[rule].sharpe), scores


def decide(market, rule, today, policy=RiskPolicy()):
    """Exposure to hold after the next settlement, from what is known today."""
    past = [market.returns[d] for d in sorted(market.returns) if d <= today]
    return policy.exposure(rule.view(today, market.weather, past), past)
