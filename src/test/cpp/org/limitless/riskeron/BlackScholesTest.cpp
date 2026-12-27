#include "org/limitless/riskeron/BlackScholes.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace org::limitless::riskeron {
namespace {

Instrument option(const InstrumentType type, const double strike, const double years)
{
    return { .type = type, .strike = strike, .expiryYears = years };
}

// The discounted mean payoff, integrated over the distribution of the spot at expiry: no use of the closed form.
double integrated(const Instrument& instrument, const UnderlyingMarket& market)
{
    const double time = instrument.expiryYears;
    const double deviation = market.volatility * std::sqrt(time);
    const double mean = (market.rate - market.dividendYield) * time - 0.5 * deviation * deviation;
    const double sign = instrument.type == InstrumentType::Call ? 1.0 : -1.0;
    // From the kink outwards, so that the integrand is smooth and Simpson's rule converges fast.
    const double kink = (std::log(instrument.strike / market.spot) - mean) / deviation;
    const double end = sign > 0 ? std::max(kink, 0.0) + 14.0 : std::min(kink, 0.0) - 14.0;
    constexpr int STEPS = 20'000;
    const double step = (end - kink) / STEPS;
    double sum = 0.0;
    for (int i = 0; i <= STEPS; ++i)
    {
        const double z = kink + i * step;
        const double payoff = sign * (market.spot * std::exp(mean + deviation * z) - instrument.strike);
        const double weight = i == 0 || i == STEPS ? 1.0 : (i % 2 == 1 ? 4.0 : 2.0);
        sum += weight * payoff * std::exp(-0.5 * z * z);
    }
    return std::exp(-market.rate * time) * sum * std::abs(step) / 3.0 / std::sqrt(2.0 * std::numbers::pi);
}

TEST(BlackScholes, MatchesNumericalIntegration)
{
    for (const auto type : { InstrumentType::Call, InstrumentType::Put })
    {
        for (const double strike : { 60.0, 95.0, 100.0, 130.0 })
        {
            for (const double years : { 0.02, 0.5, 3.0 })
            {
                for (const double volatility : { 0.1, 0.45 })
                {
                    const UnderlyingMarket market{ 100.0, volatility, 0.04, 0.015 };
                    const auto instrument = option(type, strike, years);
                    EXPECT_NEAR(price(instrument, market), integrated(instrument, market), 1e-9)
                        << strike << " " << years << " " << volatility;
                }
            }
        }
    }
}

TEST(BlackScholes, KeepsPutCallParity)
{
    const UnderlyingMarket market{ 50.0, 0.3, 0.05, 0.02 };
    for (const double strike : { 20.0, 50.0, 90.0 })
    {
        const double call = price(option(InstrumentType::Call, strike, 0.75), market);
        const double put = price(option(InstrumentType::Put, strike, 0.75), market);
        EXPECT_NEAR(call - put, 50.0 * std::exp(-0.02 * 0.75) - strike * std::exp(-0.05 * 0.75), 1e-12);
    }
}

TEST(BlackScholes, GreeksMatchFiniteDifferences)
{
    const UnderlyingMarket base{ 100.0, 0.25, 0.03, 0.01 };
    for (const auto type : { InstrumentType::Call, InstrumentType::Put })
    {
        for (const double strike : { 80.0, 100.0, 125.0 })
        {
            const auto instrument = option(type, strike, 0.5);
            const auto at = [&](const double spot, const double volatility, const double years) {
                return price(option(type, strike, years), { spot, volatility, base.rate, base.dividendYield });
            };
            const auto greeks = valuate(instrument, base);
            const double middle = at(100.0, 0.25, 0.5);
            EXPECT_DOUBLE_EQ(greeks.value, middle);
            EXPECT_NEAR(greeks.delta, (at(100.01, 0.25, 0.5) - at(99.99, 0.25, 0.5)) / 0.02, 1e-7);
            EXPECT_NEAR(greeks.gamma, (at(100.01, 0.25, 0.5) - 2 * middle + at(99.99, 0.25, 0.5)) / 1e-4, 1e-6);
            EXPECT_NEAR(greeks.vega, (at(100.0, 0.2501, 0.5) - at(100.0, 0.2499, 0.5)) / 2e-4, 1e-4);
            // Time passing shortens what is left, hence the sign.
            EXPECT_NEAR(greeks.theta, -(at(100.0, 0.25, 0.5001) - at(100.0, 0.25, 0.4999)) / 2e-4, 1e-4);
        }
    }
}

TEST(BlackScholes, WithoutTimeOrVolatilityIsIntrinsic)
{
    EXPECT_DOUBLE_EQ(price(option(InstrumentType::Call, 90.0, 0.0), { 100.0, 0.2, 0.05, 0.0 }), 10.0);
    EXPECT_DOUBLE_EQ(price(option(InstrumentType::Put, 90.0, -1.0), { 100.0, 0.2, 0.05, 0.0 }), 0.0);
    EXPECT_DOUBLE_EQ(price(option(InstrumentType::Put, 110.0, 1.0), { 100.0, 0.0, 0.0, 0.0 }), 10.0);
    const auto expired = valuate(option(InstrumentType::Put, 110.0, 0.0), { 100.0, 0.2, 0.05, 0.0 });
    EXPECT_DOUBLE_EQ(expired.delta, -1.0);
    EXPECT_DOUBLE_EQ(expired.gamma, 0.0);
    EXPECT_DOUBLE_EQ(expired.theta, 0.0);
}

TEST(BlackScholes, UnderlyingIsWorthItsSpot)
{
    const auto stock = valuate({ .type = InstrumentType::Underlying }, { 42.0, 0.2, 0.05, 0.0 });
    EXPECT_DOUBLE_EQ(stock.value, 42.0);
    EXPECT_DOUBLE_EQ(stock.delta, 1.0);
    EXPECT_DOUBLE_EQ(stock.gamma, 0.0);
}

TEST(BlackScholes, AFutureIsWorthNothingAndMovesWithTheUnderlying)
{
    const UnderlyingMarket market{ 100.0, 0.2, 0.05, 0.0 };
    const Instrument future{ .type = InstrumentType::Future, .expiryYears = 0.25, .price = 101.5 };
    EXPECT_EQ(price(future, market), 0.0);
    const auto value = valuate(future, market);
    EXPECT_EQ(value.value, 0.0);
    EXPECT_DOUBLE_EQ(value.delta * market.spot, 101.5);
    EXPECT_EQ(value.gamma, 0.0);
    EXPECT_EQ(value.vega, 0.0);
    EXPECT_EQ(value.theta, 0.0);
    auto expired = future;
    expired.expiryYears = 0.0;
    EXPECT_EQ(valuate(expired, market).delta, 0.0);
}

} // namespace
} // namespace org::limitless::riskeron
