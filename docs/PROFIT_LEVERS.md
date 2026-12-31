# What would raise the desk's profit: fees, speed or size?

> **Withdrawn on 30 December 2026.** The dollar results below came from a simulator that gave fills a plain order of ours could not have had. Corrected, the desk loses
> money on every recorded day: [FILL_ERROR.md](FILL_ERROR.md). Kept as a record.

**Exploratory.** Every day used here is already spent, so nothing below is out of sample and none of it may change
`tools/frozen_config.json`. The fills are simulated. "Recent" means the eight days of December 2025 and the three of 2026. The repo's rule
applies: no interval is trustworthy below 10 days and all are rough below 30 ([STATISTICS.md](STATISTICS.md)).

## Conclusion, most important lever first

1. **Cost per share decides whether there is a business.** The desk keeps about $0.0014 a share on recent days (interval on the
   daily net: $1,149 to $1,908). Any broker, clearing or other charge of that size takes all of it. At no rebate recent days lose about $170 to $200 a day.
   Each $0.0001 is worth $107 a day, about $27,000 a year. The frozen config already assumes only Nasdaq's lowest rates, so there is little
   to lose from failing to get a better tier, and little prospect of getting one: the lowest tier found needs about 60 times this volume.
2. **Speed comes next, and is needed rather than optional.** At 1 ms the desk loses on recent days. From 200 to 50 µs is worth $627 a
   day ($472 to $781), from 50 to 10 µs a further $648 ($470 to $826); from 20 to 10 µs only $94, not distinguishable from zero.
3. **Size is the easiest to change and the least certain.** Doubling adds $499 a day (+33%), $379 to $573 depending on the impact
   model. The next doubling adds $233 to $346, and its interval includes zero. More size mostly collects more rebate: without a rebate, larger is worse.

**To cover fixed costs, all of this would have to be true:** 50 µs or better for real; membership-like costs, well under $0.0014 a share all in; a
rebate near today's; real queue positions as good as the simulated ones; and fixed costs below $385,000 a year at the recent mean, or
$289,000 at the lower bound. One 10 Gb line at the published price ($17,800 a month) uses about $214,000 of that, before data, rack, software, staff and capital.

**Not known:** the true fill rate; current Nasdaq tiers; clearing and membership costs; data licence costs; bad days that these 21 do not contain; and three
rule changes listed under Fees.

**The frozen settings stay as they are.** A change would need its own plan, one setting fixed in advance, and at least 10 unseen days. For doubling
the size, the calculation gives 8 days if the gain is as large as here and 26 if it is half that, so plan for 26.

## Method

`tools/profit_levers.py` replays the frozen engine on all 21 days, with no subsampling. It first checks the baseline and stops if it differs:
$1,509.22, $2,047.33 and $2,530.04 for the 2026 days to the cent, and era means of $2,118, $3,390 and $1,341. Every fill ledger also matches the engine's own net to the cent.
Names above $100 all day are never quoted, so they are replayed once and then skipped. The whole sweep takes about 25 minutes on two cores.

```bash
python3 tools/profit_levers.py run --backtest build/backtest --cache results/levers
python3 tools/profit_levers.py report --cache results/levers
```

## 1. Fees

**Does the frozen desk ignore fees? Not quite.** Quote prices do (`--fee-mode off`), but two round 8 rules do not: the pause on losing fills
judges them after the rebate and sale fee, and the daily stop is measured after fees. So repricing recorded fills is only approximate, and
the engine was also replayed at each rebate. The two agree within about $300 a day, closest near today's rates.

| Era | Days | Net a day | 95% t interval | Maker, tape A | tape B | tape C | Taker | Average rebate | Break-even average rebate | Worth of $0.0001 | Net per share = break-even extra cost |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 2019-20 | 8 | $2,118 | $1,462 to $2,774 | 767,458 | 410,263 | 386,592 | 5,902 | $0.00168 | $0.00032 | $156 | $0.00135 |
| 2021 | 2 | $3,390 | $2,302 to $4,477 | 719,561 | 268,364 | 242,143 | 4,023 | $0.00170 | -$0.00105 | $123 | $0.00275 |
| 2025-12 | 8 | $1,341 | $936 to $1,745 | 375,298 | 233,847 | 460,063 | 6,737 | $0.00158 | $0.00033 | $107 | $0.00125 |
| 2026 | 3 | $2,029 | $760 to $3,297 | 393,139 | 441,012 | 239,111 | 4,359 | $0.00169 | -$0.00020 | $107 | $0.00188 |
| Dec 2025 + 2026 | 11 | $1,528 | $1,149 to $1,908 | 380,164 | 290,347 | 399,804 | 6,089 | $0.00161 | $0.00019 | $107 | $0.00142 |
| all 21 days | 21 | $1,930 | $1,552 to $2,309 | 560,028 | 333,935 | 379,755 | 5,821 | $0.00165 | $0.00014 | $127 | $0.00151 |

Volume tiers: how many times today's added volume each would take

| Era | Shares added a day | US volume | share | 0.35% tier | 0.50% tier | 0.70% tier |
|---|---:|---:|---:|---:|---:|---:|
| 2025-12 | 1.07m | 17.6 bn | 0.0061% | 58x | 82x | 115x |
| 2026 | 1.07m | 20.1 bn | 0.0053% | 66x | 94x | 131x |

Net a day at one rebate for every tape: repriced fills / engine replayed at that rebate

| Rebate | 2019-20 | 2021 | 2025-12 | 2026 | Dec 2025 + 2026 | all 21 days |
|---|---:|---:|---:|---:|---:|---:|
| $0.0000 | -$504 / -$366 | $1,297 / $1,469 | -$354 / -$350 | $217 / $308 | -$198 / -$171 | -$173 / -$89 |
| $0.0005 | $278 / $395 | $1,912 / $2,012 | $181 / $297 | $753 / $796 | $337 / $433 | $464 / $569 |
| $0.0010 | $1,060 / $1,099 | $2,527 / $2,508 | $715 / $726 | $1,290 / $1,254 | $872 / $870 | $1,101 / $1,113 |
| $0.0015 | $1,842 / $1,846 | $3,142 / $3,159 | $1,250 / $1,286 | $1,826 / $1,821 | $1,407 / $1,432 | $1,738 / $1,754 |
| $0.0020 | $2,624 / $2,601 | $3,757 / $3,801 | $1,785 / $1,924 | $2,363 / $2,419 | $1,942 / $2,059 | $2,375 / $2,431 |
| $0.0025 | $3,406 / $3,425 | $4,372 / $4,430 | $2,319 / $2,549 | $2,900 / $3,062 | $2,478 / $2,689 | $3,012 / $3,135 |
| $0.0030 | $4,189 / $4,224 | $4,987 / $5,142 | $2,854 / $3,158 | $3,436 / $3,719 | $3,013 / $3,311 | $3,649 / $3,833 |

| Replayed | 2019-20 | 2021 | 2025-12 | 2026 | Dec 2025 + 2026 | all 21 days |
|---|---:|---:|---:|---:|---:|---:|
| break-even rebate | $0.00024 | none needed | $0.00027 | none needed | $0.00014 | $0.00007 |

### What a small firm would really get

I could not open nasdaqtrader.com, the Nasdaq rulebook or sec.gov from here. The figures below come from search excerpts of those pages, so **check each one before use**.

| Item | Figure | Status |
|---|---|---|
| Nasdaq, displayed, no tier | $0.0018 on tapes A and B, $0.0013 on C: the frozen assumption | [2026 filing](https://www.sec.gov/files/rules/sro/nasdaq/2026/34-106987.pdf) |
| Nasdaq volume tiers | 0.35%, 0.50% and 0.70% of US volume for $0.0028, $0.0029 and $0.0030 | **Unverified, possibly years old:** [price list](https://nasdaqtrader.com/trader.aspx?id=pricelisttrading2). Lower tiers may exist |
| US volume a day | 17.6 bn shares in 2025, 20.1 bn in the first half of 2026 | [Cboe 2025](https://www.cboe.com/insights/posts/2025-u-s-equities-year-in-review), [Cboe](https://www.cboe.com/us/equities/overview/) |
| Nasdaq PSX | $0.0020 on all displayed orders, whatever the volume | [2026 proposal](https://www.sec.gov/files/rules/sro/phlx/2026/34-106842.pdf); in force or not: unverified |
| Cboe EDGX, MIAX Pearl, MEMX | $0.0016, $0.0016 and $0.0015 as standard | Comparison in an [SEC release](https://www.sec.gov/file/34-107314) |
| Cboe BZX | $0.0016 as standard | [Fee schedule](https://www.cboe.com/us/equities/membership/fee_schedule/bzx/), cached copy |
| MIAX Pearl quoting program | $0.0026, for quoting at the best price half the time in 750 or more names | [Fee change](https://www.miaxglobal.com/alert/2025/12/31/miax-pearl-equities-exchange-january-1-2026-fee-changes); out of reach with 45 names |

- **The better small-firm terms elsewhere are small.** They matter most on tape C, where $0.0016 instead of $0.0013 would be about $120 a day *if* the fills were
  the same. They would not be: other venues have other queues and less trading, and there is no data here to simulate them.
- **A broker can take everything.** Interactive Brokers' [tiered commission](https://www.interactivebrokers.com/en/pricing/commissions-stocks.php) (excerpt from a regional page, unverified) works
  out near $0.0015 a share at this volume, plus $0.0002 clearing: more than the $0.0014 available. Its page also says enhanced rebates are
  typically not passed on.
- **No figure for direct clearing was found,** so the break-even column is the test to apply to any quote.
- **Three rule changes could matter more than any tier:**
  - The cap on access fees falls from $0.0030 to $0.0010 a share, [now due in November 2027](https://www.sec.gov/files/rules/exorders/2026/34-105656.pdf) and under review. Rebates are paid out of those
    fees. At a $0.0010 rebate recent days make $870 replayed; at $0.0005, $433.
  - The same order covers a half-cent tick for names with narrow spreads, which are the names this desk picks. Its effect is not simulated.
  - The SEC [rescinded the order protection rule](https://www.sidley.com/en/insights/newsupdates/2026/12/sec-rescinds-the-order-protection-rule-and-locked-crossed-markets-prohibition) in December 2026, so
    orders need not go to the best displayed price. The effect on fills is unknown.

**Correction to [ROUND8.md](ROUND8.md).** Its "without any [rebate], the mean is $403, $2,070 and $255 a day" uses an engine figure that also leaves out the
SEC and FINRA sale fees. With them, the means are -$504, $1,297 and -$354. The 2026 table there is right.

## 2. Speed

Net a day; report latency fixed at 25 us as frozen

| Decision to market | 2019-20 | 2021 | 2025-12 | 2026 | Dec 2025 + 2026 | all 21 days | Dec 2025 + 2026, interval | days above zero |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 10 us | $2,836 | $4,019 | $2,045 | $2,526 | $2,176 | $2,603 | $1,781 to $2,571 | 21/21 |
| 20 us | $2,662 | $3,944 | $1,907 | $2,551 | $2,082 | $2,481 | $1,637 to $2,528 | 21/21 |
| 50 us | $2,118 | $3,390 | $1,341 | $2,029 | $1,528 | $1,930 | $1,149 to $1,908 | 21/21 |
| 100 us | $1,545 | $3,080 | $979 | $1,597 | $1,147 | $1,483 | $759 to $1,535 | 21/21 |
| 200 us | $1,111 | $2,706 | $742 | $1,327 | $902 | $1,153 | $516 to $1,287 | 20/21 |
| 500 us | $172 | $1,678 | -$69 | $752 | $155 | $306 | -$230 to $539 | 13/21 |
| 1,000 us | -$551 | $1,415 | -$483 | $203 | -$296 | -$230 | -$660 to $68 | 5/21 |
| 2,000 us | -$1,292 | $784 | -$853 | -$254 | -$690 | -$779 | -$1,085 to -$294 | 4/21 |
| 5,000 us | -$1,936 | $241 | -$1,042 | -$610 | -$924 | -$1,198 | -$1,220 to -$628 | 3/21 |

| Reports slower too | 2019-20 | 2021 | 2025-12 | 2026 | Dec 2025 + 2026 | all 21 days |
|---|---:|---:|---:|---:|---:|---:|
| 200 us, reports 100 us | $1,108 | $2,651 | $756 | $1,312 | $908 | $1,150 |
| 1,000 us, reports 500 us | -$577 | $1,390 | -$527 | $267 | -$310 | -$250 |

What being faster is worth, paired by day (a year = 252 days)

| From | Days | Gain a day | 95% t interval | A year at the mean | A year at the lower bound |
|---|---:|---:|---:|---:|---:|
| 1,000 to 50 us | Dec 2025 + 2026 | $1,824 | $1,580 to $2,069 | $459,762 | $398,254 |
| 1,000 to 50 us | 2026 | $1,825 | $400 to $3,251 | $460,011 | $100,845 |
| 200 to 50 us | Dec 2025 + 2026 | $627 | $472 to $781 | $157,917 | $118,918 |
| 200 to 50 us | 2026 | $702 | -$74 to $1,478 | $176,853 | $0 |
| 50 to 10 us | Dec 2025 + 2026 | $648 | $470 to $826 | $163,227 | $118,403 |
| 50 to 10 us | 2026 | $498 | -$335 to $1,331 | $125,400 | $0 |

| Total fixed cost the desk could carry | a year at the mean | a year at the lower bound |
|---|---:|---:|
| 2025-12 | $337,859 | $235,932 |
| 2026 | $511,273 | $191,596 |
| Dec 2025 + 2026 | $385,154 | $289,487 |
| all 21 days | $486,431 | $391,038 |

- **Colocation.** Against 1 ms (a fast server elsewhere), 50 µs is worth about $460,000 a year on recent days, or $398,000 at the lower bound. Part of
  that is avoided loss: what is left to pay the bills is the last table, not this one.
- **The three 2026 days alone** do not settle the step from 200 to 50 µs: their interval includes zero.
- **Published prices, unverified:** Nasdaq proposed $17,800 a month for a 10 Gb Ultra line and $23,700 for 40 Gb in [2024](https://listingcenter.nasdaq.com/assets/rulebook/nasdaq/filings/SR-NASDAQ-2024-016.pdf), and charges
  [$550 a month per kVA](https://www.sec.gov/files/rules/sro/nasdaq/2026/34-105026-ex5.pdf) of power. The market data and non-display licence was not established; get a quote.
- **Other firms do not react here.** Being faster in the simulator never makes a rival faster, so the gain at 10 µs is probably too high.

## 3. Size

Quote size, share limit, dollar limit and daily stop are scaled together. The 60 s impact model is the frozen one. At 3,600 s the orders we displace stand in our
way for most of the day, which is the harshest setting of the simulator's own model.

The last six columns are for December 2025 and 2026.

| Size | Impact half-life | 2019-20 | 2021 | 2025-12 | 2026 | Dec 2025 + 2026 | all 21 days | interval | without rebate | shares a day | of Nasdaq volume in the names traded | name-days above 5% | largest | filled where our quote exceeds everyone else's size |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0.5x | 60 s | $1,628 | $2,360 | $1,000 | $1,212 | $1,058 | $1,399 | $833 to $1,284 | -$63 | 0.71m | 0.7% | 0/301 | 5% | 12% |
| 1x | 60 s | $2,118 | $3,390 | $1,341 | $2,029 | $1,528 | $1,930 | $1,149 to $1,908 | -$198 | 1.08m | 1.1% | 1/301 | 6% | 19% |
| 2x | 60 s | $2,391 | $5,132 | $1,747 | $2,774 | $2,027 | $2,462 | $1,375 to $2,680 | -$504 | 1.57m | 1.6% | 6/301 | 8% | 27% |
| 4x | 60 s | $2,671 | $6,375 | $1,811 | $3,686 | $2,322 | $2,841 | $1,338 to $3,307 | -$1,098 | 2.09m | 2.2% | 17/301 | 8% | 35% |
| 0.5x | 300 s | $1,614 | $2,298 | $947 | $1,138 | $999 | $1,357 | $753 to $1,246 | -$117 | 0.70m | 0.7% | 0/301 | 5% | 12% |
| 1x | 300 s | $1,982 | $3,302 | $1,328 | $1,865 | $1,475 | $1,842 | $1,076 to $1,873 | -$233 | 1.06m | 1.1% | 1/301 | 6% | 19% |
| 2x | 300 s | $2,404 | $5,010 | $1,742 | $2,865 | $2,048 | $2,466 | $1,451 to $2,645 | -$446 | 1.54m | 1.6% | 5/301 | 8% | 27% |
| 4x | 300 s | $2,373 | $6,140 | $1,849 | $3,845 | $2,394 | $2,743 | $1,441 to $3,347 | -$999 | 2.07m | 2.2% | 14/301 | 9% | 36% |
| 0.5x | 3600 s | $1,603 | $2,195 | $827 | $1,144 | $914 | $1,298 | $670 to $1,158 | -$201 | 0.70m | 0.7% | 0/301 | 5% | 12% |
| 1x | 3600 s | $1,983 | $3,163 | $1,318 | $1,980 | $1,498 | $1,841 | $1,089 to $1,908 | -$192 | 1.05m | 1.1% | 1/301 | 6% | 19% |
| 2x | 3600 s | $2,207 | $4,508 | $1,635 | $2,522 | $1,877 | $2,253 | $1,254 to $2,500 | -$589 | 1.53m | 1.6% | 5/301 | 7% | 27% |
| 4x | 3600 s | $2,332 | $5,660 | $1,605 | $3,455 | $2,110 | $2,533 | $1,106 to $3,113 | -$1,275 | 2.07m | 2.2% | 13/301 | 8% | 36% |

Each doubling, December 2025 and 2026, paired by day (fresh days: 5% test, 80% power, same day-to-day spread)

| Step | Impact half-life | Extra a day | 95% t interval | Change | Days better | fresh days to confirm it | if the truth is half |
|---|---:|---:|---:|---:|---:|---:|---:|
| 0.5x to 1x | 60 s | $470 | $274 to $667 | +44% | 11/11 | 5 | 14 |
| 1x to 2x | 60 s | $499 | $208 to $790 | +33% | 9/11 | 8 | 26 |
| 2x to 4x | 60 s | $295 | -$146 to $736 | +15% | 5/11 | 41 | 157 |
| 0.5x to 1x | 300 s | $475 | $256 to $695 | +48% | 10/11 | 6 | 17 |
| 1x to 2x | 300 s | $573 | $318 to $828 | +39% | 10/11 | 6 | 16 |
| 2x to 4x | 300 s | $346 | -$57 to $749 | +17% | 7/11 | 26 | 97 |
| 0.5x to 1x | 3600 s | $584 | $346 to $823 | +64% | 11/11 | 5 | 14 |
| 1x to 2x | 3600 s | $379 | $86 to $671 | +25% | 9/11 | 13 | 43 |
| 2x to 4x | 3600 s | $233 | -$375 to $841 | +12% | 6/11 | 120 | 475 |

- **Where the fills stop being believable: between 2x and 4x.** At 4x, 35% of the volume is filled where our own quote is larger than everyone else's at that price
  (19% today), and 17 of 301 name-days exceed 5% of Nasdaq's volume, mostly SIRI, BAC and VZ. At 2x it is 27% and 6.
- **The impact model is too kind to size.** It only makes later orders wait. It never lets others see a bigger quote, step ahead of it, or move
  the price, so a small difference between 60 s and 3,600 s is not proof that impact is small.
- **More size also means more risk:** twice the dollar limit and twice the daily stop, in every name.

## 4. Is the profit in a few names?

| Era | Five best names, share of net | names in profit | net a day | without its top three | 95% t interval | days above zero | without the top three of the other days |
|---|---:|---:|---:|---:|---:|---:|---:|
| 2019-20 | EWZ 10%, NIO 10%, PFE 7%, WFC 6%, T 6% | 38/42 | $2,118 | $1,529 | $1,245 to $1,813 | 8/8 | EWZ, BAC, SQQQ: $1,766 |
| 2021 | BAC 16%, EWZ 11%, WFC 8%, GDX 6%, EEM 5% | 29/37 | $3,390 | $2,190 | $2,120 to $2,260 | 2/2 | EWZ, BAC, SQQQ: $2,387 |
| 2025-12 | BAC 17%, SQQQ 15%, EWZ 13%, XLE 7%, PFE 7% | 23/32 | $1,341 | $738 | $409 to $1,067 | 8/8 | EWZ, EEM, BAC: $874 |
| 2026 | EEM 21%, EWZ 15%, NOK 12%, XLF 11%, SQQQ 10% | 18/24 | $2,029 | $1,074 | $247 to $1,902 | 3/3 | EWZ, BAC, PFE: $1,621 |
| Dec 2025 + 2026 | EWZ 14%, SQQQ 13%, BAC 11%, EEM 11%, XLF 8% | 22/32 | $1,528 | $946 | $563 to $1,329 | 11/11 | EWZ, BAC, NIO: $1,109 |
| all 21 days | EWZ 12%, BAC 9%, EEM 7%, SQQQ 6%, PFE 6% | 38/42 | $1,930 | $1,387 | $1,068 to $1,707 | 21/21 | - |

- **Concentrated, but not resting on one name.** The best three names make 38% of the net in recent days and 47% in 2026 (EEM, EWZ, NOK).
- **Without the best three, every day of all 21 still makes money,** though recent days fall from $1,528 to $946 and the lower bound to $563 a day,
  about $142,000 a year: less than the one line above.
- **That test is after the fact** and removes the winners by construction. Removing the best three names of the *other* days is fairer: $1,109 on recent days.
- EWZ is among the best five in every era. EEM, SQQQ and NOK change places with BAC, XLE and NIO.
