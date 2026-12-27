#include "org/limitless/riskeron/BlackScholes.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace org::limitless::riskeron {

namespace {

struct Terms
{
    double sign;           // 1 for a call, -1 for a put
    double time;           // years left, never negative
    double spotDiscount;   // exp(-dividendYield * time)
    double strikeDiscount; // exp(-rate * time)
    double deviation;      // volatility * sqrt(time)
    double d1;
    double d2;
};

Terms termsOf(const Instrument& instrument, const UnderlyingMarket& market)
{
    Terms terms{};
    terms.sign = instrument.type == InstrumentType::Call ? 1.0 : -1.0;
    terms.time = std::max(instrument.expiryYears, 0.0);
    terms.spotDiscount = std::exp(-market.dividendYield * terms.time);
    terms.strikeDiscount = std::exp(-market.rate * terms.time);
    terms.deviation = market.volatility * std::sqrt(terms.time);
    if (terms.deviation > 0.0)
    {
        const double drift = (market.rate - market.dividendYield) * terms.time;
        terms.d1 = (std::log(market.spot / instrument.strike) + drift) / terms.deviation + 0.5 * terms.deviation;
        terms.d2 = terms.d1 - terms.deviation;
    }
    return terms;
}

double optionValue(const Instrument& instrument, const UnderlyingMarket& market, const Terms& terms)
{
    const double spot = market.spot * terms.spotDiscount;
    const double strike = instrument.strike * terms.strikeDiscount;
    if (terms.deviation <= 0.0)
    {
        return std::max(terms.sign * (spot - strike), 0.0);
    }
    return terms.sign * (spot * normalCdf(terms.sign * terms.d1) - strike * normalCdf(terms.sign * terms.d2));
}

} // namespace

double normalCdf(const double x)
{
    return 0.5 * std::erfc(-x / std::numbers::sqrt2);
}

double price(const Instrument& instrument, const UnderlyingMarket& market)
{
    if (instrument.type == InstrumentType::Underlying)
    {
        return market.spot;
    }
    if (instrument.type == InstrumentType::Future)
    {
        return 0.0;
    }
    return optionValue(instrument, market, termsOf(instrument, market));
}

Valuation valuate(const Instrument& instrument, const UnderlyingMarket& market)
{
    if (instrument.type == InstrumentType::Underlying)
    {
        return { .value = market.spot, .delta = 1.0 };
    }
    if (instrument.type == InstrumentType::Future)
    {
        return { .value = 0.0, .delta = instrument.expiryYears > 0.0 ? instrument.price / market.spot : 0.0 };
    }
    const Terms terms = termsOf(instrument, market);
    Valuation result{ .value = optionValue(instrument, market, terms) };
    if (terms.deviation <= 0.0)
    {
        result.delta = result.value > 0.0 ? terms.sign * terms.spotDiscount : 0.0;
        return result;
    }
    const double density = std::exp(-0.5 * terms.d1 * terms.d1) / std::sqrt(2.0 * std::numbers::pi);
    const double rootTime = std::sqrt(terms.time);
    const double spot = market.spot * terms.spotDiscount;
    const double strike = instrument.strike * terms.strikeDiscount;
    const double spotSide = terms.sign * normalCdf(terms.sign * terms.d1);
    const double strikeSide = terms.sign * normalCdf(terms.sign * terms.d2);
    result.delta = terms.spotDiscount * spotSide;
    result.gamma = terms.spotDiscount * density / (market.spot * terms.deviation);
    result.vega = spot * density * rootTime;
    result.theta = -0.5 * spot * density * market.volatility / rootTime + market.dividendYield * spot * spotSide -
                   market.rate * strike * strikeSide;
    return result;
}

} // namespace org::limitless::riskeron
