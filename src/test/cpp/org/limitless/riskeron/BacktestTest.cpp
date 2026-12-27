#include "org/limitless/riskeron/Backtest.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

#include "org/limitless/riskeron/BlackScholes.hpp"
#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"

namespace org::limitless::riskeron {
namespace {

// Days that lose 1, against a value at risk of 0.5 for the first of them and of 2 for the rest.
std::vector<BacktestDay> daysWith(const std::size_t breaches, const std::size_t count)
{
    std::vector<BacktestDay> days(count, { 2.0, -1.0 });
    for (std::size_t day = 0; day < breaches; ++day)
    {
        days[day].valueAtRisk99 = 0.5;
    }
    return days;
}

// The figures are those of exact integer arithmetic on the binomial distribution.
TEST(Backtest, HasTheProbabilitiesOfTheBinomialDistribution)
{
    const auto few = backtest(daysWith(4, 250));
    EXPECT_EQ(few.days, 250u);
    EXPECT_EQ(few.breaches, (std::vector<std::size_t>{ 0, 1, 2, 3 }));
    EXPECT_DOUBLE_EQ(few.expectedBreaches, 2.5);
    EXPECT_NEAR(few.probabilityOfAsMany, 0.24188330223511678, 1e-12);
    EXPECT_NEAR(few.probabilityOfAsFew, 1.0 - 0.10781237309637472, 1e-12);
    EXPECT_NEAR(backtest(daysWith(10, 250)).probabilityOfAsMany, 0.0002501900687405076, 1e-14);
    EXPECT_NEAR(backtest(daysWith(17, 1'000)).probabilityOfAsMany, 0.02639103540960794, 1e-12);

    const auto none = backtest(daysWith(0, 250));
    EXPECT_NEAR(none.probabilityOfAsMany, 1.0, 1e-12);
    EXPECT_NEAR(none.probabilityOfAsFew, 1.0 - 0.9189414838378186, 1e-12);
    const auto all = backtest(daysWith(3, 3));
    EXPECT_NEAR(all.probabilityOfAsMany, 1e-6, 1e-18);
    EXPECT_NEAR(all.probabilityOfAsFew, 1.0, 1e-12);
}

TEST(Backtest, HasTheBaselZones)
{
    EXPECT_EQ(backtest(daysWith(0, 250)).zone, BacktestZone::Green);
    EXPECT_EQ(backtest(daysWith(4, 250)).zone, BacktestZone::Green);
    EXPECT_EQ(backtest(daysWith(5, 250)).zone, BacktestZone::Yellow);
    EXPECT_EQ(backtest(daysWith(9, 250)).zone, BacktestZone::Yellow);
    EXPECT_EQ(backtest(daysWith(10, 250)).zone, BacktestZone::Red);
}

TEST(Backtest, ALossOfExactlyTheFigureIsNoBreach)
{
    // The third has a negative value at risk, a profit that was not reached.
    const std::vector<BacktestDay> days{ { 1.0, -1.0 }, { 1.0, 5.0 }, { -2.0, 1.0 } };
    EXPECT_EQ(backtest(days).breaches, std::vector<std::size_t>{ 2 });
}

class Replay : public testing::Test
{
  protected:
    static constexpr double DEVIATION = 0.02;

    // A stock whose daily log returns are normal.
    static std::vector<Market> history(const std::uint32_t days)
    {
        const ScenarioSet moves({ .seed = 77, .count = days, .shocks = { { DEVIATION, 0.0 } } });
        std::vector<Market> markets{ { { 100.0, 0.3, 0.01, 0.0 } } };
        for (const double move : moves.spotLogReturn(0))
        {
            markets.push_back(markets.back());
            markets.back()[0].spot *= std::exp(move);
        }
        return markets;
    }

    static ScenarioSource simulated(const double deviation)
    {
        return [scenarios = ScenarioSet({ .seed = 5, .count = 2'000, .shocks = { { deviation, 0.0 } } })](
                   std::span<const Market>) { return scenarios; };
    }

    ReferenceBackend m_backend;
    Portfolio m_stock{ 1, { { InstrumentType::Underlying, 0 } }, { { 0, 0, 100 } } };
};

// Of 1,000 days ten should be breaches, with a standard deviation of 3.1.
TEST_F(Replay, TellsARightModelFromAWrongOne)
{
    const auto markets = history(1'000);
    const auto right = backtest(m_backend, m_stock, markets, 0, simulated(DEVIATION)).book;
    EXPECT_EQ(right.days, 1'000u);
    EXPECT_EQ(right.zone, BacktestZone::Green);
    EXPECT_GE(right.breaches.size(), 1u);
    // With half the volatility a loss beyond 1.16 deviations is a breach, which 12 % of the days have.
    const auto understated = backtest(m_backend, m_stock, markets, 0, simulated(0.5 * DEVIATION)).book;
    EXPECT_EQ(understated.zone, BacktestZone::Red);
    EXPECT_NEAR(static_cast<double>(understated.breaches.size()), 123.0, 4.0 * 10.4);
    // With twice the volatility there are next to none.
    const auto overstated = backtest(m_backend, m_stock, markets, 0, simulated(2.0 * DEVIATION)).book;
    EXPECT_LT(overstated.probabilityOfAsFew, 0.001);
}

TEST_F(Replay, ShowsTheSourceOnlyThePast)
{
    const auto markets = history(10);
    std::vector<std::size_t> seen;
    const auto report = backtest(m_backend, m_stock, markets, 4, [&](const std::span<const Market> past) {
        seen.push_back(past.size());
        EXPECT_EQ(past.back()[0].spot, markets[past.size() - 1][0].spot);
        return pastMoves(past);
    });
    EXPECT_EQ(seen, (std::vector<std::size_t>{ 5, 6, 7, 8, 9, 10 }));
    EXPECT_EQ(report.book.days, 6u);
}

// Scenarios without a move make the value at risk 0, so that every day with a loss is a breach.
TEST_F(Replay, RevaluesEveryAccountAndTheBook)
{
    const std::vector<Market> markets{ { { 100.0, 0.2, 0.0, 0.0 } },
                                       { { 100.0, 0.4, 0.0, 0.0 } },   // only volatility rises
                                       { { 90.0, 0.4, 0.0, 0.0 } },    // only spot falls
                                       { { 120.0, 0.4, 0.0, 0.0 } } }; // only spot rises
    const Instrument call{ InstrumentType::Call, 0, 100.0, 0.5, 1.0 };
    const Portfolio portfolio{ 3,
                               { { InstrumentType::Underlying, 0 }, call },
                               { { 0, 0, 10 }, { 1, 1, -10 }, { 2, 0, -4 } } };
    const auto report = backtest(m_backend, portfolio, markets, 0, [](std::span<const Market>) {
        return ScenarioSet::fromReturns(0, 1, std::vector{ 0.0 });
    });
    ASSERT_EQ(report.accounts.size(), 3u);
    EXPECT_EQ(report.accounts[0].breaches, std::vector<std::size_t>{ 1 });
    EXPECT_EQ(report.accounts[1].breaches, (std::vector<std::size_t>{ 0, 2 }));
    EXPECT_EQ(report.accounts[2].breaches, std::vector<std::size_t>{ 2 });
    // On day 1 the book is long 6 shares, which lose 60, and short 10 calls, which gain less than that.
    ASSERT_LT(10.0 * (price(call, markets[1][0]) - price(call, markets[2][0])), 60.0);
    EXPECT_EQ(report.book.breaches, (std::vector<std::size_t>{ 0, 1, 2 }));
}

TEST_F(Replay, PastMovesAreThoseBetweenTheDays)
{
    const std::vector<Market> markets{ { { 100.0, 0.2, 0.0, 0.0 }, { 50.0, 0.0, 0.0, 0.0 } },
                                       { { 110.0, 0.3, 0.0, 0.0 }, { 40.0, 0.0, 0.0, 0.0 } },
                                       { { 99.0, 0.3, 0.0, 0.0 }, { 40.0, 0.0, 0.0, 0.0 } } };
    const auto moves = pastMoves(markets);
    ASSERT_EQ(moves.count(), 2u);
    ASSERT_EQ(moves.underlyingCount(), 2u);
    EXPECT_NEAR(moves.spotLogReturn(0)[0], std::log(1.1), 1e-15);
    EXPECT_NEAR(moves.spotLogReturn(0)[1], std::log(0.9), 1e-15);
    EXPECT_NEAR(moves.spotLogReturn(1)[0], std::log(0.8), 1e-15);
    EXPECT_DOUBLE_EQ(moves.volatilityFactor(0)[0], 1.5);
    EXPECT_EQ(moves.volatilityFactor(0)[1], 1.0);
    EXPECT_EQ(moves.volatilityFactor(1)[0], 1.0);
}

TEST_F(Replay, RejectsBadInputs)
{
    constexpr double NOT_A_NUMBER = std::numeric_limits<double>::quiet_NaN();
    EXPECT_THROW(static_cast<void>(backtest({})), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(backtest(std::vector<BacktestDay>{ { 1.0, NOT_A_NUMBER } })), std::invalid_argument);
    const auto run = [&](const std::vector<Market>& markets, const std::size_t firstDay) {
        static_cast<void>(backtest(m_backend, m_stock, markets, firstDay, simulated(DEVIATION)));
    };
    auto markets = history(3);
    EXPECT_NO_THROW(run(markets, 2));
    EXPECT_THROW(run(markets, 3), std::invalid_argument);
    EXPECT_THROW(run({}, 0), std::invalid_argument);
    EXPECT_THROW(run({ markets[0] }, 0), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(pastMoves(std::span(markets).first(1))), std::invalid_argument);
    markets.back()[0].spot = 0.0; // the last day has no value at risk, but a profit
    EXPECT_THROW(run(markets, 0), std::invalid_argument);
    markets.back() = {};
    EXPECT_THROW(run(markets, 0), std::invalid_argument);
    EXPECT_THROW(static_cast<void>(pastMoves(markets)), std::invalid_argument);
}

// Its profit does not show in its value, so without this a backtest would see none.
TEST(Backtest, RefusesFutures)
{
    const Portfolio portfolio{ 1,
                               { { .type = InstrumentType::Future, .expiryYears = 1.0, .price = 100.0 } },
                               { { 0, 0, 1 } } };
    const std::vector<Market> history(3, Market{ { 100.0, 0.2, 0.0, 0.0 } });
    ReferenceBackend backend;
    EXPECT_THROW(static_cast<void>(backtest(backend, portfolio, history, 1, pastMoves)), std::invalid_argument);
}

} // namespace
} // namespace org::limitless::riskeron
