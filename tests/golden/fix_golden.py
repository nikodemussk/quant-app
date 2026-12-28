"""Expected FIX messages, framed here without any of the C++ code: python3 tests/golden/fix_golden.py [--check]

Writes fix_messages.txt ('|' stands for SOH). BodyLength counts the bytes after its own SOH up to and including the
SOH before CheckSum; CheckSum is the sum of all bytes before "10=" modulo 256. fix_tests compares what the client
sends with these lines.
"""
import pathlib
import sys

T = "20260101-00:00:00.000"
HEAD = "49=CLIENT|56=VENUE|34={}|"
CASES = [
    ("logon", "A", 1, f"52={T}|98=0|108=30|553=user|554=pw|1137=9|"),
    ("mass", "AF", 2, f"52={T}|584=1|585=7|"),
    ("order", "D", 3, f"52={T}|11=QA0000001-1|55=TEST|54=1|60={T}|38=200|40=2|44=100.0100|59=0|"),
    ("ioc", "D", 4, f"52={T}|11=QA0000002-1|55=TEST|54=2|60={T}|38=100|40=2|44=0.9900|59=3|"),
    ("replace", "G", 5, f"52={T}|11=QA0000001-2|41=QA0000001-1|37=V1|55=TEST|54=1|60={T}|38=250|40=2|44=100.0200|59=0|"),
    ("cancel", "F", 6, f"52={T}|11=QA0000001-3|41=QA0000001-2|37=V1|55=TEST|54=1|60={T}|38=250|"),
    ("heartbeat", "0", 7, f"52={T}|112=ping|"),
    ("resend", "2", 8, f"52={T}|7=7|16=0|"),
]


def frame(kind, seq, rest):
    body = f"35={kind}|{HEAD.format(seq)}{rest}".replace("|", "\x01")
    msg = f"8=FIXT.1.1\x019={len(body)}\x01{body}"
    return (msg + f"10={sum(msg.encode('ascii')) % 256:03d}\x01").replace("\x01", "|")


text = "".join(f"{name} {frame(k, s, r)}\n" for name, k, s, r in CASES)
path = pathlib.Path(__file__).with_name("fix_messages.txt")
if "--check" in sys.argv:
    ok = path.read_text() == text
    print("fix_messages.txt is", "up to date" if ok else "DIFFERENT")
    sys.exit(0 if ok else 1)
path.write_text(text)
