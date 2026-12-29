"""python3 -m rates check | choose | test

  check    the model's bond returns against returns made from another source with another formula
  choose   score the candidate rules on the training years
  test     score the chosen rule on the test years, next to the comparisons (meant to be run once: see docs/RATES.md)"""
import argparse
import os

from .adapters.fed import FedCurves, FredRates
from .application import research
from .domain.evidence import best_of_worthless, weigh
from .domain.market import TENORS
from .domain.position import Policy
from .domain.rules import ALWAYS_LONG, CANDIDATES, STEEPENER

HERE = os.path.dirname(os.path.abspath(__file__))


def line(name, e):
    return (f"{name:<27}{e.yearly_return:7.2%} a year [{e.low:7.2%}, {e.high:7.2%}]  volatility {e.yearly_volatility:6.2%}  "
            f"Sharpe {e.sharpe:5.2f}  worst fall {e.worst_fall:5.1%}  {e.days} days")


def habits(results):
    """Costs a year, average DV01 and share of days net long."""
    rows = [r for r in results.values()]
    net = [sum(r.position) for r in rows]
    mean = [sum(r.position[i] for r in rows) / len(rows) * 1e4 for i in range(len(TENORS))]
    return (f"  costs {sum(r.costs for r in rows) / len(rows) * 252:.2%} a year; net long {sum(x > 1e-9 for x in net) / len(net):.0%} of days, "
            f"net short {sum(x < -1e-9 for x in net) / len(net):.0%}; mean DV01 (bp of capital per bp) "
            + ", ".join(f"{t}y {m:+.1f}" for t, m in zip(TENORS, mean)))


def test(days, chosen):
    results = research.run(days, chosen, research.TEST)
    evidence = weigh(research.net(results))
    print(line(chosen.name, evidence) + f"\n{habits(results)}\nverdict: {evidence.verdict}\n\nsame rule, other assumptions")
    for name, policy in (("costs doubled", Policy(cost_multiple=2)), ("financing 0.10% worse", Policy(financing_spread=0.001)),
                         ("no costs", Policy(cost_multiple=0))):
        print(line(name, weigh(research.net(research.run(days, chosen, research.TEST, policy)))))
    print("\ncomparisons, without a verdict")
    for rule in (ALWAYS_LONG, STEEPENER) + tuple(c for c in CANDIDATES if c != chosen):
        print(line(rule.name, weigh(research.net(research.run(days, rule, research.TEST)))))
    long = research.run(days, ALWAYS_LONG, research.TEST)
    difference, alike = research.against(results, long)
    print("\n" + line("chosen less always long", difference) + f"\n  correlation with always long {alike:.2f}")
    print("\nbefore and after the turn of the bond market")
    for name, series in ((chosen.name, results), (ALWAYS_LONG.name, long)):
        print(line(name + ", bull", weigh([r.net for d, r in series.items() if d <= research.TURN])))
        print(line(name + ", bear", weigh([r.net for d, r in series.items() if d > research.TURN])))


def main():
    ap = argparse.ArgumentParser(prog="rates", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("check", "choose", "test"))
    ap.add_argument("--data", default=os.path.join(HERE, "..", "data", "rates"))
    a = ap.parse_args()
    rates = FredRates(a.data)
    days = research.load_market(FedCurves(a.data), rates)
    if a.command == "check":
        for years in TENORS:
            n, alike, gap = research.check_returns(days, rates, years)
            print(f"{years:>2} years: correlation {alike:.4f}, mean gap {gap:+.2%} a year, {n} days")
        return
    chosen, scores = research.choose(days)
    if a.command == "test":
        return test(days, chosen)
    for rule, results in scores.items():
        wide = weigh(research.net(results), tries=len(scores))
        print(line(rule.name, weigh(research.net(results))) + f"  for {len(scores)} tries [{wide.low:.2%}, {wide.high:.2%}]"
              + ("  <- chosen" if rule == chosen else "") + "\n" + habits(results))
    print(f"\nbest Sharpe expected from {len(scores)} independent worthless rules: {best_of_worthless(len(scores), len(scores[chosen])):.2f}")
    print("comparison: " + line(ALWAYS_LONG.name, weigh(research.net(research.run(days, ALWAYS_LONG, research.TRAINING)))))


if __name__ == "__main__":
    main()
