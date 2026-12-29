"""python3 -m assetbacked value | assumptions | calibrate | lead | forecast

  value         the two example deals in every scenario: life, yield, spread, price, break-even losses
  assumptions   every scenario number and where it comes from
  calibrate     the card charge-off levels the scenarios use, from FRED
  lead          does unemployment lead card charge-offs? (estimation quarters, to 2009)
  forecast      the frozen regression against 'same as last quarter', 2010 on

Research only: ABS have no public order book, and this places no orders."""
import argparse
import os

from .adapters.fred import Fred
from .application import deals, study
from .domain.collateral import net_loss
from .domain.forecast import quarter, quarter_name, quarterly
from .domain.scenarios import AUTO_POOL, REQUIRED_SPREAD, SCENARIOS
from .domain.valuation import ZeroCurve

TREASURIES = {0.5: "DGS6MO", 1: "DGS1", 2: "DGS2", 3: "DGS3", 5: "DGS5", 7: "DGS7", 10: "DGS10"}


def treasury_curve(archive):
    """The last day on which every maturity has a yield."""
    yields = {years: archive.series(name) for years, name in TREASURIES.items()}
    day = max(set.intersection(*(set(s) for s in yields.values())))
    return day, ZeroCurve.from_par_yields({years: s[day] / 100 for years, s in yields.items()})


def show(x, form):
    return "-" if x is None else format(x, form)


def value(archive, flat):
    day, curve = (None, ZeroCurve.flat(flat)) if flat is not None else treasury_curve(archive)
    print(f"curve: {'flat %.2f%% (assumed)' % (100 * flat) if day is None else 'Treasury par yields of %s, FRED' % day}\n")
    for kind, run, break_even in (("auto", deals.run_auto, deals.break_even_auto), ("card", deals.run_card, deals.break_even_card)):
        for s in SCENARIOS:
            outcome, months = run(getattr(s, kind))
            lost = f"net loss {net_loss(months, AUTO_POOL.balance):.2%}" if kind == "auto" else f"peak charge-offs {max(s.card.charge_offs):.2%}"
            event = f"loss trigger month {outcome.triggered}" if outcome.triggered else "no loss trigger"
            if kind == "card":
                hit = deals.CARD_POOL.early_amortisation(s.card)
                event = f"early amortisation after month {hit}" if hit else "no early amortisation"
            print(f"{kind}, {s.name}: {lost}, {event}, cash unaccounted for {sum(abs(m.leak) for m in outcome.months)} cents")
            print("  note   unpaid %  life y  yield at par  spread at par  spread duration  price at required spread")
            for t in deals.value(outcome, curve, REQUIRED_SPREAD[kind]):
                print(f"  {t.name:<5}{100 * t.unpaid / t.size:9.2f}{show(t.life, '8.2f'):>9}{show(t.yield_at_par, '.2%'):>14}"
                      f"{show(t.spread_at_par and 1e4 * t.spread_at_par, '.0f'):>13} bp{t.spread_duration:17.2f}{t.price:26.2f}")
            print()
        base = SCENARIOS[0]
        print(f"{kind}, first dollar lost (base case scaled up)")
        for b in break_even(getattr(base, kind)):
            what = "cumulative net loss" if kind == "auto" else "charge-off rate a year"
            print(f"  {b.tranche}  {show(b.multiple, '.2f')} times base, {what} {show(b.level, '.2%')}")
        print()


def assumptions():
    for s in SCENARIOS:
        print(s.name)
        for name, number, source in s.sources:
            text = " / ".join(f"{x:.0%}" for x in number) if isinstance(number, tuple) else str(number) if number >= 1 else f"{number:.2%}"
            print(f"  {name:<28}{text:<24}{source}")
    print("deal sizes, coupons, required spreads, triggers and fees: assumed")


def calibrate(archive):
    rates = quarterly(archive.series(study.CARD_LOSSES))
    middle = [rates[q] for q in range(quarter(2015, 1), quarter(2019, 4) + 1)]
    worst = max(rates, key=rates.get)
    print(f"base {sum(middle) / len(middle):.2f}%  recession {rates[worst]:.2f}% ({quarter_name(worst)})")


def lead(archive):
    cards, jobless = study.load(archive)
    for title, target, leader in (("charge-offs explained by unemployment", cards, jobless), ("unemployment explained by charge-offs", jobless, cards)):
        first, last, n, (constant, own, other) = study.lead(target, leader)
        print(f"{title}, {quarter_name(first)} to {quarter_name(last)}, {n} quarters")
        for name, e in (("constant", constant), ("own last change", own), ("the other's last change", other)):
            print(f"  {name:<25}{e.value:7.3f}  [{e.low:6.3f}, {e.high:6.3f}]  {e.sign}")


def forecast(archive):
    cases = (("cards, unemployment, next quarter (the test)", study.CARD_LOSSES, study.UNEMPLOYMENT, 1),
             ("cards, unemployment, four quarters ahead (no verdict)", study.CARD_LOSSES, study.UNEMPLOYMENT, 4),
             ("all consumer loans, unemployment, next quarter (no verdict)", study.CONSUMER_LOSSES, study.UNEMPLOYMENT, 1),
             ("cards, delinquency, next quarter (no verdict)", study.CARD_LOSSES, study.CARD_ARREARS, 1))
    for title, target, leader, horizon in cases:
        scores, naive, model = study.forecast(*study.load(archive, target, leader), horizon)
        print(f"{title}: {quarter_name(min(naive))} to {quarter_name(max(naive))}")
        print("  period     quarters  RMSE naive  momentum   model   squared error saved: against naive     against momentum")
        for s in scores:
            print(f"  {s.period:<11}{s.quarters:8}{s.naive:12.3f}{s.momentum:10.3f}{s.model:8.3f}   "
                  + "   ".join(f"{e.value:7.3f} [{e.low:6.3f}, {e.high:6.3f}]" for e in (s.against_naive, s.against_momentum)))
        if horizon == 1 and leader == study.UNEMPLOYMENT and target == study.CARD_LOSSES:
            print(f"  verdicts: against naive {scores[0].against_naive.sign}; against momentum {scores[0].against_momentum.sign}")


def main():
    ap = argparse.ArgumentParser(prog="assetbacked", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("value", "assumptions", "calibrate", "lead", "forecast"))
    ap.add_argument("--data", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "abs"))
    ap.add_argument("--flat", type=float, help="use a flat curve at this yield, e.g. 0.04, in place of Treasury yields")
    a = ap.parse_args()
    archive = Fred(a.data)
    if a.command == "value":
        value(archive, a.flat)
    elif a.command == "assumptions":
        assumptions()
    else:
        {"calibrate": calibrate, "lead": lead, "forecast": forecast}[a.command](archive)


if __name__ == "__main__":
    main()
