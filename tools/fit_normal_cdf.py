#!/usr/bin/env python3
"""Fits the coefficients of normalTail() in kernel/Math.hpp. Needs only the standard library.

For x >= 0 the upper tail of the normal distribution is written as
    Q(x) = exp(-x * x / 2) * t * p(t),  t = 1 / (1 + c * x)
where p is a polynomial. p is interpolated at Chebyshev nodes over 0 <= x <= X_MAX, in exact
rational arithmetic, and the relative error is measured on a fine grid.
"""
import math
from fractions import Fraction

X_MAX = 13.0


def target(t, c):
    x = (1.0 / t - 1.0) / c
    return 0.5 * math.erfc(x / math.sqrt(2.0)) * math.exp(0.5 * x * x) / t


def fit(c, degree):
    low, high = 1.0 / (1.0 + c * X_MAX), 1.0
    count = degree + 1
    nodes = [0.5 * (low + high) + 0.5 * (high - low) * math.cos(math.pi * (i + 0.5) / count) for i in range(count)]
    xs = [Fraction(n) for n in nodes]
    table = [Fraction(target(n, c)) for n in nodes]
    for level in range(1, count):
        for i in range(count - 1, level - 1, -1):
            table[i] = (table[i] - table[i - 1]) / (xs[i] - xs[i - level])
    coefficients = [Fraction(0)]
    for i in range(count - 1, -1, -1):
        shifted = [Fraction(0)] + coefficients
        for k, value in enumerate(coefficients):
            shifted[k] -= value * xs[i]
        shifted[0] += table[i]
        coefficients = shifted
    while len(coefficients) > count:
        coefficients.pop()
    return [float(v) for v in coefficients]


def error(coefficients, c, steps=4000):
    worst = 0.0
    for i in range(steps + 1):
        t = 1.0 / (1.0 + c * X_MAX * i / steps)
        value = 0.0
        for coefficient in reversed(coefficients):
            value = value * t + coefficient
        worst = max(worst, abs(value / target(t, c) - 1.0))
    return worst


if __name__ == "__main__":
    for degree in (7, 8, 9):
        best = min((error(fit(c / 100, degree), c / 100, 400), c / 100) for c in range(15, 60))
        c = best[1]
        coefficients = fit(c, degree)
        print(f"degree {degree}  c {c}  relative error {error(coefficients, c):.2e}  "
              f"largest coefficient {max(map(abs, coefficients)):.2f}")
        for k, value in enumerate(coefficients):
            print(f"    c{k} = {value:.10e}")
