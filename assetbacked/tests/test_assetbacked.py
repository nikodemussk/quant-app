"""Run: python3 -m unittest assetbacked.tests.test_assetbacked"""
import datetime as dt
import random
import unittest
from dataclasses import replace

from ..adapters.fred import parse
from ..application import deals, study
from ..domain.collateral import AutoLoss, AutoPool, CardLoss, CardPool, PoolMonth, abs_from_smm, net_loss, smm_from_abs
from ..domain.forecast import Model, quarter, quarterly_mean
from ..domain.regression import fit, mean
from ..domain.scenarios import AUTO_NOTES, AUTO_POOL, CARD_NOTES, CARD_POOL, SCENARIOS
from ..domain.structure import Structure, Tranche, distribute
from ..domain.valuation import (ZeroCurve, average_life, bond_equivalent, first_loss, spread_at, spread_duration, value_at_spread,
                                value_at_yield, yield_at)

DOLLAR = 100
NOTHING = AutoLoss(0.0, 0.5, 0, 0.0, (1.0,))


def one_payment(balance, lost):
    """A pool without interest that pays once, less what was lost."""
    return PoolMonth(0, balance - lost, 0, lost, 0, 0, 0, 0)


class Collateral(unittest.TestCase):
    def test_no_loss_no_prepayment_is_an_annuity(self):
        # $100,000 at 6% over 60 months pays $1,933.28 a month (any loan calculator).
        months = AutoPool(100_000 * DOLLAR, 0.06, 60).project(NOTHING)
        self.assertEqual(len(months), 60)
        for m in months[:-1]:
            self.assertAlmostEqual(m.interest + m.principal, 193_328, delta=1)
        self.assertAlmostEqual(months[-1].interest + months[-1].principal, 193_328, delta=60)
        self.assertEqual(sum(m.principal for m in months), 100_000 * DOLLAR)
        self.assertEqual(months[-1].balance, 0)

    def test_abs_speed_and_smm(self):
        # The textbook case: 1.5% ABS in month 21 is 0.015 / (1 - 0.015 x 20) = 2.142857% of the loans still there.
        self.assertAlmostEqual(smm_from_abs(0.015, 21), 0.02142857, 8)
        self.assertEqual(smm_from_abs(0.015, 1), 0.015)
        self.assertEqual(smm_from_abs(0.0, 40), 0.0)
        for age in (1, 7, 30):
            self.assertAlmostEqual(abs_from_smm(smm_from_abs(0.013, age), age), 0.013, 12)
        self.assertEqual(smm_from_abs(0.02, 51), 1.0)

    def test_abs_speed_prepays_the_same_number_of_original_loans_each_month(self):
        loans = 1000.0
        for age in range(1, 60):
            gone = loans * smm_from_abs(0.01, age)
            self.assertAlmostEqual(gone, 10.0, 9)
            loans -= gone

    def test_pool_balance_adds_up_and_reaches_the_net_loss(self):
        loss = AutoLoss(0.03, 0.4, 5, 0.012, (0.5, 0.3, 0.2))
        months, balance = AUTO_POOL.project(loss), AUTO_POOL.balance
        for m in months:
            balance -= m.principal + m.defaulted
            self.assertEqual(balance, m.balance)
        self.assertEqual(balance, 0)
        self.assertAlmostEqual(net_loss(months, AUTO_POOL.balance), 0.03, 8)
        self.assertEqual([m.recovery for m in months[:5]], [0] * 5)
        self.assertEqual(months[5].recovery, round(0.4 * months[0].defaulted))

    def test_card_pool_revolves_level_then_repays(self):
        pool = CardPool(1_000_000 * DOLLAR, 12, 0.05)
        months = pool.project(CardLoss((0.04,), 0.20, 0.25))
        self.assertTrue(all(m.balance == pool.balance for m in months[:12]))
        self.assertAlmostEqual(months[12].principal, 0.25 * (1 - 0.04 / 12) * pool.balance, delta=1)
        balance = pool.balance
        for m in months:
            balance += m.purchased - m.principal - m.defaulted
            self.assertEqual(balance, m.balance)
        self.assertEqual(balance, 0)

    def test_early_amortisation_needs_a_negative_three_month_average(self):
        pool = CardPool(1_000_000 * DOLLAR, 36, 0.05)       # spread = 18% - charge-offs - 2% - 5%
        self.assertIsNone(pool.early_amortisation(CardLoss((0.11,), 0.18, 0.2)))
        self.assertEqual(pool.early_amortisation(CardLoss((0.12,), 0.18, 0.2)), 3)
        self.assertEqual(pool.early_amortisation(CardLoss((0.05,) * 6 + (0.14,), 0.18, 0.2)), 9)   # +6 -3 -3 is not below zero
        months = pool.project(CardLoss((0.05,) * 6 + (0.14,), 0.18, 0.2))
        self.assertGreater(months[8].purchased, 0)
        self.assertTrue(all(m.purchased == 0 for m in months[9:]))


class Waterfall(unittest.TestCase):
    def check(self, outcome, collections, structure):
        self.assertTrue(all(m.leak == 0 for m in outcome.months))
        self.assertTrue(all(min((m.servicing, m.residual, m.reserve_after) + m.interest + m.principal) >= 0 for m in outcome.months))
        paid = sum(m.servicing + sum(m.interest) + sum(m.principal) + m.residual for m in outcome.months)
        self.assertEqual(paid, collections + structure.reserve)
        self.assertEqual(outcome.months[-1].reserve_after, 0)
        unpaid = outcome.unpaid
        for i, senior in enumerate(unpaid[:-1]):       # a note is short only if the one below has lost all its remaining principal
            if senior:
                self.assertGreaterEqual(unpaid[i + 1], structure.tranches[i + 1].size)

    def test_every_cent_in_every_scenario_and_loss_level(self):
        for s in SCENARIOS:
            for multiple in (0, 1, 3, 6, 9, 12, 20):
                loss = replace(s.auto, net_loss=min(s.auto.net_loss * multiple, 1 - s.auto.recovery))
                outcome, months = deals.run_auto(loss)
                self.check(outcome, sum(m.cash for m in months), AUTO_NOTES)
                outcome, months = deals.run_card(s.card.scaled(multiple))
                self.check(outcome, sum(m.cash for m in months), CARD_NOTES)

    def test_random_structures_leak_nothing(self):
        rng = random.Random(7)
        for _ in range(60):
            sizes = [rng.randrange(1, 40_000_00) for _ in range(3)]
            pool = AutoPool(sum(sizes) + rng.randrange(0, 10_000_00), rng.uniform(0, 0.2), rng.randrange(12, 60), rng.randrange(0, 12))
            structure = Structure(tuple(Tranche(n, s, rng.uniform(0, 0.1)) for n, s in zip("ABC", sizes)), rng.randrange(0, 500_000),
                                  rng.randrange(0, 1_000_000), ((3, rng.uniform(0, 0.1)),))
            months = pool.project(AutoLoss(rng.uniform(0, 0.5), 0.4, rng.randrange(0, 9), rng.uniform(0, 0.02), (1.0,)))
            self.check(distribute(structure, months, pool.balance), sum(m.cash for m in months), structure)

    def test_losses_reach_the_notes_from_the_bottom(self):
        # One payment, no interest: $100 of loans, notes of 60, 20 and 10, so 10 of overcollateral. The arithmetic is by hand.
        structure = Structure((Tranche("A", 6000, 0.0), Tranche("B", 2000, 0.0), Tranche("C", 1000, 0.0)))
        for lost, expected in ((1000, (0, 0, 0)), (1500, (0, 0, 500)), (2500, (0, 500, 1000)), (4500, (500, 2000, 1000))):
            self.assertEqual(distribute(structure, [one_payment(10_000, lost)], 10_000).unpaid, expected)

    def test_trigger_turns_excess_spread_into_principal(self):
        loss = SCENARIOS[0].auto
        with_it, without = (deals.run_auto(loss, replace(AUTO_NOTES, loss_trigger=t))[0] for t in (((1, 0.005),), ()))
        self.assertIsNotNone(with_it.triggered)
        self.assertIsNone(without.triggered)
        k = with_it.triggered
        self.assertLess(sum(with_it.months[k + 24].notes), sum(without.months[k + 24].notes))
        self.assertEqual(sum(m.residual for m in with_it.months[k:k + 24]), 0)
        self.assertTrue(all(m.turbo for m in with_it.months[k - 1:]))


class Valuation(unittest.TestCase):
    BULLET = [(m, 0.5) for m in range(1, 60)] + [(60, 100.5)]       # 6% a year, monthly, five years

    def test_price_at_own_yield_is_par(self):
        self.assertAlmostEqual(value_at_yield(self.BULLET, bond_equivalent(0.005)), 100, 10)
        self.assertAlmostEqual(yield_at(self.BULLET, 100), 2 * (1.005 ** 6 - 1), 10)

    def test_every_unharmed_note_yields_its_coupon_at_par(self):
        for run, notes, loss in ((deals.run_auto, AUTO_NOTES, SCENARIOS[0].auto), (deals.run_card, CARD_NOTES, SCENARIOS[0].card)):
            outcome = run(loss)[0]
            for i, t in enumerate(notes.tranches):
                self.assertAlmostEqual(yield_at(outcome.flows(i), t.size), bond_equivalent(t.coupon / 12), 7)

    def test_life_of_a_bullet_is_its_maturity(self):
        self.assertEqual(average_life([(m, 0) for m in range(1, 60)] + [(60, 100)]), 5.0)
        self.assertEqual(average_life([(12, 50), (36, 50)]), 2.0)
        self.assertIsNone(average_life([(1, 0)]))

    def test_spread_on_a_flat_curve_is_the_difference_of_yields(self):
        curve = ZeroCurve.flat(bond_equivalent(0.04 / 12))
        self.assertAlmostEqual(spread_at(self.BULLET, curve, 100), 0.02, 9)
        # A zero-coupon payment at five years: duration = 5 / (1 + 6%/12).
        self.assertAlmostEqual(spread_duration([(60, 100)], curve, 0.02), 5 / 1.005, 5)
        self.assertAlmostEqual(value_at_spread([(60, 100)], curve, 0.02), 100 * 1.005 ** -60, 9)

    def test_curve_prices_the_par_bonds_it_came_from(self):
        par = {0.5: 0.04, 1: 0.041, 2: 0.045, 5: 0.05}
        curve = ZeroCurve.from_par_yields(par)
        for years, y in par.items():
            price = sum(y / 2 * curve.discount(6 * k) for k in range(1, int(2 * years) + 1)) + curve.discount(int(12 * years))
            self.assertAlmostEqual(price, 1.0, 12)
        self.assertTrue(all(curve.discount(m) > curve.discount(m + 1) for m in range(0, 90)))

    def test_a_note_that_pays_nothing_has_no_yield(self):
        self.assertIsNone(yield_at([(1, 0)], 100))


class BreakEven(unittest.TestCase):
    def test_simple_structure_by_hand(self):
        # No interest, no recovery, $1,000,000 of loans, notes of 700,000, 150,000 and 100,000. A base loss of 2% first costs C a dollar at
        # 50,001 lost, B at 150,001 and A at 300,001: 2.50005, 7.50005 and 15.00005 times base.
        balance = 1_000_000 * DOLLAR
        structure = Structure((Tranche("A", 70_000_000, 0.0), Tranche("B", 15_000_000, 0.0), Tranche("C", 10_000_000, 0.0)))

        def unpaid(i):
            return lambda multiple: distribute(structure, [one_payment(balance, round(balance * 0.02 * multiple))], balance).unpaid[i]

        for i, expected in enumerate((15.00005, 7.50005, 2.50005)):
            self.assertAlmostEqual(first_loss(unpaid(i), 50, 0.5, 1e-8), expected, 6)
        self.assertIsNone(first_loss(unpaid(0), 10, 0.5))

    def test_example_deals_break_from_the_bottom(self):
        for found in (deals.break_even_auto(SCENARIOS[0].auto), deals.break_even_card(SCENARIOS[0].card)):
            a, b, c = (x.multiple if x.multiple is not None else float("inf") for x in found)
            self.assertTrue(1 < c < b < a)


class Forecast(unittest.TestCase):
    def test_least_squares_by_hand(self):
        # Points (0,1) (1,3) (2,4): slope 1.5, constant 7/6.
        constant, slope = fit([(1, 0), (1, 1), (1, 2)], [1, 3, 4], 0)
        self.assertAlmostEqual(constant.value, 7 / 6)
        self.assertAlmostEqual(slope.value, 1.5)
        self.assertAlmostEqual(mean([1, 2, 3, 4], 0).error, (1.25 / 4) ** 0.5)     # no overlap: the plain error of a mean

    def test_newey_west_by_hand(self):
        # 1, 1, -1, -1: variance 1, neighbours' covariance 1/4 at weight 1/2 counted twice, so 1.25, over 4.
        self.assertAlmostEqual(mean([1, 1, -1, -1], 1).error, (1.25 / 4) ** 0.5)

    def test_unemployment_is_a_mean_of_at_least_two_months(self):
        got = quarterly_mean({dt.date(2020, 1, 1): 3.0, dt.date(2020, 2, 1): 4.0, dt.date(2020, 4, 1): 9.0})
        self.assertEqual(got, {quarter(2020, 1): 3.5})

    def test_forecast_uses_nothing_from_the_quarter_it_forecasts(self):
        series = {q: float(q * q % 7) for q in range(100, 120)}
        changed = {q: v if q < 110 else 99.0 for q, v in series.items()}
        for horizon in (1, 4):
            t = 110
            self.assertEqual(Model(horizon).inputs(t, series, series), Model(horizon).inputs(t, changed, changed))
        case = Model(4).cases(series, series, 113, 113)[0]
        self.assertEqual((case[0], case[2], case[3]), (113, series[109], series[113]))

    def test_a_planted_lead_is_found_and_pure_noise_is_not(self):
        rng = random.Random(3)
        first, n = quarter(1985, 1), 160
        jobless, losses, noise = {first: 5.0}, {first: 4.0, first + 1: 4.0}, {first: 4.0}
        for q in range(first + 1, first + n):
            jobless[q] = jobless[q - 1] + rng.gauss(0, 0.3)
            noise[q] = noise[q - 1] + rng.gauss(0, 0.3)
            if q > first + 1:
                losses[q] = losses[q - 1] + 0.8 * (jobless[q - 1] - jobless[q - 2]) + rng.gauss(0, 0.05)
        _, last, _, (_, _, b) = study.lead(losses, jobless)
        self.assertEqual(last, quarter(2009, 4))
        self.assertAlmostEqual(b.value, 0.8, delta=0.06)
        self.assertEqual(study.forecast(losses, jobless)[0][0].against_naive.sign, "above zero")
        self.assertNotEqual(study.forecast(noise, jobless)[0][0].against_naive.sign, "above zero")

    def test_fred_file(self):
        self.assertEqual(parse("observation_date,X\n2025-07-01,4.1\n2025-10-01,\n2026-01-01,.\n"), {dt.date(2025, 7, 1): 4.1})
        with self.assertRaises(ValueError):
            parse("<html>")


if __name__ == "__main__":
    unittest.main()
