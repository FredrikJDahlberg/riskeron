#include <limits>

#include <gtest/gtest.h>

#include "org/limitless/riskeron/RiskLimits.hpp"

namespace org::limitless::riskeron {
namespace {

TEST(RiskLimits, WithoutALimitEverythingIsAllowed)
{
    EXPECT_FALSE(RiskLimits{}.isLimited());
    EXPECT_FALSE(breachOf({}, { 1.0, 1.0 }, { 1e9, 1e9 }));
}

TEST(RiskLimits, AFigureMayReachItsLimitButNotPassIt)
{
    const RiskLimits limits{ 100.0, 120.0 };
    EXPECT_FALSE(breachOf(limits, { 50.0, 60.0 }, { 100.0, 120.0 }));

    const auto valueAtRisk = breachOf(limits, { 50.0, 60.0 }, { 100.5, 130.0 });
    ASSERT_TRUE(valueAtRisk);
    EXPECT_EQ(valueAtRisk->figure, LimitBreach::Figure::ValueAtRisk99);
    EXPECT_EQ(valueAtRisk->risk, 100.5);
    EXPECT_EQ(valueAtRisk->limit, 100.0);

    const auto shortfall = breachOf(limits, { 50.0, 60.0 }, { 90.0, 121.0 });
    ASSERT_TRUE(shortfall);
    EXPECT_EQ(shortfall->figure, LimitBreach::Figure::ExpectedShortfall975);
    EXPECT_EQ(shortfall->limit, 120.0);
}

TEST(RiskLimits, OverTheLimitOnlyWhatDoesNotAddToTheRiskIsAllowed)
{
    const RiskLimits limits{ 100.0, {} };
    EXPECT_FALSE(breachOf(limits, { 200.0, 0.0 }, { 150.0, 0.0 }));
    EXPECT_FALSE(breachOf(limits, { 200.0, 0.0 }, { 200.0, 0.0 }));
    EXPECT_TRUE(breachOf(limits, { 200.0, 0.0 }, { 200.1, 0.0 }));
}

TEST(RiskLimits, OpenOrdersAreNoReasonToTradeOverTheLimit)
{
    const RiskLimits limits{ 100.0, {} };
    // Held within the limit: what the orders could do must stay within it as well.
    EXPECT_TRUE(breachOf(limits, { 90.0, 0.0 }, { 130.0, 0.0 }, { 120.0, 0.0 }));
    EXPECT_FALSE(breachOf(limits, { 90.0, 0.0 }, { 130.0, 0.0 }, { 100.0, 0.0 }));
    // Held over it: back is allowed, whatever the orders could do.
    EXPECT_FALSE(breachOf(limits, { 110.0, 0.0 }, { 130.0, 0.0 }, { 120.0, 0.0 }));
    EXPECT_TRUE(breachOf(limits, { 110.0, 0.0 }, { 130.0, 0.0 }, { 131.0, 0.0 }));
}

TEST(RiskLimits, AFigureThatIsNotANumberIsNotAllowed)
{
    constexpr double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(breachOf({ 100.0, {} }, { 1.0, 1.0 }, { NOT_A_NUMBER, 1.0 }));
}

} // namespace
} // namespace org::limitless::riskeron
