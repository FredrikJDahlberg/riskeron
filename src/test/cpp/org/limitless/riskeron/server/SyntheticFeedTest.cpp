#include <map>

#include <gtest/gtest.h>

#include "org/limitless/riskeron/server/Codec.hpp"
#include "org/limitless/riskeron/server/SyntheticFeed.hpp"

namespace org::limitless::riskeron::server {
namespace {

// risk_feed counts them on the log to know where to go on.
TEST(SyntheticFeed, KnowsEveryMessageOfItsOwn)
{
    const SyntheticFeed feed({ .underlyings = 3,
                               .instruments = 20,
                               .accounts = 4,
                               .positionsPerAccount = 6,
                               .scenarios = 500,
                               .futures = 3 },
                             3, 1'000);
    std::map<std::uint16_t, int> kinds;
    for (std::uint64_t i = 0; i < feed.setupCount() + 300; ++i)
    {
        ++kinds[Decoder(feed.message(i, 0)).templateId()];
    }
    EXPECT_EQ(kinds.size(), 8u);
    for (const auto& [kind, count] : kinds)
    {
        EXPECT_TRUE(SyntheticFeed::isOfFeed(kind)) << kind;
    }
    EXPECT_EQ(kinds[sbe::MarketStateChange::sbeTemplateId()], 2 + 3);
    EXPECT_FALSE(SyntheticFeed::isOfFeed(Decoder(feed.tradeCheck(0, 1)).templateId()));
    EXPECT_FALSE(SyntheticFeed::isOfFeed(sbe::OrderClosed::sbeTemplateId()));
    EXPECT_FALSE(SyntheticFeed::isOfFeed(sbe::RiskQuery::sbeTemplateId()));
}

} // namespace
} // namespace org::limitless::riskeron::server
