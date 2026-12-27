#include <limits>

#include <gtest/gtest.h>

#include "org/limitless/riskeron/server/Accounts.hpp"

namespace org::limitless::riskeron::server {
namespace {

using Verdict = Decision::Verdict;

// 1 above 2 above 3, and 4 on its own.
Accounts someAccounts()
{
    Accounts accounts;
    EXPECT_TRUE(accounts.define(1, { {}, { 100.0, {} } }));
    EXPECT_TRUE(accounts.define(2, { 1, {} }));
    EXPECT_TRUE(accounts.define(3, { 2, { {}, 50.0 } }));
    EXPECT_TRUE(accounts.define(4, {}));
    return accounts;
}

std::optional<Verdict> verdictOf(const Accounts& accounts, const std::uint32_t accountId, const std::int64_t held,
                                 const std::int64_t quantity)
{
    const auto decision = accounts.forbidden(accountId, held, {}, quantity);
    return decision ? std::optional(decision->verdict) : std::nullopt;
}

TEST(Accounts, SkipsDefinitionsThatCannotBe)
{
    auto accounts = someAccounts();
    const auto before = accounts.definitions();
    EXPECT_FALSE(accounts.define(5, { 9, {} })) << "the parent is not defined";
    EXPECT_FALSE(accounts.define(5, { 5, {} }));
    EXPECT_FALSE(accounts.define(1, { 1, {} }));
    EXPECT_FALSE(accounts.define(1, { 3, {} })) << "a circle";
    EXPECT_FALSE(accounts.define(1, { {}, { -1.0, {} } }));
    EXPECT_FALSE(accounts.define(1, { {}, { {}, std::numeric_limits<double>::infinity() } }));
    EXPECT_FALSE(accounts.limitBook({ -1.0, {} }));
    EXPECT_EQ(accounts.definitions(), before);
    EXPECT_FALSE(accounts.bookLimits().isLimited());
}

TEST(Accounts, KnowsWhoIsBelowWhom)
{
    auto accounts = someAccounts();
    EXPECT_EQ(accounts.membersOf(1), (std::vector<std::uint32_t>{ 1, 2, 3 }));
    EXPECT_EQ(accounts.membersOf(3), (std::vector<std::uint32_t>{ 3 }));
    EXPECT_TRUE(accounts.membersOf(9).empty());
    EXPECT_FALSE(accounts.isWithin(1, 3));

    ASSERT_TRUE(accounts.define(2, { 4, {} })); // takes 3 along
    EXPECT_EQ(accounts.membersOf(1), (std::vector<std::uint32_t>{ 1 }));
    EXPECT_EQ(accounts.membersOf(4), (std::vector<std::uint32_t>{ 2, 3, 4 }));
}

TEST(Accounts, LimitsGoFromTheAccountUpToTheBook)
{
    auto accounts = someAccounts();
    ASSERT_TRUE(accounts.limitBook({ 1'000.0, {} }));
    const auto limits = accounts.limitsOver(3);
    ASSERT_EQ(limits.size(), 3u) << "2 has none";
    EXPECT_EQ(limits[0].first, (RiskSubject{ false, 3 }));
    EXPECT_EQ(limits[1].first, (RiskSubject{ false, 1 }));
    EXPECT_EQ(limits[2].first, (RiskSubject{ true, 0 }));
    EXPECT_EQ(limits[2].second.valueAtRisk99, 1'000.0);
}

TEST(Accounts, ABlockHoldsForEverythingBelow)
{
    auto accounts = someAccounts();
    accounts.setStatus({ false, 1 }, TradingStatus::Blocked);
    const auto decision = accounts.forbidden(3, 10, {}, -10);
    ASSERT_TRUE(decision);
    EXPECT_EQ(decision->verdict, Verdict::Blocked);
    EXPECT_EQ(decision->subject, (RiskSubject{ false, 1 }));
    EXPECT_FALSE(accounts.forbidden(4, 0, {}, 1));

    accounts.setStatus({ true, 0 }, TradingStatus::Blocked);
    EXPECT_EQ(verdictOf(accounts, 4, 0, 1), Verdict::Blocked);
    EXPECT_EQ(verdictOf(accounts, 99, 0, 1), Verdict::Blocked) << "defined or not";
    accounts.setStatus({ true, 0 }, TradingStatus::Active);
    accounts.setStatus({ false, 1 }, TradingStatus::Active);
    EXPECT_FALSE(accounts.forbidden(3, 0, {}, 1));
    EXPECT_TRUE(accounts.statuses().empty());
}

TEST(Accounts, TheStrictestStatusCounts)
{
    auto accounts = someAccounts();
    accounts.setStatus({ false, 3 }, TradingStatus::ClosingOnly);
    accounts.setStatus({ true, 0 }, TradingStatus::Blocked);
    EXPECT_EQ(verdictOf(accounts, 3, 10, 1), Verdict::Blocked);
    EXPECT_EQ(verdictOf(accounts, 3, 10, -1), Verdict::Blocked);
}

TEST(Accounts, ADefinitionDoesNotLiftABlock)
{
    auto accounts = someAccounts();
    accounts.setStatus({ false, 3 }, TradingStatus::Blocked);
    accounts.setStatus({ false, 7 }, TradingStatus::Blocked); // before it is defined
    ASSERT_TRUE(accounts.define(3, { {}, { 1e9, {} } }));
    ASSERT_TRUE(accounts.define(7, {}));
    EXPECT_EQ(verdictOf(accounts, 3, 0, 1), Verdict::Blocked);
    EXPECT_EQ(verdictOf(accounts, 7, 0, 1), Verdict::Blocked);
}

TEST(Accounts, ClosingOnlyGoesTowardsZeroAndNotPastIt)
{
    auto accounts = someAccounts();
    accounts.setStatus({ false, 1 }, TradingStatus::ClosingOnly);
    constexpr auto MIN = std::numeric_limits<std::int64_t>::min();
    constexpr auto MAX = std::numeric_limits<std::int64_t>::max();
    for (const auto& [held, quantity] : { std::pair<std::int64_t, std::int64_t>{ 10, -10 },
                                          { 10, -1 },
                                          { -10, 10 },
                                          { -10, 3 },
                                          { 0, 0 },
                                          { MIN, MAX },
                                          { MAX, -MAX } })
    {
        EXPECT_FALSE(accounts.forbidden(3, held, {}, quantity)) << held << " " << quantity;
    }
    for (const auto& [held, quantity] : { std::pair<std::int64_t, std::int64_t>{ 10, -11 },
                                          { 10, 1 },
                                          { -10, 11 },
                                          { -10, -1 },
                                          { 0, 1 },
                                          { 0, -1 },
                                          { MAX, MIN },
                                          { MAX, MAX },
                                          { MIN, MIN } })
    {
        EXPECT_EQ(verdictOf(accounts, 3, held, quantity), Verdict::ClosingOnly) << held << " " << quantity;
    }
}

TEST(Accounts, ClosingOnlyCountsTheOrdersThatClose)
{
    auto accounts = someAccounts();
    accounts.setStatus({ false, 3 }, TradingStatus::ClosingOnly);
    constexpr auto MIN = std::numeric_limits<std::int64_t>::min();
    constexpr auto MAX = std::numeric_limits<std::int64_t>::max();
    EXPECT_FALSE(accounts.forbidden(3, 10, { 0, 6 }, -4));
    EXPECT_TRUE(accounts.forbidden(3, 10, { 0, 6 }, -5));
    EXPECT_TRUE(accounts.forbidden(3, 10, { 0, 10 }, -1));
    EXPECT_FALSE(accounts.forbidden(3, 10, { 100, 0 }, -10)) << "what could be bought is no reason";
    EXPECT_FALSE(accounts.forbidden(3, -10, { 6, 0 }, 4));
    EXPECT_TRUE(accounts.forbidden(3, -10, { 6, 0 }, 5));
    EXPECT_TRUE(accounts.forbidden(3, MIN, { MAX, 0 }, 2));
    EXPECT_FALSE(accounts.forbidden(3, MIN, { MAX, 0 }, 1));
    EXPECT_TRUE(accounts.forbidden(3, 1, { 0, MAX }, MIN));
}

TEST(Accounts, TheFirstLimitThatIsBrokenDecides)
{
    const std::vector<LevelImpact> levels{
        { { false, 3 }, { 100.0, {} }, { 10.0, 10.0 }, { 10.0, 10.0 }, { 20.0, 20.0 } },
        { { false, 1 }, { {}, 100.0 }, { 90.0, 95.0 }, { 90.0, 95.0 }, { 99.0, 101.0 } },
        { { true, 0 }, { 1.0, {} }, { 1.0, 1.0 }, { 1.0, 1.0 }, { 2.0, 2.0 } }
    };
    const auto decision = decisionOf(3, levels);
    EXPECT_EQ(decision.verdict, Verdict::ExpectedShortfallLimit);
    EXPECT_EQ(decision.subject, (RiskSubject{ false, 1 }));
    EXPECT_EQ(decision.breach->risk, 101.0);
    EXPECT_EQ(decisionOf(3, {}).verdict, Verdict::Accepted);
}

} // namespace
} // namespace org::limitless::riskeron::server
