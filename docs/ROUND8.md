# Round 8: choose names live, size in money, stop early

## Plan, written before any run of the new settings on real days

**Why.** On 15 unseen days round 7 was not settled (2019 to 2021) and lost every day of December 2025
([FRESH_DAYS.md](FRESH_DAYS.md)). A fixed list cannot notice that a name has stopped being a cheap one-tick name.

**What changes.** Same 45 names, 50 µs, 60 s impact, same quoting. New, all off by default in the engine:
- **Live selection** (`--select 1`): quote only while the average spread is near one tick and the queue is long enough.
- **Price limit** (`--select-max-price`): sale fees and price moves grow with the share price; a one-cent spread does not.
- **Size in money** (`--max-pos-usd 50000`): the position limit is $50,000, never more than 2,000 shares.
- **Daily stop per name** (`--stop-loss-usd 250`): stops adding for the day and works the position down.

**Data.** All 18 days are already spent, so nothing here is out of sample in the strict sense. The 2026 files stay unopened.

**Grid, eight settings.** Price limit none, $100, $60, $40; pause on the name's own losing fills on or off. Spread limits (1.3 in, 1.6 out),
depth limits, $50,000 and $250 are fixed in advance and not tuned.

**Choice.** Highest mean daily net over the three eras, each era weighing the same: 2019 to Jan 2020 (8 days), 2021 (2), Dec 2025 (8).

**Estimate of what the choice is worth.** Leave one era out: choose on the other two, score on the one left out. That number, not
the best in-sample one, is the prediction to be tested on 2026.

**Go or no go.** If the left-out December 2025 score is not above zero, the version is not worth a fresh test.
