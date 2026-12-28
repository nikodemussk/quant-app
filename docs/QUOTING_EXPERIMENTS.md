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
