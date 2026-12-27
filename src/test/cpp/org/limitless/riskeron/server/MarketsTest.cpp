#include <gtest/gtest.h>

#include "org/limitless/riskeron/server/Markets.hpp"

namespace org::limitless::riskeron::server {
namespace {

using enum MarketState;

// Instruments 10 and 11 are on market 1, 20 is on market 2.
Markets someMarkets()
{
    Markets markets;
    markets.list(10, 1);
    markets.list(11, 1);
    markets.list(20, 2);
    return markets;
}

TEST(Markets, NothingIsKnownUntilSomebodySaysSo)
{
    auto markets = someMarkets();
    EXPECT_EQ(markets.statusOf(10, 5), (MarketStatus{ Unknown, {}, {} }));
    markets.setState(1, Open, 90, 100);
    EXPECT_EQ(markets.statusOf(10, 5), (MarketStatus{ Open, 90, 100 }));
    EXPECT_EQ(markets.statusOf(20, 5), (MarketStatus{ Unknown, {}, {} })) << "another market";
    EXPECT_EQ(markets.statusOf(30, 5), (MarketStatus{ Unknown, {}, {} })) << "on no market";
    markets.list(10, 2);
    EXPECT_EQ(markets.statusOf(10, 5).state, Unknown);
    markets.list(11, {});
    EXPECT_EQ(markets.statusOf(11, 5).state, Unknown);
}

TEST(Markets, APriceShowsThatTheMarketIsHeard)
{
    auto markets = someMarkets();
    markets.hear(1, 100);
    EXPECT_EQ(markets.statusOf(10, 5), (MarketStatus{ Unknown, {}, 100 }));
    markets.setState(1, Closed, 150, 200);
    markets.hear(1, 300);
    EXPECT_EQ(markets.statusOf(10, 5), (MarketStatus{ Closed, 150, 300 }));
}

TEST(Markets, AHaltIsOfOneUnderlyingAndHoldsUntilTakenBack)
{
    auto markets = someMarkets();
    markets.setState(1, Open, 90, 100);
    markets.setState({ 1, 5 }, Halted, 190, 200);
    EXPECT_EQ(markets.statusOf(10, 5), (MarketStatus{ Halted, 190, 200 }));
    EXPECT_EQ(markets.statusOf(11, 6), (MarketStatus{ Open, 90, 200 })) << "another underlying";
    EXPECT_EQ(markets.statusOf(20, 5).state, Unknown) << "the same underlying on another market";

    markets.setState(1, Closed, 290, 300);
    EXPECT_EQ(markets.statusOf(10, 5), (MarketStatus{ Closed, 290, 300 })) << "the less open one";
    markets.setState(1, Open, 390, 400);
    EXPECT_EQ(markets.statusOf(10, 5), (MarketStatus{ Halted, 190, 400 })) << "still";
    markets.setState({ 1, 5 }, Open, 490, 500);
    EXPECT_EQ(markets.statusOf(10, 5), (MarketStatus{ Open, 390, 500 }));
    EXPECT_TRUE(markets.parts().empty());
}

} // namespace
} // namespace org::limitless::riskeron::server
