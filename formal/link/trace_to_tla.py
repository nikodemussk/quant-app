"""Turns `formal_link trace` output into the module TraceData that OrderFlowTrace.tla reads."""
import sys

REPORTS = {"Ack", "Fill", "Replaced", "Cancelled", "Rejected"}


def convert(lines):
    number, sent, rows, reports, prices, sizes = {}, 0, [], [], set(), set()
    for line in lines:
        kind, oid, side, px, qty, detail = line.split()
        if kind == "OrderSent":
            sent += 1
            number[oid] = sent
        elif kind == "ReplaceSent":
            sent += 1
        elif kind != "CancelSent" and kind not in REPORTS:
            raise ValueError(f"the trace module does not know {kind}")
        rows.append((kind, number[oid], 1 if side == "B" else -1, int(px), int(qty), kind == "OrderSent" and detail == "1"))
        if kind in REPORTS:
            reports.append(len(rows))
    body = ",\n  ".join(f'[k |-> "{k}", id |-> {i}, side |-> {s}, px |-> {p}, q |-> {q}, ioc |-> {str(c).upper()}]'
                        for k, i, s, p, q, c in rows)
    return ("---- MODULE TraceData ----\nEXTENDS Integers, Sequences\n"
            f"Log == <<\n  {body}>>\nReportAt == <<{', '.join(map(str, reports))}>>\n====\n")


if __name__ == "__main__":
    sys.stdout.write(convert(sys.stdin.read().splitlines()))
