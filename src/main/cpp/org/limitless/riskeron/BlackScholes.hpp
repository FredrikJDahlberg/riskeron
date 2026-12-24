#pragma once

#include "org/limitless/riskeron/Model.hpp"

namespace org::limitless::riskeron {

/** The value of one unit (before the multiplier) and its sensitivities, all in the market's currency. */
struct Valuation
{
    double value = 0.0;
    double delta = 0.0; // per 1.0 of spot
    double gamma = 0.0; // change of delta per 1.0 of spot
    double vega = 0.0;  // per 1.0 of volatility, i.e. 100 volatility points
    double theta = 0.0; // per year of calendar time passing
};

/** The cumulative standard normal distribution, in double precision. */
double normalCdf(double x);

/** The Black-Scholes-Merton value of one unit. Without time or volatility it is the discounted intrinsic value. */
double price(const Instrument& instrument, const UnderlyingMarket& market);

/** The value and Greeks of one unit. Without time or volatility, gamma, vega and theta are 0. */
Valuation valuate(const Instrument& instrument, const UnderlyingMarket& market);

} // namespace org::limitless::riskeron
