"""Run: python3 -m unittest mbs.tests.test_mbs"""
import datetime as dt
import math
import os
import tempfile
import unittest
from statistics import NormalDist, fmean, stdev
from unittest import mock

from ..adapters import fred
from ..application import analysis, basis_study
from ..domain.basis import aligned_levels, changes, hedge_ratios, leftover, survey_days
from ..domain.cashflows import NO_DELAY, Pool, average_life, cpr_from_smm, project, psa_cpr, smm_from_cpr
from ..domain.curve import ZeroCurve, curve_from_par_yields, key_shift
from ..domain.hedging import NoteFuture, conversion_factor, futures_gain, hedge_contracts, hedge_keys, solve
from ..domain.prepayment import ConstantSpeed, PrepaymentModel
from ..domain.shortrate import MONTH, HullWhite, MortgageLink
from ..domain.valuation import KEYS, PricingModel, RateModel, assess, key_dv01s

CURVE = curve_from_par_yields({0.25: 0.045, 1: 0.044, 2: 0.043, 5: 0.044, 10: 0.047, 30: 0.051})


def pricing(prepayment=PrepaymentModel(), volatility=0.01, reversion=0.03, pairs=60, seed=7, curve=CURVE, rate=0.065):
    return PricingModel(curve, RateModel(volatility, reversion, pairs, seed), MortgageLink.through(curve, rate), prepayment)


class CashFlows(unittest.TestCase):
    def test_psa_convention(self):
        self.assertEqual([round(psa_cpr(100, m), 6) for m in (1, 15, 30, 31, 300)], [0.002, 0.03, 0.06, 0.06, 0.06])
        self.assertAlmostEqual(psa_cpr(150, 10), 0.03)
        self.assertAlmostEqual(smm_from_cpr(0.06), 0.005143, places=6)
        self.assertAlmostEqual(cpr_from_smm(smm_from_cpr(0.37)), 0.37)

    def test_first_month_of_the_textbook_pool(self):
        # Fabozzi's example: 400 million, 7.5% coupon, 8.125% borrowers' rate, 357 months left, 165 PSA
        pool = Pool(0.075, 0.08125, 357, 3)
        first = project(pool, [smm_from_cpr(psa_cpr(165, 3 + k)) for k in range(1, 358)], 400e6)[0]
        for value, book in ((first.interest, 2_500_000), (first.scheduled, 267_535), (first.prepaid, 442_389), (first.to_investor, 3_209_923)):
            self.assertAlmostEqual(value, book, delta=1)

    def test_principal_is_conserved(self):
        pool = Pool(0.06, 0.0675, 340, 20)
        flows = project(pool, PrepaymentModel().smms(pool, [0.05] * 340), 1000)
        self.assertAlmostEqual(sum(f.scheduled + f.prepaid for f in flows), 1000, places=8)
        self.assertAlmostEqual(flows[-1].balance, 0, places=8)
        self.assertTrue(all(f.scheduled >= 0 and f.prepaid >= -1e-9 and f.balance >= -1e-9 for f in flows))
        balances = [1000] + [f.balance for f in flows]
        for before, f in zip(balances, flows):
            self.assertAlmostEqual(f.interest + f.fees, before * 0.0675 / 12)

    def test_average_life_without_prepayments_is_the_annuity_identity(self):
        # Total interest = rate x sum of balances = payments less principal
        payment = 0.005 / (1 - 1.005 ** -360)
        self.assertAlmostEqual(average_life(project(Pool(0.06, 0.06), [0.0] * 360)), (360 * payment - 1) / 0.06)

    def test_impossible_pools_are_refused(self):
        for bad in (dict(coupon=0.07, wac=0.06), dict(coupon=0.05, wac=0.06, remaining=0), dict(coupon=0.05, wac=0.06, delay_days=0)):
            with self.assertRaises(ValueError):
                Pool(**bad)


class Prepayment(unittest.TestCase):
    model = PrepaymentModel()

    def test_faster_with_incentive_and_slower_with_burnout_and_youth(self):
        speeds = [self.model.cpr(i / 1000, 60, 6, 1.0) for i in range(-20, 31)]
        self.assertEqual(speeds, sorted(speeds))
        self.assertLess(self.model.cpr(0.02, 60, 6, 0.3), self.model.cpr(0.02, 60, 6, 1.0))
        self.assertLess(self.model.cpr(0.02, 3, 6, 1.0), self.model.cpr(0.02, 60, 6, 1.0))

    def test_far_out_of_the_money_leaves_turnover(self):
        self.assertAlmostEqual(fmean(self.model.cpr(-0.05, 60, m, 1.0) for m in range(1, 13)), 0.06, delta=0.0003)

    def test_borrowers_react_only_after_the_lag(self):
        pool = Pool(0.06, 0.0675, 24)
        calm, shock = [0.07] * 24, [0.07] * 10 + [0.03] * 14
        a, b = self.model.smms(pool, calm), self.model.smms(pool, shock)
        self.assertEqual(a[:11], b[:11])
        self.assertGreater(b[11], a[11])


class Curve(unittest.TestCase):
    def test_par_bonds_are_worth_par(self):
        for years, y in ((1, 0.044), (2, 0.043), (5, 0.044), (10, 0.047), (30, 0.051)):
            self.assertAlmostEqual(CURVE.bond(y, years), 1, places=10)

    def test_key_shifts_add_up_to_a_parallel_move(self):
        moved = CURVE
        for k in KEYS:
            moved = moved.shifted(key_shift(KEYS, k, 0.001))
        for t in (0.5, 2, 3.7, 8, 17, 40):
            self.assertAlmostEqual(moved.discount(t), CURVE.moved(0.001).discount(t), places=14)


class ShortRate(unittest.TestCase):
    model = HullWhite(CURVE, 0.012, 0.05, 120, 120)

    def expected(self, payoff, month, model=None):
        """Average discounted payoff(x) at `month`, and its standard error over mirrored pairs."""
        model = model or self.model
        values = [math.exp(-sum(model.drift(i) + x[i] * MONTH for i in range(month))) * payoff(x[month]) for x in model.paths(2000, 3)]
        pairs = [(a + b) / 2 for a, b in zip(values[::2], values[1::2])]
        return fmean(pairs), stdev(pairs) / len(pairs) ** 0.5

    def test_reprices_the_curve_before_any_rescaling(self):
        for month in (12, 60, 120):
            value, error = self.expected(lambda x: 1.0, month)
            self.assertLess(abs(value - CURVE.discount(month / 12)), 4 * error)

    def test_later_bond_prices_are_arbitrage_free(self):
        level, slope = self.model.yield_line(60, 60)
        value, error = self.expected(lambda x: math.exp(-5 * (level + slope * x)), 60)
        self.assertLess(abs(value - CURVE.discount(10)), 4 * error)

    def test_without_volatility_yields_are_the_forwards(self):
        level, _ = HullWhite(CURVE, 0.0, 0.0, 120, 120).yield_line(36, 60)
        self.assertAlmostEqual(level, math.log(CURVE.discount(3) / CURVE.discount(8)) / 5)

    def test_bond_option_matches_the_closed_form(self):
        # Call after 5 years on a zero-coupon bond then having 5 years left; Ho-Lee, so the bond's log volatility is 0.01 x 5 x sqrt(5)
        model = HullWhite(CURVE, 0.01, 0.0, 60, 60)
        early, late = CURVE.discount(5), CURVE.discount(10)
        strike, spread = late / early, 0.01 * 5 * 5 ** 0.5
        closed = late * (2 * NormalDist().cdf(spread / 2) - 1)
        level, slope = model.yield_line(60, 60)
        value, error = self.expected(lambda x: max(0.0, math.exp(-5 * (level + slope * x)) - strike), 60, model)
        self.assertLess(error, closed / 40)
        self.assertLess(abs(value - closed), 4 * error)


def lattice_value(pool, curve, volatility, rates, smm=None):
    """A second pricing method: a recombining Ho-Lee tree, for pools whose speed depends only on the month and the mortgage rate.

    `smm(k, mortgage rate)`; without it the borrowers repay whenever that is best for them, the worst case for the investor.
    `rates`: (level, slope) of the mortgage rate for each month."""
    n, step = pool.remaining, volatility * math.sqrt(MONTH)
    drifts, states = [], [1.0]
    for i in range(n):  # today's value of one dollar in each state gives the drift that reprices the curve
        a = math.log(sum(s * math.exp(-(2 * j - i) * step * MONTH) for j, s in enumerate(states)) / curve.discount((i + 1) * MONTH))
        drifts.append(a)
        following = [0.0] * (i + 2)
        for j, s in enumerate(states):
            half = s * math.exp(-a - (2 * j - i) * step * MONTH) / 2
            following[j] += half
            following[j + 1] += half
        states = following
    shares, later = pool.scheduled_shares(), [0.0] * (n + 1)
    for i in reversed(range(n)):
        now = []
        for j in range(i + 1):
            x = (2 * j - i) * step
            keep, ahead = 1 - shares[i], (later[j] + later[j + 1]) / 2
            if smm is None:
                rest = keep * min(1.0, ahead)
            else:
                speed = smm(i, rates[i][0] + rates[i][1] * x)
                rest = keep * (speed + (1 - speed) * ahead)
            now.append(math.exp(-drifts[i] - x * MONTH) * (pool.coupon / 12 + shares[i] + rest))
        later = now
    return 100 * later[0]


class Value(unittest.TestCase):
    def test_without_prepayment_and_volatility_it_is_an_annuity(self):
        pool, rate = Pool(0.06, 0.06, delay_days=NO_DELAY), 0.05
        payment, v = 100 * 0.005 / (1 - 1.005 ** -360), math.exp(-rate / 12)
        annuity = payment * v * (1 - v ** 360) / (1 - v)
        model = pricing(ConstantSpeed(), 0.0, curve=ZeroCurve.flat(rate))
        self.assertAlmostEqual(model.value(pool).price(), annuity, places=8)
        # UMBS pay 24 days after the month ends; an OAS is worth the same as that much more yield
        self.assertAlmostEqual(model.value(Pool(0.06, 0.06)).price(), annuity * math.exp(-rate * 24 / 360), places=8)
        self.assertAlmostEqual(model.value(pool).price(0.01), pricing(ConstantSpeed(), 0.0, curve=ZeroCurve.flat(0.06)).value(pool).price(), places=8)

    def test_volatility_does_not_matter_when_cash_flows_are_fixed(self):
        pool = Pool(0.06, 0.0675, 120)
        still, moving = (pricing(ConstantSpeed(0.1), v, pairs=5).value(pool) for v in (0.0, 0.015))
        self.assertAlmostEqual(still.price(0.004), moving.price(0.004), places=9)
        self.assertAlmostEqual(moving.standard_error(), 0, places=9)

    def test_agrees_with_a_tree(self):
        pool, prepayment = Pool(0.06, 0.0675, 120, 40, delay_days=NO_DELAY), PrepaymentModel(burnout_floor=1.0, lag=0)
        model = pricing(prepayment, reversion=0.0, pairs=400)
        lines = list(model.link.lines(model.short_rate(120), 120))
        tree = lattice_value(pool, CURVE, 0.01, lines, lambda k, r: smm_from_cpr(prepayment.cpr(pool.wac - r, 41 + k, 1 + k, 1.0)))
        value = model.value(pool)
        self.assertLess(value.standard_error(), 0.1)
        self.assertLess(abs(value.price() - tree), 4 * value.standard_error() + 0.01)
        # No behaviour can hurt the investor more than borrowers who always choose what is best for themselves
        self.assertGreater(value.price(), lattice_value(pool, CURVE, 0.01, lines))

    def test_option_costs_something_and_more_with_volatility(self):
        for coupon in (0.055, 0.0625, 0.07):
            pool = Pool(coupon, coupon + 0.0075, 180, 12)
            prices = [pricing(volatility=v).value(pool).price(0.004) for v in (0.0, 0.007, 0.014)]
            self.assertGreater(prices[2], 100 if coupon == 0.07 else 0)  # the last one is a premium pool throughout
            self.assertGreater(prices[0], prices[1])
            self.assertGreater(prices[1], prices[2])

    def test_oas_inverts_the_price(self):
        value = pricing(pairs=20).value(Pool(0.06, 0.0675, 120))
        self.assertAlmostEqual(value.oas(value.price(0.0055)), 0.0055, places=9)
        with self.assertRaises(ValueError):
            value.oas(1e6)

    def test_reported_error_is_the_scatter_between_seeds(self):
        pool = Pool(0.065, 0.0725, 90, 12)
        values = [pricing(pairs=30, seed=s).value(pool) for s in range(24)]
        scatter, reported = stdev(v.price() for v in values), fmean(v.standard_error() for v in values)
        self.assertGreater(reported, 0)
        self.assertTrue(0.6 < scatter / reported < 1.5, scatter / reported)


class Risk(unittest.TestCase):
    def test_duration_and_convexity_of_fixed_cash_flows(self):
        # With fixed cash flows they are the average and the average square of the payment times, weighted by present value
        pool, bump = Pool(0.06, 0.0675, 240, delay_days=55), 1e-4
        report = assess(pricing(ConstantSpeed(0.08), 0.0), pool, 0.003, bump)
        flows = project(pool, [smm_from_cpr(0.08)] * 240)
        times = [(k + 0.8) / 12 for k in range(1, 241)]
        worth = [f.to_investor * CURVE.discount(t) * math.exp(-0.003 * t) for f, t in zip(flows, times)]
        self.assertAlmostEqual(report.duration, sum(w * t for w, t in zip(worth, times)) / sum(worth), places=5)
        self.assertAlmostEqual(report.convexity, sum(w * t * t for w, t in zip(worth, times)) / sum(worth), places=2)

    def test_mortgage_is_shorter_and_negatively_convex(self):
        pool = Pool(0.065, 0.0725, 240)
        report, fixed = assess(pricing(), pool, 0.004), assess(pricing(ConstantSpeed(0.06), 0.0), pool, 0.004)
        self.assertLess(report.duration, fixed.duration)
        self.assertLess(report.convexity, 0)
        self.assertGreater(fixed.convexity, 0)
        self.assertGreater(report.option_cost, 0)
        self.assertGreater(report.duration_error, 0)
        self.assertAlmostEqual(sum(report.key_dv01s.values()), report.duration * report.price * 1e-4, delta=0.001)


class Hedging(unittest.TestCase):
    notes = [NoteFuture("2", 200_000, 1.85, 0.0425), NoteFuture("5", 100_000, 4.3, 0.04375), NoteFuture("10", 100_000, 6.75, 0.045, True)]

    def test_conversion_factor(self):
        def at_six(coupon, periods):
            return coupon / 2 * (1 - 1.03 ** -periods) / 0.03 + 1.03 ** -periods
        for quarterly in (True, False):
            self.assertAlmostEqual(conversion_factor(0.06, 7, quarterly), 1.0)
            self.assertAlmostEqual(conversion_factor(0.04, 10, quarterly), at_six(0.04, 20), places=4)
            self.assertAlmostEqual(conversion_factor(0.04, 6.5, quarterly), at_six(0.04, 13), places=4)
            # Between coupon dates: half a period's growth, less the coupon already earned
            self.assertAlmostEqual(conversion_factor(0.04, 6.75, quarterly), (at_six(0.04, 13) + 0.02) / 1.03 ** 0.5 - 0.01, places=4)

    def test_solve(self):
        for got, want in zip(solve([[0, 2, 1], [1, 1, 0], [3, 0, 1]], [7, 3, 6]), (1, 2, 3)):
            self.assertAlmostEqual(got, want)
        with self.assertRaises(ValueError):
            solve([[1, 1], [2, 2]], [1, 2])

    def test_a_contract_hedges_itself(self):
        risk = key_dv01s(self.notes[1].value_on, CURVE, keys=hedge_keys(self.notes))
        self.assertEqual([round(n, 6) + 0.0 for n in hedge_contracts(risk, self.notes, CURVE).values()], [0, -1, 0])

    def test_hedged_pool_loses_both_ways_and_the_hedge_helps(self):
        model, pool = pricing(pairs=40), Pool(0.065, 0.0725, 240)
        risk = key_dv01s(lambda c: 1e5 * model.on(c).value(pool).price(0.004), CURVE, keys=hedge_keys(self.notes))
        contracts = hedge_contracts(risk, self.notes, CURVE)
        self.assertTrue(all(n < 0 for n in contracts.values()))
        for o in analysis.scenarios(model, pool, 1e7, contracts, 0.004, (-0.01, 0.01)):
            self.assertLess(o.net, 0)
            self.assertLess(abs(o.net), abs(o.mortgage))
        self.assertEqual(futures_gain(contracts, CURVE, CURVE), 0)


class Basis(unittest.TestCase):
    def test_survey_days_end_before_publication(self):
        self.assertEqual(survey_days(dt.date(2026, 12, 17)), (dt.date(2026, 12, 10), dt.date(2026, 12, 16)))
        self.assertEqual(survey_days(dt.date(2015, 6, 11)), (dt.date(2015, 6, 8), dt.date(2015, 6, 10)))
        self.assertEqual(survey_days(dt.date(2001, 6, 15)), (dt.date(2001, 6, 11), dt.date(2001, 6, 13)))   # dated Friday
        self.assertEqual(survey_days(dt.date(2015, 11, 25)), (dt.date(2015, 11, 23), dt.date(2015, 11, 24)))  # Wednesday before a holiday

    def test_a_yield_from_publication_day_changes_nothing(self):
        published = [dt.date(2023, 1, 5) + dt.timedelta(7 * i) for i in range(4)]
        yields = {dt.date(2022, 12, 1) + dt.timedelta(i): 0.04 + i / 1e5 for i in range(80)}
        rows = aligned_levels({published[-1]: 0.06}, [yields])
        changed = {d: v if d < published[-1] else 9.0 for d, v in yields.items()}
        self.assertEqual(rows, aligned_levels({published[-1]: 0.06}, [changed]))

    def test_ratios_and_leftover_are_recovered(self):
        noise = NormalDist().samples(1500, seed=2)
        sample = [(None, 0.5 * a - 0.2 * b + 0.3 * e, (a, b)) for a, b, e in zip(noise[:500], noise[500:1000], noise[1000:])]
        ratios = hedge_ratios(sample)
        self.assertAlmostEqual(ratios[0], 0.5, delta=0.05)
        self.assertAlmostEqual(ratios[1], -0.2, delta=0.05)
        self.assertAlmostEqual(leftover(sample, (0.5, -0.2)).removed, 0.29 / 0.38, delta=0.05)

    def test_changes_do_not_overlap_or_cross_gaps(self):
        days = [dt.date(2020, 1, 2) + dt.timedelta(7 * i) for i in (0, 1, 2, 3, 4, 20, 21)]
        rows = [(d, float(i), (float(i),)) for i, d in enumerate(days)]
        self.assertEqual([c[0] for c in changes(rows, 2)], [days[2], days[4]])
        self.assertEqual([c[0] for c in changes(rows, 1)], [days[i] for i in (1, 2, 3, 4, 6)])


class MadeUpRates:
    """Rate archive port: a mortgage survey that is exactly the 10-year yield over its days plus 2%."""

    def series(self, name):
        days = [dt.date(1999, 12, 1) + dt.timedelta(i) for i in range(10000)]
        level = {"DGS2": 0.040, "DGS5": 0.042, "DGS10": 0.045, "DGS30": 0.05}.get(name, 0.044)
        speed = {"DGS2": 40, "DGS5": 90}.get(name, 150)
        yields = {d: level + 0.005 * math.sin(i / speed) for i, d in enumerate(days) if d.weekday() < 5}
        if name != analysis.MORTGAGE:
            return yields
        out = {}
        for d in days[10:]:
            if d.weekday() == 3:
                first, last = survey_days(d)
                out[d] = 0.02 + fmean(yields[first + dt.timedelta(i)] for i in range((last - first).days + 1) if first + dt.timedelta(i) in yields)
        return out


class Outside(unittest.TestCase):
    def test_study_finds_a_perfect_hedge_where_there_is_one(self):
        for finding in basis_study.study(MadeUpRates()):
            self.assertAlmostEqual(finding.ratios[-1], 1, places=4)
            self.assertGreater(finding.test.removed, 0.9999)
        self.assertLess(basis_study.same_day(MadeUpRates()).test.removed, 0.9999)

    def test_from_market_to_hedge(self):
        market = analysis.load_market(MadeUpRates())
        model, pool = analysis.pricing_model(market, 10), analysis.new_pool(market, 0.06)
        report = assess(model, pool, analysis.OAS)
        hedge = analysis.hedge(model, pool, report, 1e7, analysis.futures(market))
        self.assertAlmostEqual(model.link.through(market.curve, market.mortgage_rate).spread, model.link.spread)
        self.assertLess(abs(sum(hedge.left_over.values())), 100)  # of about 4,500 dollars a basis point

    def test_fred_file(self):
        self.assertEqual(fred.parse("observation_date,X\n2026-12-24,5.04\n2026-12-25,\n2026-12-28,.\n"), {dt.date(2026, 12, 24): 0.0504})
        with self.assertRaises(ValueError):
            fred.parse("<html>refused</html>")

    def test_one_retry_then_the_refusal_stands(self):
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(fred.time, "sleep") as sleep, \
                mock.patch.object(fred.urllib.request, "urlopen", side_effect=TimeoutError) as asked:
            with self.assertRaises(TimeoutError):
                fred.FredRates(folder).series("DGS10")
            self.assertEqual((asked.call_count, sleep.call_args.args, os.listdir(folder)), (2, (30,), []))


if __name__ == "__main__":
    unittest.main()
