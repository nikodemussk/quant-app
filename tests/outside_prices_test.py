"""tools/outside_prices.py finds a planted warning, and none in noise. Skipped without numpy. book_at is checked against a hand-made stream."""
import contextlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
try:
    import numpy as np
    import outside_prices as op
except ImportError:
    np = None

BUILD = os.environ.get("QA_BUILD", "build")


def message(kind, t, body):
    m = kind + struct.pack(">HH", 1, 0) + t.to_bytes(6, "big") + body
    return struct.pack(">H", len(m)) + m


class BookAt(unittest.TestCase):
    def test_knows_everything_up_to_the_moment_and_nothing_after(self):
        def add(t, ref, side, q, p):
            return message(b"A", t, struct.pack(">Q", ref) + side + struct.pack(">I", q) + b"X       " + struct.pack(">I", p))
        tape = add(100, 1, b"B", 300, 10_000) + add(200, 2, b"S", 500, 10_100) + message(b"E", 300, struct.pack(">QIQ", 1, 100, 1)) \
            + message(b"E", 300, struct.pack(">QIQ", 2, 500, 2))
        with tempfile.NamedTemporaryFile(suffix=".bin") as f:
            f.write(tape)
            f.flush()
            out = subprocess.run([f"{BUILD}/book_at", f.name], input="99\n100\n200\n299\n300\n900\n", capture_output=True, text=True, check=True).stdout.split()
        both = "10000,300,10100,500,0"
        self.assertEqual(out, ["0,0,0,0,0", "10000,300,0,0,0", both, both, "10000,200,0,0,400", "10000,200,0,0,400"])


@unittest.skipIf(np is None, "needs numpy")
class Models(unittest.TestCase):
    def days(self, strength, seed, count=8):
        rng, out = np.random.default_rng(seed), []
        for _ in range(count):
            n = 6000
            own, outside, placebo = (rng.normal(size=(n, k)) for k in (8, 20, 20))
            worth = -0.3 + 0.3 * own[:, 0] + strength * outside[:, 3] + rng.normal(size=n)
            out.append(dict(own=own, outside=outside, placebo=placebo, worth=worth, qty=np.full(n, 100.0), half_hour=rng.integers(19, 32, n)))
        return out

    def verdicts(self, strength, seed=5):
        d, text = self.days(strength, seed), io.StringIO()
        with contextlib.redirect_stdout(text):
            op.report(op.JUDGE, d[:5], d[5:])
        return [line.rsplit(" ", 1)[1] for line in text.getvalue().splitlines()[-2:]]

    def test_finds_a_planted_warning(self):
        self.assertEqual(self.verdicts(1.0), ["yes", "yes"])

    def test_finds_nothing_in_noise(self):
        # One draw in some dozens passes by luck (none of 100 in a longer run), so count.
        self.assertLessEqual(sum(self.verdicts(0.0, seed)[0] == "yes" for seed in range(100, 108)), 1)

    def test_both_sides_are_seen_alike(self):
        buy = np.array([True, False])
        ours, size, theirs, other, volume = op.touch(np.array([[10_000, 1, 10_100, 2, 7]] * 2, dtype=float), buy)
        self.assertEqual((theirs - ours).tolist(), [100, 100])
        self.assertEqual((size.tolist(), other.tolist(), volume.tolist()), ([1, 2], [2, 1], [7, -7]))


if __name__ == "__main__":
    unittest.main()
