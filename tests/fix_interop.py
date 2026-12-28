"""Interoperability with an independent FIX engine (optional; needs `pip install quickfix simplefix` in a venv).

  python3 tests/fix_interop.py BUILD_DIR WORK_DIR   (a new or empty directory)

1. fix_client (market maker, our session engine) trades with a QuickFIX acceptor, which is stopped and restarted
   once and which loses its connection abruptly several times. Both sides must end with the same position and cash.
2. A QuickFIX initiator trades with fix_acceptor.
3. simplefix parses and re-encodes tests/golden/fix_messages.txt to the same bytes.
Loopback only; credentials are random for each run.
"""
import os
import pathlib
import random
import re
import secrets
import socket
import subprocess
import sys
import threading
import time

import quickfix as fix
import simplefix

BUILD, WORK = pathlib.Path(sys.argv[1]).resolve(), pathlib.Path(sys.argv[2]).resolve()
ROOT = pathlib.Path(__file__).resolve().parents[1]
WORK.mkdir(parents=True, exist_ok=True)
if any(WORK.iterdir()):
    sys.exit(f"{WORK} is not empty: message stores of an earlier run would make both sides start from different books")
USER, PASSWORD = "interop", secrets.token_hex(12)
ENV = {**os.environ, "FIX_USERNAME": USER, "FIX_PASSWORD": PASSWORD}
P_VENUE, P_RELAY, P_OURS = 18280, 18281, 18282


def get(m, t):
    return m.getField(t) if m.isSetField(t) else None


class Venue(fix.Application):
    """A small order book keeper on top of QuickFIX."""

    def __init__(self):
        super().__init__()
        self.lock = threading.RLock()
        self.orders, self.ids = [], {}
        self.shares = self.cash = self.n = self.dups = self.logons = self.rejects = 0
        self.sid = None
        self.rng = random.Random(5)

    def onCreate(self, s): self.sid = s
    def onLogon(self, s): self.logons += 1
    def onLogout(self, s): pass
    def toApp(self, m, s): pass
    def toAdmin(self, m, s): pass

    def fromAdmin(self, m, s):
        kind = m.getHeader().getField(35)
        if kind == "A" and (get(m, 553), get(m, 554)) != (USER, PASSWORD):
            raise fix.RejectLogon("refused")
        if kind == "3":
            self.rejects += 1
            print("client rejected:", m.toString().replace("\x01", "|"))

    def report(self, o, exec_type, status, cid, orig=None, last=None, mass=None, final=False):
        m = fix.Message()
        m.getHeader().setField(35, "8")
        self.n += 1
        leaves = o["qty"] - o["cum"] if o["open"] else 0
        f = {37: o["vid"], 11: cid, 17: self.n, 150: exec_type, 39: status, 55: "TEST", 54: o["side"], 38: o["qty"], 40: 2, 44: f"{o['px'] / 1e4:.4f}",
             151: leaves, 14: o["cum"], 6: f"{o['val'] / o['cum'] / 1e4:.8f}" if o["cum"] else 0}
        if orig: f[41] = orig
        if last: f[32], f[31], f[851] = last[0], f"{last[1] / 1e4:.4f}", 1
        if mass: f[584], f[911] = mass, sum(x["open"] for x in self.orders)
        if final: f[912] = "Y"
        for t, v in f.items():
            m.setField(t, str(v))
        m.setField(fix.TransactTime())
        fix.Session.sendToTarget(m, self.sid)

    @staticmethod
    def status(o):
        return ("1" if o["cum"] else "0") if o["open"] else "2" if o["cum"] >= o["qty"] else "4"

    def fromApp(self, m, s):
        with self.lock:
            kind, cid = m.getHeader().getField(35), get(m, 11)
            if kind in "DFG":
                if cid in self.ids or get(m.getHeader(), 43) == "Y":
                    self.dups += 1
                    return
            if kind == "D":
                o = dict(vid=f"Q{len(self.orders) + 1}", id=cid, side=get(m, 54), px=round(float(get(m, 44)) * 1e4), qty=int(get(m, 38)), cum=0, val=0, open=True)
                self.orders.append(o)
                self.ids[cid] = o
                self.report(o, "0", "0", cid)
            elif kind in "FG":
                o = self.ids.get(get(m, 41))
                if not o or not o["open"]:
                    r = fix.Message()
                    r.getHeader().setField(35, "9")
                    for t, v in {37: o["vid"] if o else "NONE", 11: cid, 41: get(m, 41), 39: self.status(o) if o else "8", 434: "1" if kind == "F" else "2", 102: "0" if o else "1"}.items():
                        r.setField(t, v)
                    fix.Session.sendToTarget(r, self.sid)
                    return
                self.ids[cid] = o
                prev, o["id"] = o["id"], cid
                if kind == "F":
                    o["open"] = False
                    self.report(o, "4", "4", cid, prev)
                else:
                    o["px"], o["qty"] = round(float(get(m, 44)) * 1e4), max(int(get(m, 38)), o["cum"])
                    o["open"] = o["qty"] > o["cum"]
                    self.report(o, "5", self.status(o), cid, prev)
            elif kind == "H":
                o = self.ids.get(cid)
                if o: self.report(o, "I", self.status(o), o["id"])
                else: self.report(dict(vid="NONE", side=get(m, 54), px=0, qty=0, cum=0, val=0, open=False), "I", "8", cid)
            elif kind == "AF":
                live = [o for o in self.orders if o["open"]]
                for i, o in enumerate(live):
                    self.report(o, "I", self.status(o), o["id"], mass=get(m, 584), final=i + 1 == len(live))
                if not live:
                    self.report(dict(vid="NONE", side="1", px=0, qty=0, cum=0, val=0, open=False), "I", "8", "NONE", mass=get(m, 584), final=True)

    def trade(self):
        with self.lock:
            live = [o for o in self.orders if o["open"]]
            if not live: return
            o = self.rng.choice(live)
            q, px, s = self.rng.randint(1, o["qty"] - o["cum"]), o["px"], 1 if o["side"] == "1" else -1
            o["cum"] += q; o["val"] += q * px
            self.shares += s * q; self.cash -= s * q * px
            o["open"] = o["cum"] < o["qty"]
            self.report(o, "F", self.status(o), o["id"], last=(q, px))


class Relay(threading.Thread):
    """TCP relay that can cut the connection without warning."""

    def __init__(self, port, to):
        super().__init__(daemon=True)
        self.to, self.pair, self.cuts = to, [], 0
        self.l = socket.create_server(("127.0.0.1", port))
        self.start()

    def run(self):
        while True:
            a, _ = self.l.accept()
            try: b = socket.create_connection(("127.0.0.1", self.to), 2)
            except OSError: a.close(); continue
            self.pair = [a, b]
            for x, y in ((a, b), (b, a)):
                threading.Thread(target=self.copy, args=(x, y), daemon=True).start()

    @staticmethod
    def copy(x, y):
        try:
            while d := x.recv(4096): y.sendall(d)
        except OSError: pass
        for s in (x, y):
            try: s.shutdown(socket.SHUT_RDWR)
            except OSError: pass

    def cut(self):
        self.cuts += 1
        for s in self.pair:
            try: s.shutdown(socket.SHUT_RDWR)
            except OSError: pass


def settings(name, kind, port, sender, target):
    p = WORK / f"{name}.cfg"
    p.write_text(f"""[DEFAULT]
ConnectionType={kind}
FileStorePath={WORK / name}
StartTime=00:00:00
EndTime=00:00:00
UseDataDictionary=N
HeartBtInt=30
ReconnectInterval=1
SocketReuseAddress=Y
SocketNodelay=Y
SocketAcceptAddress=127.0.0.1
[SESSION]
BeginString=FIXT.1.1
DefaultApplVerID=FIX.5.0SP2
SenderCompID={sender}
TargetCompID={target}
SocketAcceptPort={port}
SocketConnectHost=127.0.0.1
SocketConnectPort={port}
""")
    return fix.SessionSettings(str(p))


def client_against_quickfix():
    v = Venue()
    def acceptor():
        s = settings("qf_venue", "acceptor", P_VENUE, "VENUE", "CLIENT")
        a = fix.SocketAcceptor(v, fix.FileStoreFactory(s), s)
        a.start()
        return a, s
    a, keep = acceptor()
    relay = Relay(P_RELAY, P_VENUE)
    c = subprocess.Popen([BUILD / "fix_client", "--port", str(P_RELAY), "--store", WORK / "ours.store", "--seconds", "20"], env=ENV, stdout=subprocess.PIPE, text=True)
    t0, cuts, restarted = time.time(), [4, 8, 14], False
    while c.poll() is None and time.time() - t0 < 60:
        time.sleep(0.02)
        up = time.time() - t0
        if up < 20: v.trade()
        if cuts and up > cuts[0]: cuts.pop(0); relay.cut()
        if up > 11 and not restarted:
            restarted = True
            a.stop()
            a = keep = None  # the old engine unregisters its session when it is destroyed
            a, keep = acceptor()
    out = c.communicate(timeout=5)[0]
    a.stop()
    print(out.strip())
    got = re.search(r"orders sent (\d+), open (\d+), position (-?\d+), cash_e4 (-?\d+).*trouble: (.*)", out)
    ok = c.returncode == 0 and got and (int(got[2]), int(got[3]), int(got[4])) == (0, v.shares, v.cash) and v.dups == 0 and v.rejects == 0 and got[5] == "none"
    print(f"1. client with QuickFIX acceptor: {'ok' if ok else 'FAILED'}; venue: {len(v.orders)} orders, {sum(o['open'] for o in v.orders)} open, position {v.shares}, "
          f"cash_e4 {v.cash}, repeated {v.dups}, rejects {v.rejects}, logons {v.logons}, cuts {relay.cuts}, one venue restart")
    return ok


class Trader(fix.Application):
    def __init__(self):
        super().__init__()
        self.sid, self.types, self.up = None, [], threading.Event()

    def onCreate(self, s): self.sid = s
    def onLogon(self, s): self.up.set()
    def onLogout(self, s): pass
    def toApp(self, m, s): pass
    def fromAdmin(self, m, s): self.types.append(m.getHeader().getField(35))
    def fromApp(self, m, s): self.types.append(m.getHeader().getField(35) + (get(m, 150) or get(m, 102) or ""))

    def toAdmin(self, m, s):
        if m.getHeader().getField(35) == "A":
            m.setField(553, USER); m.setField(554, PASSWORD)

    def say(self, kind, **f):
        m = fix.Message()
        m.getHeader().setField(35, kind)
        for t, v in f.items(): m.setField(int(t[1:]), str(v))
        m.setField(fix.TransactTime())
        fix.Session.sendToTarget(m, self.sid)
        time.sleep(0.3)


def quickfix_against_ours():
    srv = subprocess.Popen([BUILD / "fix_acceptor", "--port", str(P_OURS), "--seconds", "12", "--trade-every-ms", "0"], env=ENV, stdout=subprocess.PIPE, text=True)
    time.sleep(0.5)
    t = Trader()
    s = settings("qf_client", "initiator", P_OURS, "CLIENT", "VENUE")
    i = fix.SocketInitiator(t, fix.FileStoreFactory(s), s)
    i.start()
    up = t.up.wait(8)
    if up:
        o = dict(_55="TEST", _54=1, _38=100, _40=2, _44="100.01")
        t.say("D", _11="A1", **o)
        t.say("G", _11="A2", _41="A1", **{**o, "_38": 200})
        t.say("H", _11="A2", _55="TEST", _54=1)
        t.say("AF", _584="m1", _585=7)
        t.say("1", _112="hello")
        t.say("F", _11="A3", _41="A2", _55="TEST", _54=1, _38=200)
        t.say("F", _11="A4", _41="A2", _55="TEST", _54=1, _38=200)
        t.say("AE", _571="x")
    i.stop()
    srv.communicate(timeout=20)
    want = ["A", "80", "85", "8I", "8I", "0", "84", "90", "j", "5"]
    ok = up and t.types == want
    print(f"2. QuickFIX initiator with fix_acceptor: {'ok' if ok else 'FAILED'}; received {' '.join(t.types)}")
    return ok


def golden_with_simplefix():
    n = 0
    for line in (ROOT / "tests/golden/fix_messages.txt").read_text().splitlines():
        raw = line.split(" ", 1)[1].replace("|", "\x01").encode()
        p = simplefix.FixParser()
        p.append_buffer(raw)
        m = p.get_message()
        if m is None or m.encode() != raw:
            print("3. simplefix disagrees about", line)
            return False
        n += 1
    print(f"3. simplefix re-encodes all {n} golden messages to the same bytes: ok")
    return True


from importlib.metadata import version  # noqa: E402
print("quickfix", version("quickfix"), "simplefix", version("simplefix"))
results = [golden_with_simplefix(), quickfix_against_ours(), client_against_quickfix()]
sys.stdout.flush()
os._exit(0 if all(results) else 1)
