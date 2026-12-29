"""python3 -m longterm stations | choose | test | decide --rule-days 14 --direction 1

  stations   which weather station speaks for each demand centre (weather only)
  choose     score the candidate rules on the training years
  test       score the chosen rule once on the test years, next to the comparisons
  decide     exposure for the last day of the data"""
import argparse
import os

from .adapters.eia import EiaPrices
from .adapters.noaa import NoaaWeather, load_centres
from .application import research

HERE = os.path.dirname(os.path.abspath(__file__))


def line(name, e):
    return (f"{name:<18}{e.yearly_return:8.2%} a year [{e.low:7.2%}, {e.high:7.2%}]  volatility {e.yearly_volatility:6.2%}  "
            f"Sharpe {e.sharpe:5.2f}  worst fall {e.worst_fall:6.1%}  {e.days} days")


def main():
    ap = argparse.ArgumentParser(prog="longterm", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("stations", "choose", "test", "decide"))
    ap.add_argument("--data", default=os.path.join(HERE, "..", "data", "longterm"))
    a = ap.parse_args()
    weather = NoaaWeather(os.path.join(a.data, "noaa"), load_centres(os.path.join(HERE, "centres.csv")), research.TEST[1].year)
    if a.command == "stations":
        for centre, station in weather.stations().items():
            print(f"{centre.name:<14}{station.id}  {centre.location.distance_km(station.location):5.1f} km  {station.first_year}-{station.last_year}")
        demand = weather.demand()
        print(f"{len(demand)} days of national demand, {min(demand)} to {max(demand)}")
        return
    market = research.load_market(weather, EiaPrices(os.path.join(a.data, "eia")))
    chosen, scores = research.choose(market)
    if a.command == "choose":
        for rule, evidence in scores.items():
            print(line(rule.name, evidence) + ("  <- chosen" if rule == chosen else ""))
    elif a.command == "test":
        evidence = research.test_rule(market, chosen, research.TEST)
        print(line(chosen.name, evidence) + f"\nverdict: {evidence.verdict}\n\ncomparisons")
        for rule in research.COMPARISONS:
            print(line(rule.name, research.test_rule(market, rule, research.TEST)))
    else:
        today = max(market.returns)
        print(f"{today}: hold {research.decide(market, chosen, today):+.1%} of capital in the second natural gas contract ({chosen.name})")


if __name__ == "__main__":
    main()
