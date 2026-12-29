# Shop prices as an early hint about margins

**Status: a collector and a plan, no finding.** No price history exists here, and none of these shops can be reached from the network this was built on.
Everything was tested against local servers and hand-made fixtures only. No request has ever been sent to a real shop, and nothing here shows that the signal earns money.
Research only: it places no orders. Code: [`shopwatch/`](../shopwatch/README.md).

## Plan, written and committed before any price was collected

**Hypothesis.** When a company's goods are discounted more, and for longer, than in the same weeks of the year before, its gross margin for that quarter falls,
and the market has not fully priced this in before the report.

**Why it may be wrong.** It is a hypothesis, not an accounting identity:

- *Who pays.* A discount hurts whoever funds it. That is often the maker (markdown money, price protection, promotion allowances), even when the retailer's page shows it. The page
  does not say. So own-brand goods and goods the company resells are measured separately and never added together.
- *Third-party sellers.* When a seller on Amazon's marketplace cuts a price, Amazon still earns its fee. That cut says nothing about Amazon's goods margin.
  Offers from sellers the user has not listed as the company's own are counted and left out.
- *Volume.* A discount can sell so much more that profit rises, or clear old stock at a loss already written down in an earlier quarter.
- *Costs.* If input costs fall, prices can fall with margins intact.
- *Coverage.* Shops see the online price of a small basket: not coupons, contracts, stores, other countries or other products.
- *Others see it too.* Online price data has been sold to investors for years. Anything obvious may be in the price already.

**Unit.** One company in one fiscal quarter. Only companies entered in the basket file before the quarter began. Companies that later merge or delist stay in.

**Signal.** Mean over the quarter's days of (share of the basket discounted by 5% or more against list price) minus the same figure 364 days earlier, own-brand goods only. Only
days recorded in the hash-chained history before the report was published, and none after the quarter's end. A quarter counts if at least 70% of its days are
valid in both years and at least 70% of the basket's products are the same. The first year of every company is therefore spent on the comparison.

**Outcomes.** Primary: change in gross margin (gross profit / revenue) of that quarter against the same quarter a year before, from the company's own report. Secondary: the
share's return less the market's, from the last close before the report to the close of the second day after it, less 0.20% for buying and selling and, for shorts, borrowing cost.

**Estimate.** In each calendar quarter, the rank correlation across companies between signal and outcome, sign reversed, so that the hypothesis expects a positive number. A quarter needs at
least 20 companies. The result is the mean over quarters with a 95% t interval, widened for neighbouring quarters that resemble each other
(`verdict` in `shopwatch/domain/power.py`). Quarters are the observations, not company-quarters: companies in one quarter share the same Christmas and the same economy.

**Verdict.** Interval wholly above zero: supported. Wholly below: refuted. Otherwise: not settled. The primary outcome is judged first; the secondary one gets a
verdict only if the primary is supported, so that two outcomes do not mean two chances. One rule, one look, no tuning. Thresholds, warning rule and exclusions are the ones in this commit;
if any changes, the count starts again.

**When.** Once, after **24 calendar quarters with at least 40 companies each**, that is six years of quarters after the first year of comparison data. No look before that.

**Why so long.** Quarters needed for 80% power at the 5% level, computed by `quarters_needed`:

| True mean rank correlation | 10 companies | 20 | 40 | 80 | 160 |
|---|---:|---:|---:|---:|---:|
| 0.05 | over 200 | over 200 | 170 | 109 | 79 |
| 0.10 | 145 | 76 | 44 | 29 | 22 |
| 0.15 | 66 | 35 | 21 | 14 | 11 |
| 0.20 | 38 | 21 | 13 | 9 | 7 |
| 0.30 | 18 | 11 | 7 | 6 | 5 |

Assumed, not measured: the true correlation itself varies between quarters with a standard deviation of 0.10, and neighbouring quarters' estimates correlate by 0.20. With 0.15 and 0.40
instead, 40 companies at a correlation of 0.15 need 42 quarters, not 21; with 0.05 and none, 12. A correlation of 0.15 is a guess at a useful size. Simulating 3,000 histories with the assumed
values gave 76% power at 21 quarters and 2% false support when there is no link. More companies help more than anything else a user controls, but the spread between quarters sets a floor.
A person who watches five companies will never settle this with their own data.

## What it collects from, and on whose permission

All of this comes from search results on 29 December 2026: the pages themselves could not be opened from here. **Read the current terms yourself before switching a source on.** This is not legal advice.
The tool asks for the date on which you did.

| Source | Needs | State |
|---|---|---|
| eBay Browse API | `QA_SHOP_EBAY_CLIENT_ID`, `QA_SHOP_EBAY_CLIENT_SECRET`; production use of the Buy APIs may need eBay's approval; **and eBay's written approval of this use**, because its licence leaves it open | written, never run against eBay |
| Best Buy Products API | `QA_SHOP_BESTBUY_API_KEY` | written, never run against Best Buy |
| Amazon Creators API | `QA_SHOP_AMAZON_CREDENTIAL_ID`, `_CREDENTIAL_SECRET`, `_PARTNER_TAG`, **and Amazon's written approval of this use** | written, never run against Amazon |
| Shop pages you configure | terms you have read, and a robots.txt that allows it | written, never run against a real shop |
| Walmart | | left out: the affiliate API signs requests with an RSA key, which the standard library cannot do, and its price fields could not be confirmed |
| Etsy | | left out: its API terms forbid collecting content for analytics without written permission, and no discount field could be confirmed |
| Kroger | | left out: it does publish regular and promotional prices, but its acceptable-use page forbids gathering answers into a database |

A source without its keys, terms date or products is never built, so it contacts nothing.

### What is kept

Raw answers are never stored. Single prices sit in `working.json` until their time is up, and every command erases what has expired. If you stop using the tool, delete that file: nothing else will.
Kept for good are daily figures of a whole basket, and none is published for fewer than five products.

| Source | Single prices kept | Why | You must check |
|---|---|---|---|
| Best Buy | 72 hours | the terms allow copies "on a temporary basis" up to 72 hours, "solely to improve response times" [1][2] | whether daily figures count as forbidden "derivative works"; that you do not do this for a third party |
| eBay | 24 hours | copies only as needed for a permitted activity, then deleted; listings shown may be at most 6 hours old [3] | the licence forbids using eBay content "to suggest or model prices" of eBay listings and wants consent for some statistics. Whether a basket's discount share is allowed is **open**; ask eBay |
| Amazon | 24 hours | non-image content may be cached for 24 hours [4] | without prior written approval the licence forbids using the API to "aggregate, analyze, extract or repurpose" its content [4]. That is what this tool does, so keys alone do not switch it on |
| Shop pages | 72 hours; `keep_prices_days` sets up to 800 days | your reading of that shop's terms | whether the shop allows automated reading and keeping prices |

`keep_prices_hours` shortens the time for an API source. Lengthening it takes `written_permission` in the config, a sentence saying who allowed it and when.

**This limits the figures.** The usual price needs 30 to 90 days of single prices, and the index against last year needs a year. Best Buy yields day-to-day links only; eBay and Amazon not even
those. Only shop pages with `keep_prices_days = 400` or a written permission give everything.

### Details used in the code

| Source | Taken as documented | Not confirmed |
|---|---|---|
| eBay | client credentials with Basic authentication, tokens of two hours [5]; `getItem` at `api.ebay.com/buy/browse/v1/item/{item_id}`, ids such as `v1\|...\|0`, header `X-EBAY-C-MARKETPLACE-ID` [6]; `marketingPrice` holds original price and discount [7] | the token address, taken from general knowledge; 5,000 calls a day, reported by third parties [8] (the tool stops at 4,000); that a missing `marketingPrice` means no reduction |
| Best Buy | `products(sku in(...))`, `apiKey`, `show`, `regularPrice`, `salePrice`, `pageSize`, `totalPages` [9][10] | 5 calls a second and 50,000 a day, third-party figures (the tool makes one a second); whether goods of marketplace sellers can be told apart: **here all count as Best Buy's own** |
| Amazon | `creatorsapi.amazon/catalog/v1/getItems`, ten items a call, `offersV2.listings` with price, saving basis, merchant and buy box [11][12]; token at `api.amazon.com/auth/o2/token` with scope `creatorsapi::default` for version 3 credentials [13] | whether the token request is JSON (used here) or a form: Amazon's pages show both. Access is reported to need 10 qualified sales in 30 days [14]. Version 2 credentials are not supported |

[1] <https://developer.bestbuy.com/legal> · [2] <https://hproxy.com/blog/best-buy-price-tracker> (quotes the 72 hours) · [3] <https://developer.ebay.com/join/api-license-agreement> ·
[4] <https://affiliate-program.amazon.com/help/operating/policies> · [5] <https://www.developer.ebay.com/api-docs/static/oauth-client-credentials-grant.html> ·
[6] <https://developers.ebay.com/api-docs/buy/browse/resources/item/methods/getItem> · [7] <https://developer.ebay.com/api-docs/buy/browse/types/gct:MarketingPrice> ·
[8] <https://imisofts.com/blog/ebay-api/> · [9] <https://bestbuyapis.github.io/api-documentation/> · [10] <https://developer.bestbuy.com/documentation/products-api> ·
[11] <https://affiliate-program.amazon.com/creatorsapi/docs/en-us/get-started/using-curl> · [12] <https://affiliate-program.amazon.in/creatorsapi/docs/en-us/api-reference/resources/offersV2> ·
[13] <https://affiliate-program.amazon.com/creatorsapi/docs/en-us/migrating-to-creatorsapi-from-paapi> · [14] <https://imisofts.com/blog/amazon-creators-api/>.
Left out: <https://www.etsy.com/legal/api>, <https://developer-sb.kroger.com/documentation/public/getting-started/acceptable-use>, <https://github.com/drdray1/ex_walmart>.

## Manners

- **Never read as pages, whatever the config says:** Amazon, eBay, Walmart, Etsy, Best Buy and Kroger, also after a redirect. The list cannot be complete; the duty to read a shop's terms stays with you.
- **robots.txt first**, once per pass, by RFC 9309 (<https://www.rfc-editor.org/rfc/rfc9309>): the group for `shopwatch`, otherwise `*`; the longest match wins; server errors, timeouts and unsafe redirects mean fetch nothing;
  a missing file (404) means allowed. Stricter than the RFC where a shop answers 401, 403 or 429 to robots.txt itself: then nothing is fetched. `Crawl-delay` is obeyed; a shop asking for more than ten minutes is not visited.
- **At least 10 seconds** between requests to a host, one pass a day, also when it failed.
- **At a refusal** (401, 403, 429, 451, 503) the shop is left alone for the rest of the pass and for 1 to 30 days after, longer if it says so. There are no retries.
- **An honest name:** `shopwatch/1.0 (price research; obeys robots.txt)`. No login, cookies, scripts, CAPTCHA solving or proxies. Proxy settings of the machine are ignored, so behind a mandatory proxy it does not work.
- **Safety.** https only. Each name is resolved once, every address must be public, and the connection goes to the checked address, which defeats DNS rebinding; redirects start again from the top and may
  only lead to shops in the config. Pages stop at 3 MB, API answers at 5 MB, everything at 60 seconds. Compressed answers are refused.

Only schema.org data in JSON-LD is read from a page. A page gives **no price** rather than a guess when it shows a range, several products or sellers, another currency, used goods, sold-out goods, or a text such as
`1.299` that can be read in two ways. `sku` in the config picks one variant.

## What is measured

One series per company, role (own brand or resold) and source. The basket is fixed in the config; choose products before looking at their prices, and cover what the company earns its money with.

- **Against the list price.** Share of products cut by 5% or more, median cut of those, mean cut over all. List prices are often fiction, so this is only ever compared with last year.
- **Against the usual price:** the item's own median over the 90 days before, with 30 days observed. It sees through invented list prices, but after about 45 days at a lower price the lower price *is* the usual one and the cut disappears.
- **Persistence.** Days in a row on sale by either measure; up to three missed days do not end a sale.
- **Matched prices.** Only items seen on both days, geometric mean without weights, because quantities sold are not visible. An item that disappears or appears moves nothing. Its last clearance cut is lost, and so is a price rise hidden in a new model.

**Chain drift.** Multiplying day-to-day changes goes wrong when an item leaves during a sale. Example from the tests: A and B cost 100. A falls to 50, is missing for a day, and returns at 100. Every price is back, but the
chain says -29%, because the fall was seen on a matched pair and the rise was not. So:

1. The main index compares directly with **364 days before**: the same weekday, one step, nothing to drift.
2. For the last 13 weeks, sampled on one weekday, the report uses **GEKS**: each pair of weeks is compared through every other week as a bridge, and the geometric mean of all routes is taken. In the example it returns to exactly 100. Adding
   a week revises earlier levels, so it is shown but not stored. Statistical offices use this family of methods for such data ([ONS](https://www.ons.gov.uk/economy/inflationandpriceindices/methodologies/introducingmultilateralindexmethodsintoconsumerpricestatistics)).
3. Where terms allow only 72 hours of prices, the chained index is all there is. It is labelled "may drift".

## The warning `persistent discounting`

Worked out from the published daily figures only, over the last 56 days in eight weeks. All must hold:

1. **Enough data:** in at least 7 of the 8 weeks, this year and last, at least 4 valid days. Valid: at least 10 products and 70% of the basket seen, and the cut known for 70% of them. At least 70% of the products are the same as a year ago.
2. **More:** the share on sale is at least 10 points above the same week 364 days earlier, in at least 6 weeks.
3. **Deeper:** the mean cut over the basket is at least 2 points above last year's.
4. **Real:** if last year's prices are known, the same goods cost less than then. Otherwise only the list prices went up.

Without a year of data the answer is `not comparable yet`, never a warning. Black Friday fills one week, or two when it shifts, so it cannot raise the warning, even in a year when the shop joins in for the first time.
The thresholds are judgement, chosen without data, and count as fixed for the plan above. They were
committed with the collector, one commit after the plan and before any price existed.

**Blind spot, found while testing.** Where everything is always "on sale" against an invented list price, the share is 100% every year and cannot rise. A simulated price cut of 25% then raises no warning. The index against last
year shows it, so read that line too. The rule was not changed for it: goods such as electronics get cheaper every year anyway, and the index alone would warn all the time. The plan's signal, also a share against list price, has the same blind spot.

## The history

`data/shopwatch/history.jsonl` can only grow, and each line carries the hash of the one before, like `tools/fresh_day.py`. A changed, removed or inserted line stops the program. Cutting off the end is not
detectable from the file itself: note the head hash that `report` prints somewhere else now and then, in a commit for example. The folder is not in git, so back it up. The working file is not chained, because it has to forget.

## What the tests show, and what they do not

Local servers and hand-made fixtures cover: OAuth, paging, 401, 403, 429 and redirects from APIs; variants of robots.txt; redirects to private addresses, DNS rebinding, oversize and slow answers, an untrusted certificate; hostile JSON-LD; secrets
in output and files; index arithmetic worked out by hand; Black Friday, Christmas and the one-year gate; a simulated run of 540 days.

They do not show that a real shop answers as its documentation says, that enough shops allow this, or that the signal means anything. Expect to fix details when the first real key is used.
