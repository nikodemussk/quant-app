# Agency MBS bounded context

What a pass-through mortgage security is worth, how it moves, and how to hedge it with Treasury futures. Research only: it places no orders, and it shares
no code with the other contexts.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | cash flows, prepayments, curve, short-rate model, valuation, hedging, basis statistics | the standard library's calculations |
| `application/` | the port `RateArchive`; use cases: value, hedge, sensitivity, basis study | `domain/` |
| `adapters/` | FRED rates, cached in `data/mbs` (git-ignored) | everything above |

```
python3 -m mbs value                        # model prices and risk of new pools at four coupons
python3 -m mbs hedge --coupon 6.5           # futures against 10 million of balance, and what is left when rates move
python3 -m mbs sensitivity                  # the same pool under other assumptions
python3 -m mbs basis                        # do mortgage rates follow Treasury yields? (real data)
python3 -m unittest mbs.tests.test_mbs      # 2 seconds
```

**No mortgage price is used anywhere.** Prepayments, volatility and OAS are assumptions, so a price here is a model value, not a quote. The list, the
results and the sources: [`docs/MBS.md`](../docs/MBS.md).

**Words used here.** *Pass-through*: a pool of mortgages whose payments go to investors after fees. *WAC*: the borrowers' average rate; the *coupon* is what
is left after fees. *CPR, SMM*: share of the balance repaid early, a year and a month. *PSA*: a standard CPR ramp. *Incentive*: WAC less today's mortgage
rate. *Burnout*: the quick refinancers leave first, so the rest are slower. *OAS*: constant spread over the curve at which the model gives a price.
*Key-rate DV01*: loss when one part of the curve rises a basis point. *TBA*: a forward trade in pools that are named only just before delivery.
