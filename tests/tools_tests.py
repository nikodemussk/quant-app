"""Tests for the statistics tools:  QA_BUILD=build python3 tests/tools_tests.py
Those that need the backtest and synth_gen binaries skip themselves when they are not built. QA_SEEDS=10 synthetic days."""
import bisect
import csv
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import fresh_day  # noqa: E402
import uncertainty as un  # noqa: E402
from ledger import e4, load_run, regulatory_e4  # noqa: E402
from pnl_attribution import PARTS, attribute  # noqa: E402

BUILD = os.path.abspath(os.environ.get("QA_BUILD", os.path.join(ROOT, "build")))
BACKTEST, SYNTH = (os.path.join(BUILD, x) for x in ("backtest", "synth_gen"))
BUILT = os.path.exists(BACKTEST) and os.path.exists(SYNTH)


def slurp(path):
    with open(path) as f:
        return f.read()


def spit(path, text):
    with open(path, "w") as f:
        f.write(text)


class Statistics(unittest.TestCase):
    def test_quantiles_match_tables(self):
        for p, df, want in ((0.975, 2, 4.302653), (0.975, 10, 2.228139), (0.95, 30, 1.697261)):
            self.assertAlmostEqual(un.t_ppf(p, df), want, 5)
        for p, df, want in ((0.975, 2, 7.377759), (0.025, 10, 3.246973), (0.95, 99, 123.225221)):
            self.assertAlmostEqual(un.chi2_ppf(p, df), want, 4)

    def test_days_needed_has_the_promised_power(self):
        rng = random.Random(3)
        n = un.days_needed(100, 200)
        hits = 0
        for _ in range(1500):
            lo, hi = un.t_interval([rng.gauss(100, 200) for _ in range(n)])
            hits += lo > 0 or hi < 0
        self.assertAlmostEqual(hits / 1500, 0.80, delta=0.04)

    def test_three_days_never_get_an_interval_or_a_tiny_probability(self):
        import contextlib
        import io
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            un.report("x", un.analyse({"a": [2971], "b": [2715], "c": [2965]}))
        text = out.getvalue()
        self.assertIn("NO TRUSTWORTHY INTERVAL", text)
        self.assertNotIn("95% interval", text)
        self.assertNotIn("0.0%", text)

    def test_minute_blocks_keep_the_daily_total(self):
        m = [1.0] * 388
        self.assertTrue(all(abs(x - 388) < 1e-9 for x in un.minute_draws([m], 30, 20, random.Random(1))))

    def test_regulatory_fee_rounds_like_the_engine(self):
        self.assertEqual(regulatory_e4(500_000), 12)       # 10.3 + 1.95
        self.assertEqual(regulatory_e4(9_250_000), 193)    # a tie, which fused multiply-add resolves upwards


@unittest.skipUnless(BUILT, "backtest and synth_gen are not built")
class AgainstTheEngine(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp()
        cls.runs = []
        for seed in range(1, int(os.environ.get("QA_SEEDS", "10")) + 1):
            d = os.path.join(cls.tmp, str(seed))
            os.makedirs(d)
            subprocess.run([SYNTH, d, str(seed), "15"], check=True, capture_output=True)
            cls.runs.append((seed, d, cls.run_bt(d, "r")))

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp)

    @staticmethod
    def run_bt(d, name, *flags):
        subprocess.run([BACKTEST, "--itch", d + "/SYNTH_ITCH50.bin", "--symbols", "SYNTH", "--out", f"{d}/{name}", *flags],
                       check=True, capture_output=True)
        return load_run(f"{d}/{name}/SYNTH")

    def test_attribution_sums_to_the_engines_net(self):
        for seed, _, run in self.runs:
            for h in (1, 10, 60):
                a = attribute(run, h)
                self.assertEqual(sum(a[k] for k in PARTS), a["net"])
                self.assertLessEqual(abs(a["net"] / 1e4 - run.summary["net_pnl_usd"]), 0.0051, f"seed {seed}")

    def test_spread_and_adverse_match_the_recorded_book(self):
        # Independent of the engine: mids straight from the LOBSTER order-book file of the same day.
        stem = "SYNTH_2012-06-21_34200000_57600000_"
        for seed, d, run in self.runs:
            ts, mid2 = [], []
            with open(f"{d}/{stem}message_10.csv") as m, open(f"{d}/{stem}orderbook_10.csv") as o:
                for a, b in zip(csv.reader(m), csv.reader(o)):
                    ts.append(float(a[0]))
                    mid2.append(int(b[0]) + int(b[2]))
            # A fill is reported 25 us after the event that caused it. A sweeping order prints several events at one
            # time, and the reference is the mid before OUR event: it must be one of the recorded ones.
            # (Our own taking orders arrive between market events: then it is simply the last mid.)
            for f in run.fills:
                i, j = bisect.bisect_left(ts, f.t - 26e-6), bisect.bisect_right(ts, f.t - 24e-6)
                self.assertIn(f.mid2, mid2[i - 1:max(i, j - 1)], f"seed {seed}")
            mark = sum(f.sign * f.qty * (mid2[bisect.bisect_right(ts, f.t + 10) - 1] - 2 * f.px) for f in run.fills) / 2
            a = attribute(run, 10)
            shares = sum(f.qty for f in run.fills)
            self.assertAlmostEqual((a["spread"] + a["adverse"]) / 1e4, mark / 1e4, delta=0.01 + 5.1e-6 * shares, msg=f"seed {seed}")

    def test_repriced_fees_equal_a_real_rerun(self):
        rng = random.Random(5)
        for seed, d, run in self.runs:
            reb, take = rng.randrange(0, 40) / 1e4, rng.randrange(0, 40) / 1e4
            sec, taf = round(rng.uniform(0, 60), 2), round(rng.uniform(0, 0.0005), 6)
            real = self.run_bt(d, "fees", "--rebate", f"{reb:.4f}", "--take-fee", f"{take:.4f}", "--sec-fee-per-million", str(sec),
                               "--taf-per-share", str(taf))
            self.assertEqual([(f.t, f.px, f.qty) for f in real.fills], [(f.t, f.px, f.qty) for f in run.fills])
            self.assertLessEqual(abs(run.net(reb, take, sec, taf) / 1e4 - real.summary["net_pnl_usd"]), 0.0051, f"seed {seed}")

    def fresh(self, *args, ok=True):
        p = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "fresh_day.py"), "--backtest", BACKTEST, *args],
                           capture_output=True, text=True, check=False)
        self.assertEqual(p.returncode == 0, ok, p.stdout + p.stderr)
        return p.stdout + p.stderr

    def test_fresh_day_protocol(self):
        w = os.path.join(self.tmp, "fresh")
        os.makedirs(w)
        cfg = json.loads(slurp(os.path.join(ROOT, "tools", "frozen_config.json")))
        cfg["symbols"] = {"SYNTH": "C"}
        cfg["flags"]["--tapes"] = w + "/tapes.csv"
        spit(w + "/tapes.csv", "SYNTH,C\n")
        c, log = w + "/cfg.json", w + "/log.jsonl"
        spit(c, json.dumps(cfg))
        base = ("--config", c, "--log", log)
        for day, src in (("20250102", 1), ("20250103", 1), ("20250106", 2), ("20250104", 3)):
            os.makedirs(f"{w}/{day}")
            shutil.copy(f"{self.tmp}/{src}/SYNTH_ITCH50.bin", f"{w}/{day}/")
        self.assertIn("nothing has been frozen", self.fresh(*base, f"{w}/20250102", ok=False))
        self.fresh(*base, "--freeze", "test")
        self.assertIn("weekend", self.fresh(*base, f"{w}/20250104", ok=False))
        self.assertIn("20250102: net", self.fresh(*base, f"{w}/20250102"))
        self.assertIn("already been used", self.fresh(*base, f"{w}/20250102", ok=False))
        self.assertIn("another name", self.fresh(*base, f"{w}/20250103", ok=False))
        cfg["flags"]["--qty"] = "100"
        spit(c, json.dumps(cfg))
        self.assertIn("differs from the frozen", self.fresh(*base, f"{w}/20250106", ok=False))
        self.fresh(*base, "--freeze", "smaller size")
        self.assertIn("20250106: net", self.fresh(*base, f"{w}/20250106"))
        lines = slurp(log).splitlines()
        self.assertEqual([json.loads(x)["kind"] for x in lines], ["freeze", "started", "result", "freeze", "started", "result"])
        net = json.loads(lines[2])["net_usd"]
        spit(log, "\n".join(lines).replace(f'"net_usd": {net}', f'"net_usd": {net + 1000}') + "\n")
        self.assertIn("hash chain", self.fresh(*base, "--status", ok=False))
        # an engine that trades differently from the frozen one is refused
        e = [json.loads(x) for x in lines]
        os.remove(log)
        chain = fresh_day.read_log(log)
        fresh_day.append(log, chain, "freeze", reason="x", config=e[3]["config"], engine="0" * 64)
        self.assertIn("does not trade like", self.fresh(*base, f"{w}/20250106", ok=False))


if __name__ == "__main__":
    unittest.main()
