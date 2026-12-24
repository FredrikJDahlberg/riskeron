#include "org/limitless/riskeron/EquityExposure.hpp"

#include <gtest/gtest.h>

#include <limits>
#include <stdexcept>

#include "org/limitless/riskeron/BlackScholes.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/SyntheticPortfolio.hpp"

namespace org::limitless::riskeron {
namespace {

// Three stocks at 100, 50 and 20; the first two in sector 0. The factors are the market and one only the third has.
const Market MARKET{ { 100.0, 0.3, 0.0, 0.0 }, { 50.0, 0.2, 0.0, 0.0 }, { 20.0, 0.4, 0.0, 0.0 } };
const std::vector<Instrument> STOCKS{ { InstrumentType::Underlying, 0 },
                                      { InstrumentType::Underlying, 1 },
                                      { InstrumentType::Underlying, 2 } };
const EquityClassification CLASSES{ 2, { 0, 0, 1 }, 2, { 1.5, 0.0, 0.5, 0.0, 1.0, 2.0 } };

TEST(EquityExposure, SumsStocks)
{
    const Portfolio portfolio{ 1, STOCKS, { { 0, 0, 60 }, { 0, 1, -40 }, { 0, 2, 100 } } }; // 6,000, -2,000, 2,000
    const auto risk = equityExposures(portfolio, MARKET, CLASSES).accounts[0];
    EXPECT_DOUBLE_EQ(risk.longValue, 8'000.0);
    EXPECT_DOUBLE_EQ(risk.shortValue, -2'000.0);
    EXPECT_DOUBLE_EQ(risk.net, 6'000.0);
    EXPECT_DOUBLE_EQ(risk.gross, 10'000.0);
    ASSERT_EQ(risk.sectors.size(), 2u);
    EXPECT_DOUBLE_EQ(risk.sectors[0].net, 4'000.0);
    EXPECT_DOUBLE_EQ(risk.sectors[0].gross, 8'000.0);
    EXPECT_DOUBLE_EQ(risk.sectors[1].net, 2'000.0);
    ASSERT_EQ(risk.factors.size(), 2u);
    EXPECT_DOUBLE_EQ(risk.factors[0], 9'000.0 - 1'000.0 + 2'000.0);
    EXPECT_DOUBLE_EQ(risk.factors[1], 4'000.0);
    EXPECT_EQ(risk.largestUnderlying, 0u);
    EXPECT_DOUBLE_EQ(risk.largestShare, 0.6);
    EXPECT_DOUBLE_EQ(risk.herfindahl, 0.36 + 0.04 + 0.04);
}

TEST(EquityExposure, NetsAnOptionWithItsStock)
{
    auto instruments = STOCKS;
    instruments.push_back({ InstrumentType::Call, 0, 100.0, 0.5, 100.0 });
    const Portfolio portfolio{ 1, instruments, { { 0, 0, 100 }, { 0, 3, -1 } } };
    const auto risk = equityExposures(portfolio, MARKET, CLASSES).accounts[0];
    const double expected = 10'000.0 * (1.0 - valuate(instruments[3], MARKET[0]).delta);
    EXPECT_NEAR(risk.gross, expected, 1e-9);
    EXPECT_NEAR(risk.net, expected, 1e-9);
}

TEST(EquityExposure, BookNetsAccounts)
{
    const Portfolio portfolio{ 2, STOCKS, { { 0, 0, 10 }, { 1, 0, -10 }, { 1, 1, 4 } } };
    const auto report = equityExposures(portfolio, MARKET, CLASSES);
    EXPECT_DOUBLE_EQ(report.accounts[0].gross, 1'000.0);
    EXPECT_DOUBLE_EQ(report.accounts[1].gross, 1'200.0);
    EXPECT_DOUBLE_EQ(report.book.gross, 200.0);
    EXPECT_EQ(report.book.largestUnderlying, 1u);
    EXPECT_DOUBLE_EQ(report.book.herfindahl, 1.0);
}

// The same quantity from two pieces of code: net is what RiskEngine calls delta.
TEST(EquityExposure, NetIsTheDeltaOfTheEngine)
{
    const auto inputs = syntheticInputs({}, 5);
    const EquityClassification classes{ 1, std::vector<std::uint32_t>(inputs.market.size(), 0), 0, {} };
    const auto report = equityExposures(inputs.portfolio, inputs.market, classes);
    const auto expected = exposures(inputs.portfolio, inputs.market);
    for (std::size_t account = 0; account < expected.size(); ++account)
    {
        EXPECT_NEAR(report.accounts[account].net, expected[account].delta, 1e-9 * report.accounts[account].gross);
    }
}

TEST(EquityExposure, IsZeroWithoutPositions)
{
    const auto risk = equityExposures({ 1, STOCKS, {} }, MARKET, CLASSES).accounts[0];
    EXPECT_EQ(risk.gross, 0.0);
    EXPECT_EQ(risk.largestShare, 0.0);
    EXPECT_EQ(risk.herfindahl, 0.0);
}

TEST(EquityExposure, RejectsBadClassifications)
{
    const auto run = [](const EquityClassification& classes) {
        static_cast<void>(equityExposures({ 1, STOCKS, {} }, MARKET, classes));
    };
    EXPECT_THROW(run({ 2, { 0, 0 }, 0, {} }), std::invalid_argument);
    EXPECT_THROW(run({ 2, { 0, 0, 2 }, 0, {} }), std::invalid_argument);
    EXPECT_THROW(run({ 2, { 0, 0, 1 }, 1, { 1.0, 1.0 } }), std::invalid_argument);
    EXPECT_THROW(run({ 2, { 0, 0, 1 }, 1, { 1.0, 1.0, std::numeric_limits<double>::infinity() } }),
                 std::invalid_argument);
}

} // namespace
} // namespace org::limitless::riskeron
