#!/usr/bin/env python3
"""Writes src/test/resources/quantlib.csv, what QuantLibTest compares with. Needs the QuantLib package:

    python3 -m venv .venv && .venv/bin/pip install QuantLib==1.44.1
    .venv/bin/python tools/quantlib_reference.py > src/test/resources/quantlib.csv
"""
import itertools
import math

import QuantLib as ql

print(f"# QuantLib {ql.__version__}, BlackCalculator")
print("# type,spot,strike,years,volatility,rate,dividendYield,value,delta,gamma,vega,theta")
for name, strike, years, volatility, (rate, dividend) in itertools.product(
    ("call", "put"), (50.0, 90.0, 100.0, 110.0, 200.0), (1 / 365, 0.25, 2.0), (0.1, 0.35, 0.9),
    ((0.0, 0.0), (0.05, 0.02), (-0.01, 0.03))
):
    spot = 100.0
    payoff = ql.PlainVanillaPayoff(ql.Option.Call if name == "call" else ql.Option.Put, strike)
    forward = spot * math.exp((rate - dividend) * years)
    calculator = ql.BlackCalculator(payoff, forward, volatility * math.sqrt(years), math.exp(-rate * years))
    values = (spot, strike, years, volatility, rate, dividend, calculator.value(), calculator.delta(spot),
              calculator.gamma(spot), calculator.vega(years), calculator.theta(spot, years))
    print(name + "," + ",".join(f"{value:.17g}" for value in values))
