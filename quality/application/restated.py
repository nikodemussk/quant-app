"""How often the latest report of a number differs from the first one, on a sample of companies that were in the test."""
import random

SAMPLE = 120
SEED = 1
NUMBERS = ("assets", "income", "cash_flow", "gross_profit")
FORMED = range(2012, 2025)


def compare(panel, frames, sample=SAMPLE):
    """{number: [relative change from the first to the latest report]} for the years in which the company was eligible."""
    years = {y: panel.eligible(y) for y in FORMED}
    everyone = sorted(set().union(*years.values()))
    out = {n: [] for n in NUMBERS}
    for cik in random.Random(SEED).sample(everyone, min(sample, len(everyone))):
        for number in NUMBERS:
            first = frames.first_reported(cik, number)
            for formed, known in years.items():
                latest = getattr(known[cik].now, number) if cik in known else None
                if latest and first.get(formed - 1):
                    out[number].append(latest / first[formed - 1] - 1)
    return out


def lines(changes):
    out = []
    for number, c in changes.items():
        if c:
            n = len(c)
            out.append(f"{number:<13}{n:>5} company years; changed by more than 1%: {sum(abs(x) > 0.01 for x in c) / n:.1%}, "
                       f"more than 10%: {sum(abs(x) > 0.1 for x in c) / n:.1%}")
    return out
