"""Eight yearly returns of well-known companies made from prices found on the web, chosen before ours were computed.

Prices around the end of June, adjusted for splits and (except Tesla, Netflix, which paid none) dividends. Sources: docs/QUALITY.md.
"""
WELL_KNOWN = (("Newmont", 1164727, 2012, 35.37, 22.64), ("Caterpillar", 18230, 2015, 64.77, 60.40), ("Boeing", 12927, 2019, 357.53, 183.30),
              ("Tesla", 1318605, 2020, 71.99, 226.57), ("Netflix", 1065280, 2021, 528.21, 174.87), ("Exxon Mobil", 34088, 2021, 52.47, 74.86),
              ("Pfizer", 78003, 2022, 41.96, 30.44), ("Eli Lilly", 59478, 2023, 459.09, 892.91))


def compare(panel):
    """[(name, formation year, our return, return from the web's prices)]"""
    return [(name, year, panel.outcome(cik, year), after / before - 1) for name, cik, year, before, after in WELL_KNOWN]
