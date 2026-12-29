# Shop price bounded context

Collects online shop prices day after day and measures how heavily, and for how long, a company's goods are discounted: a possible early hint about its margins. **Untested on
real shops, and no claim that it earns money.** Places no orders and shares no code with the other contexts.

| Layer | Holds | May import |
| --- | --- | --- |
| `domain/` | baskets, discounts and streaks, matched-model indices, the warning rule, terms of each source, power of the planned test | the standard library's calculations |
| `application/` | ports, one daily pass, the report | `domain/` |
| `adapters/` | safe HTTPS, robots.txt, schema.org, eBay, Best Buy, Amazon, the user's shop pages, config, the hash-chained history | everything above |

```bash
mkdir -p data/shopwatch && cp shopwatch/example.toml data/shopwatch/config.toml   # then replace every made-up product
python3 -m shopwatch check      # what is on, what is missing; contacts nothing
python3 -m shopwatch collect    # one polite pass, at most once a day
python3 -m shopwatch report     # contacts nothing
```

Daily, at the same hour, with cron (keys in a file only you can read, not in the crontab):

```
17 6 * * *  cd /path/to/quant-app && set -a && . "$HOME/.shopwatch.env" && set +a && python3 -m shopwatch collect >> data/shopwatch/log.txt 2>&1
```

Needs Python 3.11 or later. Tests: `python3 -m unittest shopwatch.tests.test_domain shopwatch.tests.test_parsing shopwatch.tests.test_shops`. Rules, terms of each shop and the plan
for testing the signal: [`docs/SHOPWATCH.md`](../docs/SHOPWATCH.md).

**Words used here.** *Own / resold*: the company's own brand, or other makers' goods it sells. *Depth*: the cut as a share of the reference price. *Usual price*: an item's own median over
90 days. *Matched*: seen on both days compared. *Link*: matched price change since the last collected day. *Head*: hash of the newest history line.
