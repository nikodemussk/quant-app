"""Shelf prices by month: how they move against general prices or against import costs, using only what had been published."""

MOST_STALE = 2       # months a missing import price may be carried on (it was quarterly before 1994)
MEMORY, LEAST_MEMORY = 60, 24  # months in the running average that stands for the usual drift


def month(year, number):
    return year * 12 + number - 1


def filled(series, most=MOST_STALE):
    """{month: value} with gaps of up to `most` months closed by the last known value."""
    out = {}
    for m in range(min(series), max(series) + 1):
        value = series.get(m)
        if value is None:
            value = next((series[m - k] for k in range(1, most + 1) if m - k in series), None)
        if value is not None:
            out[m] = value
    return out


def yearly(series):
    """{month: change over twelve months in %}"""
    return {m: (v / series[m - 12] - 1) * 100 for m, v in series.items() if m - 12 in series}


def gap(a, b):
    """{month: a less b} where both exist."""
    return {m: v - b[m] for m, v in a.items() if m in b}


def unusual(series):
    """Each month less the average of the last five years up to and including it. Toys and televisions get cheaper every year:
    only a change beyond the usual counts as discounting."""
    out = {}
    for m, v in series.items():
        past = [series[k] for k in range(m - MEMORY + 1, m + 1) if k in series]
        if len(past) >= LEAST_MEMORY:
            out[m] = v - sum(past) / len(past)
    return out


def change(series, months):
    return {m: v - series[m - months] for m, v in series.items() if m - months in series}


def span_mean(series, first, last):
    """Mean over the months first..last; None unless all are there (one gap is allowed)."""
    known = [series[m] for m in range(first, last + 1) if m in series]
    return sum(known) / len(known) if len(known) >= last - first else None
