"""python3 -m mbs value | hedge | sensitivity | basis

  value        model price and risk of new 30-year pools at several coupons
  hedge        2-, 5- and 10-year Treasury futures against one pool, and what is left when rates move
  sensitivity  the same pool under other assumptions
  basis        how well mortgage rates follow Treasury yields (real data)

Research only: it places no orders. No mortgage price is used anywhere; prepayments, volatility and OAS are assumptions (docs/MBS.md)."""
import argparse
import os

from .adapters.fred import FredRates
from .application import analysis, basis_study
from .domain.valuation import BASIS_POINT, assess

HERE = os.path.dirname(os.path.abspath(__file__))


def risk_line(name, r):
    keys = "  ".join(f"{k}y {v:.4f}" for k, v in r.key_dv01s.items())
    return (f"{name:<18}{r.price:8.3f} +/-{1.96 * r.price_error:.3f}  option {r.option_cost:5.2f}  life {r.average_life:4.1f}  "
            f"duration {r.duration:5.2f} +/-{1.96 * r.duration_error:.2f}  convexity {r.convexity:6.0f}  DV01 {keys}")


def finding_line(f):
    ratios = ", ".join(f"{b:.2f}" for b in f.ratios)
    parts = "  ".join(f"{p.removed:4.0%} ({p.hedged / BASIS_POINT:.1f})" for p in f.parts)
    return (f"{f.hedge:<28}{f.weeks:>3} wk  ratios {ratios:<17} fit {f.fit.removed:4.0%} ({f.fit.count})   test {f.test.removed:4.0%} ({f.test.count}): "
            f"{f.test.unhedged / BASIS_POINT:5.1f} -> {f.test.hedged / BASIS_POINT:4.1f} bp   by part {parts}")


def basis(archive):
    print("Mortgage survey against Treasury yields. Share of variance removed by a hedge fitted on 2000-2014, root mean square in basis points.\n"
          "Parts of the test: 2015-2019, 2020-2021, 2022 on.")
    for f in basis_study.study(archive) + [basis_study.lateness(archive), basis_study.same_day(archive)]:
        print(finding_line(f))


def show_market(market):
    print(f"{market.day}: 2-, 5-, 10-year {', '.join(f'{market.yields[y]:.2%}' for y in (2, 5, 10))}; mortgage survey {market.mortgage_rate:.2%} ({market.surveyed})\n"
          f"ASSUMED: OAS {analysis.OAS / BASIS_POINT:.0f} bp, volatility {analysis.VOLATILITY:.2%} (10-year yield, realised: {market.realised_volatility:.2%}), "
          f"fees {analysis.FEES:.2%}, prepayment model not calibrated. Prices are not quotes; +/- is simulation error only.\n")


def main():
    ap = argparse.ArgumentParser(prog="mbs", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("value", "hedge", "sensitivity", "basis"))
    ap.add_argument("--data", default=os.path.join(HERE, "..", "data", "mbs"))
    ap.add_argument("--refresh", action="store_true", help="download the rates again")
    ap.add_argument("--coupon", type=float, default=6.5, help="coupon of the hedged pool, percent")
    ap.add_argument("--face", type=float, default=10_000_000, help="dollars of balance")
    ap.add_argument("--pairs", type=int, default=400, help="mirrored pairs of simulated paths")
    a = ap.parse_args()
    archive = FredRates(a.data, a.refresh)
    if a.command == "basis":
        basis(archive)
        return
    market = analysis.load_market(archive)
    show_market(market)
    model, pool = analysis.pricing_model(market, a.pairs), analysis.new_pool(market, a.coupon / 100)
    if a.command == "value":
        for coupon in (0.055, 0.06, 0.065, 0.07):
            print(risk_line(f"{coupon:.1%}", assess(model, analysis.new_pool(market, coupon), analysis.OAS)))
        return
    if a.command == "sensitivity":
        for name, report in analysis.sensitivity(market, pool, a.pairs).items():
            print(risk_line(name, report))
        return
    report = assess(model, pool, analysis.OAS)
    print(risk_line(f"{a.coupon:.1f}%", report))
    hedge = analysis.hedge(model, pool, report, a.face, analysis.futures(market))
    for f, n in hedge.contracts.items():
        print(f"{f.name:<8} {n:+5d} contracts   assumed cheapest note: {f.years} years, {f.coupon:.3%}, factor {f.conversion_factor:.4f}")
    before = sum(report.key_dv01s.values()) * a.face / 100
    print(f"DV01 before ${before:,.0f}; left over, $ a basis point: " + ", ".join(f"{k}y {v:+.0f}" for k, v in hedge.left_over.items()))
    print(f"\n{'move':>6}{'pool':>14}{'futures':>14}{'net':>14}   (dollars on {a.face:,.0f} of balance)")
    for o in analysis.scenarios(model, pool, a.face, hedge.contracts):
        print(f"{o.move / BASIS_POINT:+6.0f}{o.mortgage:+14,.0f}{o.futures:+14,.0f}{o.net:+14,.0f}")


if __name__ == "__main__":
    main()
