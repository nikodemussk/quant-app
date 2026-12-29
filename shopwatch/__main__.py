"""python3 -m shopwatch check | collect | report

  check    which sources are on and what the others lack; contacts nothing
  collect  one polite pass over the shops, at most once a day (for cron)
  report   what the stored figures say; contacts nothing

Research only: a hypothesis under test, not a trading signal. See docs/SHOPWATCH.md."""
import argparse
import datetime as dt
import os
import sys

from .adapters.config import ConfigError, load
from .adapters.net import Pace, Web
from .adapters.setup import build, scrub, states
from .adapters.store import Broken, History, WorkingFile, only_one
from .application.collect import collect
from .application.report import report

HERE = os.path.dirname(os.path.abspath(__file__))
CAUTION = "Untested hypothesis: these figures have not been shown to say anything about margins or share prices (docs/SHOPWATCH.md)."


def percent(x):
    return f"{x:.0%}"


def measure(name, m):
    if m is None:
        return f"    {name}: not available"
    return (f"    {name}: {percent(m['share'])} of {m['known']} products on sale, median cut {percent(m['median_depth'])}, "
            f"mean cut over all {m['mean_depth']:.1%}")


def show(s):
    last, age = s.last, s.last["sale"]
    lines = [f"{s.company}, {'own brand' if s.role == 'own' else 'resold goods'}, {s.source}: {s.status.state}", f"    why: {s.status.reason}",
             f"    {last['day']}: {last['seen']} of {last['listed']} products seen, {last['third_party']} left out as third-party sellers; "
             f"{s.days} days collected",
             measure("against the list price", last["list"]), measure("against their usual price", last["own"])]
    if age:
        lines.append(f"    now on sale: {age['on_sale']}, for a median of {age['median_days']:.0f} days; "
                     f"{percent(age['share_long'])} of products for 28 days or more")
    if last["yoy"]:
        lines.append(f"    same goods against 52 weeks ago: {last['yoy']['ratio'] - 1:+.1%} ({last['yoy']['matched']} matched)")
    if s.quarter:
        lines.append(f"    price index since {s.quarter[0]} (GEKS, no drift): {s.quarter[1] - 1:+.1%}")
    if s.chain:
        lines.append(f"    price index since {s.chain[0]} (chained daily, may drift): {s.chain[1] - 1:+.1%}")
    return lines


def run_check(config, env, today):
    if config.example:
        yield "This is the EXAMPLE config with made-up products: collect refuses it."
    for s in states(config, env, today):
        yield f"{s.name}: {'off' if s.missing else 'on'}"
        yield from (f"    needs {m}" for m in s.missing)
        yield from (f"    {n}" for n in s.notes)


def run_report(config, desk, history, today):
    yield CAUTION
    for s in report(history.entries, config.companies, desk, today):
        yield from show(s)
    yield f"{len(history.entries)} entries, hash chain intact, head {history.head}"


def main(argv=None, env=os.environ, web=None, pace=None, now=None, out=print):
    ap = argparse.ArgumentParser(prog="shopwatch", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("check", "collect", "report"))
    ap.add_argument("--data", default=os.path.join(HERE, "..", "data", "shopwatch"))
    ap.add_argument("--config", help="default: config.toml in the data folder; start from shopwatch/example.toml")
    a = ap.parse_args(argv)
    now = now or dt.datetime.now(dt.timezone.utc)
    say = lambda line: out(scrub(line, env))
    try:
        config = load(a.config or os.path.join(a.data, "config.toml"), now.date())
        if a.command == "check":
            for line in run_check(config, env, now.date()):
                say(line)
            return 0
        if a.command == "collect" and config.example:
            raise ConfigError("this is the example config: its products do not exist. Write your own, without `example = true`")
        with only_one(os.path.join(a.data, "lock")):
            return work(a, config, env, web or Web(), pace or Pace(), now, say)
    except FileNotFoundError:
        say("no config file: copy shopwatch/example.toml and fill in your own products")
    except (ConfigError, Broken) as e:
        say(str(e))
    return 2


def work(a, config, env, web, pace, now, say):
    history = History(os.path.join(a.data, "history.jsonl"), lambda: now)
    desk = WorkingFile(os.path.join(a.data, "working.json"), config.hours)
    desk.erase_expired(now)
    desk.save()
    if a.command == "report":
        for line in run_report(config, desk, history, now.date()):
            say(line)
        return 0
    sources = build(config, env, web, pace, desk.away, now.date())
    if not sources:
        say("no source is on; see: python3 -m shopwatch check")
        return 1
    for line in collect(config.companies, sources, desk, history, now):
        say(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
