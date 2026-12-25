#include "org/limitless/riskeron/Scenarios.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>

#include "org/limitless/riskeron/Random.hpp"

namespace org::limitless::riskeron {
namespace {

using Block = std::array<std::uint32_t, 4>;

// The known answers published with the authors' Random123 library.
TEST(Random, PhiloxMatchesKnownAnswers)
{
    EXPECT_EQ(philox({ 0, 0, 0, 0 }, { 0, 0 }), (Block{ 0x6627e8d5, 0xe169c58d, 0xbc57ac4c, 0x9b00dbd8 }));
    EXPECT_EQ(philox({ 0x243f6a88, 0x85a308d3, 0x13198a2e, 0x03707344 }, { 0xa4093822, 0x299f31d0 }),
              (Block{ 0xd16cfe09, 0x94fdcceb, 0x5001e420, 0x24126ea1 }));
}

double mean(const std::span<const double> values)
{
    double sum = 0.0;
    for (const double value : values)
    {
        sum += value;
    }
    return sum / static_cast<double>(values.size());
}

double covariance(const std::span<const double> a, const std::span<const double> b)
{
    const double meanA = mean(a);
    const double meanB = mean(b);
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        sum += (a[i] - meanA) * (b[i] - meanB);
    }
    return sum / static_cast<double>(a.size());
}

TEST(Scenarios, HaveTheRequestedMoments)
{
    const ScenarioSet set({ .seed = 7,
                            .count = 200'000,
                            .shocks = { { 0.02, 0.05 }, { 0.01, 0.04 } },
                            // spot 0, spot 1, volatility 0, volatility 1
                            .correlation = { 1.0, 0.6, -0.5, -0.2, //
                                             0.6, 1.0, -0.3, -0.4, //
                                             -0.5, -0.3, 1.0, 0.5, //
                                             -0.2, -0.4, 0.5, 1.0 } });
    std::vector<double> logVolatility;
    for (const double factor : set.volatilityFactor(1))
    {
        logVolatility.push_back(std::log(factor));
    }
    const auto spot0 = set.spotLogReturn(0);
    const auto spot1 = set.spotLogReturn(1);
    EXPECT_NEAR(mean(spot0), 0.0, 2e-4);
    EXPECT_NEAR(std::sqrt(covariance(spot0, spot0)), 0.02, 2e-4);
    EXPECT_NEAR(std::sqrt(covariance(logVolatility, logVolatility)), 0.04, 4e-4);
    EXPECT_NEAR(covariance(spot0, spot1) / (0.02 * 0.01), 0.6, 0.015);
    EXPECT_NEAR(covariance(spot0, logVolatility) / (0.02 * 0.04), -0.2, 0.015);
    EXPECT_NEAR(covariance(spot1, logVolatility) / (0.01 * 0.04), -0.4, 0.015);
}

TEST(Scenarios, DependOnlyOnTheDefinition)
{
    const ScenarioDefinition definition{ .seed = 1, .count = 100, .shocks = { { 0.02, 0.05 } } };
    const ScenarioSet first(definition);
    const ScenarioSet same(definition);
    auto longer = definition;
    longer.count = 200;
    const ScenarioSet extended(longer);
    auto reseeded = definition;
    reseeded.seed = 2;
    const ScenarioSet other(reseeded);
    for (std::size_t i = 0; i < 100; ++i)
    {
        EXPECT_EQ(first.spotLogReturn(0)[i], same.spotLogReturn(0)[i]);
        EXPECT_EQ(first.spotLogReturn(0)[i], extended.spotLogReturn(0)[i]);
        EXPECT_NE(first.spotLogReturn(0)[i], other.spotLogReturn(0)[i]);
    }
}

TEST(Scenarios, RejectBadDefinitions)
{
    const std::vector<ShockVolatility> one{ { 0.02, 0.05 } };
    EXPECT_THROW(ScenarioSet({ .count = 0, .shocks = one }), std::invalid_argument);
    EXPECT_THROW(ScenarioSet({ .count = 1, .shocks = { { -0.1, 0.0 } } }), std::invalid_argument);
    EXPECT_THROW(ScenarioSet({ .count = 1, .shocks = one, .correlation = { 1.0 } }), std::invalid_argument);
    EXPECT_THROW(ScenarioSet({ .count = 1, .shocks = one, .correlation = { 1.0, 0.5, 0.4, 1.0 } }),
                 std::invalid_argument);
    EXPECT_THROW(ScenarioSet({ .count = 1, .shocks = one, .correlation = { 1.0, 1.0, 1.0, 1.0 } }),
                 std::invalid_argument);
}

TEST(Scenarios, TakeGivenReturns)
{
    const auto scenarios = ScenarioSet::fromReturns(7, 2, std::vector{ 0.1, -0.1, 0.0, 0.5 });
    EXPECT_EQ(scenarios.id(), 7u);
    EXPECT_EQ(scenarios.count(), 2u);
    EXPECT_EQ(scenarios.underlyingCount(), 2u);
    EXPECT_DOUBLE_EQ(scenarios.spotLogReturn(0)[1], std::log(0.9));
    EXPECT_DOUBLE_EQ(scenarios.spotLogReturn(1)[1], std::log(1.5));
    EXPECT_EQ(scenarios.volatilityFactor(1)[1], 1.0);
    const auto shocked = ScenarioSet::fromReturns(7, 1, std::vector{ 0.1, 0.2 }, std::vector{ 1.5, 2.0 });
    EXPECT_EQ(shocked.volatilityFactor(0)[1], 2.0);
}

TEST(Scenarios, SelectKeepsTheShocks)
{
    const ScenarioSet all({ .id = 3, .seed = 4, .count = 50, .shocks = { { 0.02, 0.05 }, { 0.03, 0.1 } } });
    const std::vector<std::size_t> chosen{ 49, 7, 7 };
    const auto some = all.select(chosen);
    EXPECT_EQ(some.id(), 0u);
    ASSERT_EQ(some.count(), 3u);
    ASSERT_EQ(some.underlyingCount(), 2u);
    for (std::size_t underlying = 0; underlying < 2; ++underlying)
    {
        for (std::size_t i = 0; i < chosen.size(); ++i)
        {
            EXPECT_EQ(some.spotLogReturn(underlying)[i], all.spotLogReturn(underlying)[chosen[i]]);
            EXPECT_EQ(some.volatilityFactor(underlying)[i], all.volatilityFactor(underlying)[chosen[i]]);
        }
    }
    EXPECT_THROW(static_cast<void>(all.select({})), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(all.select(std::vector<std::size_t>{ 50 })), std::invalid_argument);
}

TEST(Scenarios, RejectBadReturns)
{
    const auto make = [](const std::size_t underlyings, const std::vector<double>& returns,
                         const std::vector<double>& factors) {
        static_cast<void>(ScenarioSet::fromReturns(1, underlyings, returns, factors));
    };
    EXPECT_THROW(make(0, { 0.1 }, {}), std::invalid_argument);
    EXPECT_THROW(make(1, {}, {}), std::invalid_argument);
    EXPECT_THROW(make(2, { 0.1, 0.1, 0.1 }, {}), std::invalid_argument);
    EXPECT_THROW(make(1, { -1.0 }, {}), std::invalid_argument);
    EXPECT_THROW(make(1, { 0.1 }, { 1.0, 1.0 }), std::invalid_argument);
    EXPECT_THROW(make(1, { 0.1 }, { -0.5 }), std::invalid_argument);
}

} // namespace
} // namespace org::limitless::riskeron
