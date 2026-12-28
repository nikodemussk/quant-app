# Quoting experiments: queue value and fee-aware quotes

**Everything here runs on synthetic flow. It shows whether the code does what the model says; it says nothing about
real profit.** Both features are off by default and stay off whatever the numbers below say, until they have been
tested on recorded days.

## Plan (written and committed before any variant was run)

### Hypotheses

| | Variant | Expected |
| --- | --- | --- |
| H1 | `hold`: keep a resting order when its queue place is worth more than the re-priced quote | higher edge, fewer messages |
| H2 | `fee`: quotes cover sale fees and give back the rebate | higher edge |
| H3 | `both`: H1 + H2, no further tuning | higher edge than the default |
| H4 | `hold_gate`: H1, and pull a side whose expected loss exceeds a limit | higher edge than the default |

### Data

- **Regime A**: `synth_gen` at 15 events/s. Passive fills there make money on average (10 s markout about +0.6¢), so it is
  a benign test.
- **Regime B**: `queue_flow_gen --tilt 1.1`. Queue-reactive, one-tick, with a hidden pressure that empties queues in the
  direction the price is about to go. The tilt was set from the *default* strategy only, on seeds 9000 and 9101-9104,
  so that its 10 s markout is about -0.1¢, inside the range the repo measured on real one-tick names.
- **Tuning seeds** 1001-1010. **Held-out seeds** 2001-2030, untouched until the variants are fixed.

### Metric and rule

- **Primary: edge** = 10 s markout x shares - fees, USD per day (the repo's convention). Net PnL is secondary: it is
  mostly inventory luck.
- **Tuning**: the setting with the highest mean paired edge gain, summed over both regimes. Hold: `adverse` 0.25, 0.5,
  0.75, 1 x `margin` 0, 0.1. Fee: at sale or opening x rebate weight 0, 0.5, 1. Gate, on the chosen hold: 0, 0.1, 0.2.
- **Held-out**: paired differences from the default, Student-t intervals at 99.375% (Bonferroni over 4 variants x 2
  regimes). A hypothesis is supported if the interval is above zero in regime B and not below zero in regime A.
- **Sensitivity**, reported but not used to decide: 60 s market impact; 500 µs latency.
- **Queue estimate**: compared with the simulator's true position on ten held-out days per regime, at 5, 50 and 500 µs.

Reproduce: `tools/quoting_experiment.py tune|holdout|queue --bin build --work results/quoting`.

### Amendment 1 (after tuning, before any held-out seed was run)

On the tuning seeds `hold` lost heavily in both regimes and the gate at 0 stopped quoting altogether. Reason: the value
model gives an order at the back of a queue a negative value (it is filled only when the level clears), because it leaves
out the option to cancel later. So it prefers staying *behind* a market that has moved away to rejoining the touch.
Two variants are added, holding only while the order is still at the touch (`--queue-max-behind 0`): H5 `touch`
(`adverse` 0.5, 0.75, 1, 1.5, 2 on the tuning seeds) and H6 `touch_fee` (H5 + H2, no further tuning). The original four are still
tested as planned. Bonferroni now covers 6 variants x 2 regimes: 99.583% intervals.

## Results

Means per day; differences are paired by seed against the default, 30 held-out seeds, 99.583% intervals.

| Variant (tuned setting) | A: edge change | B: edge change | B: net PnL change | Verdict |
| --- | --- | --- | --- | --- |
| H1 `hold` (adverse 1, margin 0) | -$35 [-45, -24] | -$787 [-880, -695] | -$807 [-923, -690] | **Rejected**, worse on every seed |
| H2 `fee` (opening, weight 1) | +$46 [+36, +56] | +$269 [+190, +347] | +$136 [+44, +229] | **Supported**, but see below |
| H3 `both` | -$6 [-17, +6] | -$833 [-927, -738] | -$978 [-1,105, -851] | **Rejected**: the hold rule swamps the fees |
| H4 `hold_gate` (limit 0) | -$114 [-128, -100] | -$101 [-188, -13] | +$260 [+124, +395] | **Rejected**: it stops quoting altogether |
| H5 `touch` (adverse 1) | +$4 [+1, +7] | -$8 [-32, +16] | -$20 [-52, +11] | **Not supported**: no effect in B |
| H6 `touch_fee` | +$47 [+37, +57] | +$266 [+187, +345] | +$133 [+40, +226] | Same as fees alone |

Default for scale: A edge $114, net $326; B edge $101, net -$260. No verdict on edge changes with 60 s market impact.
At 500 µs all six are the same too.

### What it means

- **The fee gain is a rebate gain.** `fee` trades 60% to 75% more shares, because giving back the 0.20¢ rebate keeps the quote
  at the touch through small dips in fair value. Take the rebate out of the edge and regime B turns from +$269 into
  about -$43 a day (A: about +$26). It is still a losing strategy in B on net PnL (-$123 a day). This repeats round 5:
  worthwhile only at a rebate the desk really receives, so test it with `--tape-rebates`, not the flat 0.20¢.
- **Fees on their own cost edge here.** With rebate weight 0, both fee modes lowered edge on the tuning seeds.
- **The queue-value rule fails, and not because of the queue estimate** (next section). The two-queue race treats
  flow as symmetric; in regime B, and in real books, a thinning queue predicts more thinning. It also gives a new
  order no credit for the option to cancel. A model that works needs both, fitted on recorded order flow.
- Tuning pushed `adverse` to its upper bound in H1 (and beyond 1 in H5 it changed nothing): the data prefers the rule to
  do as little as possible.

### Queue-position estimate against the simulator

Ten held-out days per regime, one sample a second per quote, about 45,000 samples a day.

| | Mean true position | Bias = mean error | p99 error | Exact | Correlation | Error if we assumed the back of the level |
| --- | --- | --- | --- | --- | --- | --- |
| A, 50 µs | 25,640 | +21.7 | 370 | 89.0% | >0.999 | 21,160 |
| B, 50 µs | 1,933 | +8.0 | 270 | 96.0% | 0.9995 | 1,845 |

At 5 and 500 µs the figures barely move. The error is one-sided: orders that join between our arrival at the venue and
our acknowledgement are counted as ahead of us. It is this good because the generators number orders in arrival order,
which the estimate relies on; confirm that on recorded ITCH before trusting it there.

### Hot-path cost

`bench`, 16 interleaved rounds, one pinned core, on a machine shared with other builds (load 6 to 8 on 4 cores), so
the intervals are wide. Median paired difference, bootstrap 95% interval:

| | Mean | p50 | p99 |
| --- | --- | --- | --- |
| Features off, against the original binary | -1.1 ns [-9.1, +4.5] | +1.5 [-1.1, +4.4] | -1.5 [-26, +26] |
| `--queue-hold 1`, against off | +10.4 [+3.9, +21.5] | +4.5 [+3.0, +8.2] | +29 [-4, +49] |
| `--fee-mode opening`, against off | -4.3 [-14.3, +6.7] | -0.8 [-7.0, +1.4] | -8 [-21, +44] |

### Off means off

With the features off, the original and the new binary give byte-identical summary, fill and PnL files on ten
configurations (two days x default, ladder, edge gate, latency sweep, toxicity with signal), and identical journal
hashes on 12 synthetic days through `golden_replay`.

## Formulas

Prices and per-share amounts are in Price units (USD x 10^4); one tick is 100.

- **Sale fee** at price p: `p x 20.60e-6 + 1.95` (SEC Section 31 plus FINRA TAF). At $50 that is 12.25 units, 0.12¢.
- **Fee-aware half-spread**, per side: `half_spread + sale_fee_if_this_side_carries_it - rebate_weight x rebate`.
  `sale`: the offer always carries it. `opening`: the side that adds to the position does, since shares already held
  owe one sale whatever we do. The R4 edge gate and the queue value use the same per-side fee.
- **Value of a resting order**: `P(fill) x (gross + rebate - fee) - P(clear) x (gross + adverse)`, where
  `P(fill) = opp / (opp + ahead)`, `P(clear) = opp / (opp + total)`, and gross is the distance to the reservation price.
  See `domain/quoting/queue_value.hpp`.

## Not done

Recorded data: none was available where this ran. The fuzzer covers the default configuration only; the features ran one
synthetic day under ASan and UBSan. The ladder is not combined with the queue rule (the rule switches itself off).
