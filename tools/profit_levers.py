#!/usr/bin/env python3
"""What would raise the frozen desk's profit: better fees, more speed or more size? (docs/PROFIT_LEVERS.md)

    python3 tools/profit_levers.py run    --backtest build/backtest --cache DIR [--data data/itch/subsets] [--jobs 2]
    python3 tools/profit_levers.py report --cache DIR

EXPLORATORY: every recorded day is spent, so nothing printed here is out of sample and none of it may be used to change
the frozen settings. `run` first replays the frozen desk and stops unless it reproduces the documented results; it then
replays each lever. Each (variant, day) is one JSON file in --cache, so an interrupted run carries on.

Names that cost more than the $100 price limit all day are never quoted; they are replayed once, in the baseline, and
skipped afterwards."""
import argparse
import csv
import json
import os
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from statistics import mean, stdev

from desk_experiment import ERAS
from fresh_day import read_log
from ledger import SEC_PER_MILLION, TAF_PER_SHARE, e4, load_run
from uncertainty import days_needed, t_interval

HERE = os.path.dirname(os.path.abspath(__file__))
ERAS = {**ERAS, "2026": ["20260515", "20260518", "20260612"]}
DAYS = [d for days in ERAS.values() for d in days]
RECENT = ERAS["2025-12"] + ERAS["2026"]
GROUPS = {**ERAS, "Dec 2025 + 2026": RECENT, "all 21 days": DAYS}
DOCUMENTED = {"2019-20": 2118, "2021": 3390, "2025-12": 1341}  # docs/ROUND8.md, mean USD a day, rounded to the dollar
LATENCIES = (10, 20, 50, 100, 200, 500, 1000, 2000, 5000)      # microseconds, decision to market
REBATES = (0, 5, 10, 15, 20, 25, 30)                           # USD x 10^4 a share, the same on every tape
SIZES, IMPACTS = (0.5, 1, 2, 4), (60, 300, 3600)               # impact half-life, seconds
DEPTHS = (100, 200, 400, 800, 1600, 3200, 6400)                # buckets of other traders' size at our price
TRADING_DAYS = 252
CONSOLIDATED_BN = {"2025-12": 17.6, "2026": 20.1}  # US shares a day, billions: 2025, first half of 2026 (Cboe, see the document)
TIERS = (0.0035, 0.0050, 0.0070)  # Nasdaq's add-volume tiers as a share of that. UNVERIFIED and undated: check the live price list


# ---- variants --------------------------------------------------------------------------------------
def size_flags(flags, k):
    """Quote size, share limit, dollar limit and daily stop together."""
    return {f: f"{float(flags[f]) * k:g}" for f in ("--qty", "--max-pos", "--max-pos-usd", "--stop-loss-usd")}


def size_name(k, impact):
    return "base" if (k, impact) == (1, 60) else f"size{k:g}_impact{impact}"


def variants(flags):
    """name -> flags that differ from the frozen ones. 'latency' is one replay that yields every latency."""
    out = {"latency": {"--sweep-latency": ",".join(map(str, LATENCIES))}}
    for us in (200, 1000):  # the desk also hears about its own fills later
        out[f"slow_reports{us}"] = {"--latency-us": str(us), "--report-latency-us": str(us // 2)}
    for r in REBATES:
        out[f"rebate{r}"] = {"--tape-rebates": ",".join([f"{r / 1e4:.4f}"] * 3)}
    for impact in IMPACTS:
        for k in SIZES:
            if (k, impact) != (1, 60):
                out[size_name(k, impact)] = {**size_flags(flags, k), "--impact-half-life-s": str(impact)}
    return out


# ---- one backtest, reduced to what every table needs ------------------------------------------------
def condense(run):
    """Integers in USD x 10^4, so any fee schedule can be priced later without the fills."""
    s = run.summary
    depth = [0] * (len(DEPTHS) + 1)
    with open(run.prefix + "_fills.csv", newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            if r["liquidity"] == "make":
                depth[sum(float(r["level_others"]) >= d for d in DEPTHS)] += int(r["qty"])
    return {"gross": run.gross, "maker": run.maker_shares, "taker": run.taker_shares,
            "regulatory": run.fees(0, 0)[2], "notional": sum(f.px * f.qty for f in run.fills), "engine_net_usd": s["net_pnl_usd"],
            "no_rebate_usd": s["net_pnl_no_rebate_usd"], "market_volume": s["market_volume"], "low_usd": s["low_usd"],
            "max_abs_position": s["max_abs_position"], "kill_switch": s["kill_switch"], "depth": depth}


def replay(binary, path, sym, flags, tmp_root):
    """{latency or None: condensed run}"""
    with tempfile.TemporaryDirectory(dir=tmp_root) as out:
        cmd = ["nice", "-n", "15", binary, "--itch", path, "--symbols", sym, "--out", out] + [x for kv in flags.items() for x in kv]
        subprocess.run(cmd, check=True, capture_output=True)
        lats = flags.get("--sweep-latency")
        if lats is None:
            return {None: condense(load_run(os.path.join(out, sym)))}
        return {us: condense(load_run(os.path.join(out, f"{sym}_lat{us}us"))) for us in lats.split(",")}


# ---- pricing and adding up ---------------------------------------------------------------------------
def tape_rebates(cfg, sym):
    return e4(cfg["tape_rebate_usd"][cfg["symbols"][sym]])


def net_e4(r, rebate_e4, take_e4=30, per_share_e4=0.0):
    """Net of one condensed run at another maker rebate, taker fee and flat cost on every share (clearing, broker)."""
    return r["gross"] + rebate_e4 * r["maker"] - take_e4 * r["taker"] - r["regulatory"] - per_share_e4 * (r["maker"] + r["taker"])


def desk_net(names, cfg, rebate=None, extra=0.0, skip=()):
    """USD for one day. rebate: None = the frozen rate of each tape, else one rate for all, USD x 10^4. extra: added to it."""
    return sum(net_e4(r, (tape_rebates(cfg, s) if rebate is None else rebate) + extra) for s, r in names.items() if s not in skip) / 1e4


def shares(names, *kinds):
    return sum(r[k] for r in names.values() for k in kinds or ("maker", "taker"))


def break_even_shift(days, cfg):
    """How far every tape's rebate can fall (USD x 10^4 a share) before the mean of these days is zero, fills unchanged."""
    return 1e4 * sum(desk_net(d, cfg) for d in days) / sum(shares(d, "maker") for d in days)


def average_rebate(days, cfg):
    """Share-weighted, USD x 10^4."""
    return sum(tape_rebates(cfg, s) * r["maker"] for d in days for s, r in d.items()) / sum(shares(d, "maker") for d in days)


# ---- running ---------------------------------------------------------------------------------------
def cache_path(cache, variant, day):
    return os.path.join(cache, f"{variant}_{day}.json")


def load(cache, variant, day):
    with open(cache_path(cache, variant, day), encoding="utf-8") as f:
        return json.load(f)["names"]


def save(cache, variant, day, flags, names):
    path = cache_path(cache, variant, day)
    with open(path + ".tmp", "w", encoding="utf-8") as f:
        json.dump({"flags": flags, "names": names}, f)
    os.replace(path + ".tmp", path)


def is_done(cache, variant, day, flags):
    path = cache_path(cache, variant, day)
    if not os.path.exists(path):
        return False
    with open(path, encoding="utf-8") as f:
        if json.load(f)["flags"] != flags:
            sys.exit(f"{path} was made with other flags: use a fresh --cache")
    return True


def check_baseline(cache, cfg):
    """Stop unless the frozen desk reproduces the documented results."""
    log = read_log(os.path.join(HERE, "..", "docs", "fresh_days.jsonl"))
    for e in log:
        if e["kind"] == "result" and e["day"] in ERAS["2026"]:
            got = round(sum(round(net_e4(r, tape_rebates(cfg, s)) / 1e4, 4) for s, r in load(cache, "base", e["day"]).items()), 2)
            if got != e["net_usd"]:
                sys.exit(f"BASELINE WRONG: {e['day']} gives {got}, the log says {e['net_usd']}")
    for era, want in DOCUMENTED.items():
        got = mean(sum(r["engine_net_usd"] for r in load(cache, "base", d).values()) for d in ERAS[era])
        if round(got) != want:
            sys.exit(f"BASELINE WRONG: {era} averages {got:.2f}, docs/ROUND8.md says {want}")
    for d in DAYS:
        for s, r in load(cache, "base", d).items():
            if abs(net_e4(r, tape_rebates(cfg, s)) / 1e4 - r["engine_net_usd"]) > 0.0101:
                sys.exit(f"{d} {s}: the ledger does not reconcile with the engine")
    print("baseline reproduces every documented round 8 result")


def quotable(cfg, day_base):
    limit = float(cfg["flags"]["--select-max-price"])
    skip = {s for s, r in day_base.items() if r["low_usd"] > limit}
    assert not any(day_base[s]["maker"] + day_base[s]["taker"] for s in skip), "a name above the price limit traded"
    return [s for s in day_base if s not in skip]


def run_variant(a, cfg, name, day, flags, symbols):
    if is_done(a.cache, name, day, flags):
        return
    paths = {s: os.path.join(a.data, day, s + "_ITCH50.bin") for s in symbols}
    paths = {s: p for s, p in paths.items() if os.path.exists(p) and os.path.getsize(p)}
    paths = dict(sorted(paths.items(), key=lambda kv: -os.path.getsize(kv[1])))
    with ThreadPoolExecutor(a.jobs) as pool:
        got = dict(zip(paths, pool.map(lambda s: replay(a.backtest, paths[s], s, flags, a.cache), paths)))
    if name == "latency":
        for us in LATENCIES:
            save(a.cache, f"latency{us}", day, flags, {s: r[str(us)] for s, r in got.items()})
        save(a.cache, name, day, flags, {})
    else:
        save(a.cache, name, day, flags, {s: r[None] for s, r in got.items()})


def run(a, cfg):
    os.makedirs(a.cache, exist_ok=True)
    flags = {**cfg["flags"], "--tapes": os.path.join(HERE, "tapes.csv")}
    start = time.time()
    for day in DAYS:
        run_variant(a, cfg, "base", day, flags, cfg["symbols"])
    check_baseline(a.cache, cfg)
    todo = [(name, day, {**flags, **change}) for name, change in variants(flags).items() for day in DAYS]
    for n, (name, day, f) in enumerate(todo, 1):
        run_variant(a, cfg, name, day, f, quotable(cfg, load(a.cache, "base", day)))
        print(f"{n}/{len(todo)} {name} {day} {time.time() - start:.0f} s", flush=True)


# ---- the tables, as markdown -------------------------------------------------------------------------
def usd(x):
    return f"{'-' if round(x) < 0 else ''}${abs(round(x)):,}"


def rate(e4_per_share):
    return f"{'-' if e4_per_share < 0 else ''}${abs(e4_per_share) / 1e4:.5f}"


def interval(values):
    lo, hi = t_interval(values)
    return f"{usd(lo)} to {usd(hi)}"


def table(head, rows):
    print("| " + " | ".join(head) + " |\n|---" + "|---:" * (len(head) - 1) + "|")
    for r in rows:
        print("| " + " | ".join(map(str, r)) + " |")
    print()


def crossing(xs, ys):
    """Where the line through (xs, ys) first crosses zero, or None."""
    for (x0, y0), (x1, y1) in zip(zip(xs, ys), zip(xs[1:], ys[1:])):
        if y0 <= 0 < y1:
            return x0 - y0 * (x1 - x0) / (y1 - y0)
    return None


def fee_tables(get, cfg):
    print("## 1. Fees\n")
    rows = []
    for g, days in GROUPS.items():
        ds = [get("base", d) for d in days]
        by_tape = [mean(sum(r["maker"] for s, r in d.items() if cfg["symbols"][s] == t) for d in ds) for t in "ABC"]
        nets, maker = [desk_net(d, cfg) for d in ds], mean(shares(d, "maker") for d in ds)
        avg, fall = average_rebate(ds, cfg), break_even_shift(ds, cfg)
        rows.append((g, len(days), usd(mean(nets)), interval(nets), *(f"{x:,.0f}" for x in by_tape), f"{mean(shares(d, 'taker') for d in ds):,.0f}",
                     rate(avg), rate(avg - fall), f"${maker / 1e4:,.0f}",
                     rate(1e4 * sum(nets) / sum(map(shares, ds)))))
    table(("Era", "Days", "Net a day", "95% t interval", "Maker, tape A", "tape B", "tape C", "Taker", "Average rebate", "Break-even average rebate",
           "Worth of $0.0001", "Net per share = break-even extra cost"), rows)
    print("Volume tiers: how many times today's added volume each would take\n")
    rows = []
    for era, bn in CONSOLIDATED_BN.items():
        maker = mean(shares(get("base", d), "maker") for d in ERAS[era])
        rows.append((era, f"{maker / 1e6:.2f}m", f"{bn} bn", f"{maker / bn / 1e9:.4%}", *(f"{t * bn * 1e9 / maker:.0f}x" for t in TIERS)))
    table(("Era", "Shares added a day", "US volume", "share", *(f"{t:.2%} tier" for t in TIERS)), rows)
    print("Net a day at one rebate for every tape: repriced fills / engine replayed at that rebate\n")
    rows = [(f"${r / 1e4:.4f}", *(f"{usd(mean(desk_net(get('base', d), cfg, r) for d in days))} / "
                                  f"{usd(mean(desk_net(get(f'rebate{r}', d), cfg, r) for d in days))}" for days in GROUPS.values())) for r in REBATES]
    table(("Rebate", *GROUPS), rows)
    cross = [crossing(REBATES, [mean(desk_net(get(f"rebate{r}", d), cfg, r) for d in days) for r in REBATES]) for days in GROUPS.values()]
    table(("Replayed", *GROUPS), [("break-even rebate", *("none needed" if c is None else rate(c) for c in cross))])


def speed_tables(get, cfg):
    print("## 2. Speed\n")
    nets = {us: {d: desk_net(get(f"latency{us}", d), cfg) for d in DAYS} for us in LATENCIES}
    for d in DAYS:
        assert nets[50][d] == desk_net(get("base", d), cfg)
    print("Net a day; report latency fixed at 25 us as frozen\n")
    table(("Decision to market", *GROUPS, "Dec 2025 + 2026, interval", "days above zero"),
          [(f"{us:,} us", *(usd(mean(n[d] for d in days)) for days in GROUPS.values()), interval([n[d] for d in RECENT]),
            f"{sum(n[d] > 0 for d in DAYS)}/{len(DAYS)}") for us, n in nets.items()])
    table(("Reports slower too", *GROUPS), [(f"{us:,} us, reports {us // 2} us", *(usd(mean(desk_net(get(f"slow_reports{us}", d), cfg) for d in days))
                                                                            for days in GROUPS.values())) for us in (200, 1000)])
    print(f"What being faster is worth, paired by day (a year = {TRADING_DAYS} days)\n")
    rows = []
    for us, fast in ((1000, 50), (200, 50), (50, 10)):
        for g in ("Dec 2025 + 2026", "2026"):
            gain = [nets[fast][d] - nets[us][d] for d in GROUPS[g]]
            lo = t_interval(gain)[0]
            rows.append((f"{us:,} to {fast} us", g, usd(mean(gain)), interval(gain), usd(TRADING_DAYS * mean(gain)), usd(TRADING_DAYS * max(lo, 0))))
    table(("From", "Days", "Gain a day", "95% t interval", "A year at the mean", "A year at the lower bound"), rows)
    rows = []
    for g in ("2025-12", "2026", "Dec 2025 + 2026", "all 21 days"):
        n = [nets[50][d] for d in GROUPS[g]]
        rows.append((g, usd(TRADING_DAYS * mean(n)), usd(TRADING_DAYS * t_interval(n)[0])))
    table(("Total fixed cost the desk could carry", "a year at the mean", "a year at the lower bound"), rows)


def size_tables(get, cfg):
    print("## 3. Size\n")
    nets = {(k, i): {d: desk_net(get(size_name(k, i), d), cfg) for d in DAYS} for i in IMPACTS for k in SIZES}
    rows = []
    for (k, i), n in nets.items():
        ds = [get(size_name(k, i), d) for d in RECENT]
        traded = [r for d in ds for r in d.values() if r["maker"]]
        part = [(r["maker"] + r["taker"]) / r["market_volume"] for r in traded]
        shallow = sum(sum(r["depth"][: DEPTHS.index(int(200 * k)) + 1]) for r in traded) / sum(r["maker"] for r in traded)
        rows.append((f"{k:g}x", f"{i} s", *(usd(mean(n[d] for d in days)) for days in GROUPS.values()), interval([n[d] for d in RECENT]),
                     usd(mean(desk_net(d, cfg, 0) for d in ds)), f"{mean(map(shares, ds)) / 1e6:.2f}m",
                     f"{sum(shares(d) for d in ds) / sum(r['market_volume'] for r in traded):.1%}",
                     f"{sum(x > 0.05 for x in part)}/{len(part)}", f"{max(part):.0%}", f"{shallow:.0%}"))
    print("The last six columns are for December 2025 and 2026.\n")
    table(("Size", "Impact half-life", *GROUPS, "interval", "without rebate", "shares a day", "of Nasdaq volume in the names traded",
           "name-days above 5%", "largest", "filled where our quote exceeds everyone else's size"), rows)
    print("Each doubling, December 2025 and 2026, paired by day (fresh days: 5% test, 80% power, same day-to-day spread)\n")
    rows = []
    for i in IMPACTS:
        for a, b in zip(SIZES, SIZES[1:]):
            gain = [nets[b, i][d] - nets[a, i][d] for d in RECENT]
            base = mean(nets[a, i][d] for d in RECENT)
            rows.append((f"{a:g}x to {b:g}x", f"{i} s", usd(mean(gain)), interval(gain), f"{mean(gain) / base:+.0%}",
                         f"{sum(x > 0 for x in gain)}/{len(gain)}",
                         days_needed(mean(gain), stdev(gain)), days_needed(mean(gain) / 2, stdev(gain))))
    table(("Step", "Impact half-life", "Extra a day", "95% t interval", "Change", "Days better", "fresh days to confirm it", "if the truth is half"), rows)


def name_tables(get, cfg):
    print("## 4. Concentration (names picked after the fact)\n")
    day = {d: {s: net_e4(r, tape_rebates(cfg, s)) / 1e4 for s, r in get("base", d).items()} for d in DAYS}

    def totals(days):
        t = {}
        for d in days:
            for s, v in day[d].items():
                t[s] = t.get(s, 0.0) + v
        return dict(sorted(t.items(), key=lambda kv: -kv[1]))
    rows = []
    for g, days in GROUPS.items():
        t = totals(days)
        top, net = list(t)[:3], sum(t.values())
        elsewhere = list(totals([d for d in DAYS if d not in days]))[:3]
        left = [sum(v for s, v in day[d].items() if s not in top) for d in days]
        honest = [sum(v for s, v in day[d].items() if s not in elsewhere) for d in days]
        rows.append((g, ", ".join(f"{s} {t[s] / net:.0%}" for s in list(t)[:5]), f"{sum(v > 0 for v in t.values())}/{sum(v != 0 for v in t.values())}",
                     usd(net / len(days)), usd(mean(left)), interval(left), f"{sum(x > 0 for x in left)}/{len(left)}",
                     f"{', '.join(elsewhere)}: {usd(mean(honest))}" if elsewhere else "-"))
    table(("Era", "Five best names, share of net", "names in profit", "net a day", "without its top three", "95% t interval", "days above zero",
           "without the top three of the other days"), rows)


def report(cache, cfg):
    seen = {}

    def get(variant, day):
        if (variant, day) not in seen:
            seen[variant, day] = load(cache, variant, day)
        return seen[variant, day]
    print("EXPLORATORY: all days are spent. Below 10 days no interval is trustworthy, below 30 it is rough (docs/STATISTICS.md).\n")
    fee_tables(get, cfg)
    speed_tables(get, cfg)
    size_tables(get, cfg)
    name_tables(get, cfg)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("run", "report"))
    ap.add_argument("--cache", required=True)
    ap.add_argument("--backtest", default="build/backtest")
    ap.add_argument("--data", default="data/itch/subsets")
    ap.add_argument("--jobs", type=int, default=2)
    a = ap.parse_args()
    with open(os.path.join(HERE, "frozen_config.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    if a.command == "run":
        run(a, cfg)
    else:
        check_baseline(a.cache, cfg)
        report(a.cache, cfg)


if __name__ == "__main__":
    main()
