#include "org/limitless/riskeron/RiskAttribution.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <numeric>
#include <stdexcept>
#include <vector>

#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/SyntheticPortfolio.hpp"

namespace org::limitless::riskeron {
namespace {

// 80 days, so the shortfall is the mean of two: days 10 and 70, the only ones with a loss.
TEST(RiskAttribution, MatchesFiguresByHand)
{
    std::vector<double> returns(160, 0.0);
    returns[10] = -0.10; // the first stock
    returns[70] = -0.20;
    returns[80 + 10] = -0.02; // the second
    returns[80 + 70] = 0.04;
    const Market market{ { 100.0, 0.3, 0.0, 0.0 }, { 50.0, 0.3, 0.0, 0.0 } };
    // The last two are a hedge in the second stock, in two parts, and another account's.
    const Portfolio portfolio{ 2,
                               { { InstrumentType::Underlying, 0 }, { InstrumentType::Underlying, 1 } },
                               { { 0, 0, 100 }, { 0, 1, 200 }, { 0, 1, -100 }, { 1, 0, 7 } } };
    const auto scenarios = ScenarioSet::fromReturns(1, 2, returns);
    ReferenceBackend backend;
    const auto pnl = computePnl(backend, portfolio, market, scenarios);

    const auto account = attributeShortfall(backend, portfolio, market, scenarios, pnl, 0);
    ASSERT_EQ(account.size(), 4u);
    EXPECT_NEAR(account[0], 1'500.0, 1e-9); // the mean of 1,000 and 2,000
    EXPECT_NEAR(account[1], -100.0, 1e-9);  // the mean of 200 and -400
    EXPECT_NEAR(account[2], 50.0, 1e-9);
    EXPECT_EQ(account[3], 0.0);

    const auto book = attributeShortfall(backend, portfolio, market, scenarios, pnl);
    EXPECT_NEAR(book[0], 1'500.0, 1e-9);
    EXPECT_NEAR(book[3], 105.0, 1e-9);
}

// More scenarios than are revalued at a time: 48,000 have a tail of 1,200.
TEST(RiskAttribution, AddsUpWithManyScenarios)
{
    const auto inputs = syntheticInputs({ .instruments = 30, .accounts = 2, .scenarios = 48'000 }, 5);
    const ScenarioSet scenarios(inputs.scenarios);
    ReferenceBackend backend;
    const auto pnl = computePnl(backend, inputs.portfolio, inputs.market, scenarios);
    const auto shares = attributeShortfall(backend, inputs.portfolio, inputs.market, scenarios, pnl);
    const double shortfall = tailRisk(bookPnl(pnl)).expectedShortfall975;
    EXPECT_NEAR(std::accumulate(shares.begin(), shares.end(), 0.0), shortfall, 1e-9 * std::abs(shortfall));
}

// A lower price is always worse for this account, with or without some more puts, so the worst scenarios stay the same
// and the change is exact.
TEST(RiskAttribution, IsWhatASmallChangeDoes)
{
    const std::vector<double> returns = [] {
        std::vector<double> values;
        for (int day = 0; day < 400; ++day)
        {
            values.push_back(0.0002 * (day * 7 % 400) - 0.05);
        }
        return values;
    }();
    const Market market{ { 100.0, 0.3, 0.0, 0.0 } };
    Portfolio portfolio{ 1,
                         { { InstrumentType::Underlying, 0 }, { InstrumentType::Put, 0, 95.0, 0.25, 1.0 } },
                         { { 0, 0, 100'000 }, { 0, 1, 50'000 } } };
    const auto scenarios = ScenarioSet::fromReturns(1, 1, returns);
    ReferenceBackend backend;
    const auto pnl = computePnl(backend, portfolio, market, scenarios);
    const auto shares = attributeShortfall(backend, portfolio, market, scenarios, pnl, 0);
    EXPECT_GT(shares[0], 0.0);
    EXPECT_LT(shares[1], 0.0); // the put protects the stock
    const double before = tailRisk(pnl.account(0)).expectedShortfall975;
    portfolio.positions[1].quantity += 500;
    const auto changed = computePnl(backend, portfolio, market, scenarios);
    EXPECT_NEAR(tailRisk(changed.account(0)).expectedShortfall975 - before, 0.01 * shares[1], 1e-6);
}

TEST(RiskAttribution, HandlesAccountsWithoutPositions)
{
    const Market market{ { 100.0, 0.3, 0.0, 0.0 } };
    const Portfolio portfolio{ 2, { { InstrumentType::Underlying, 0 } }, { { 0, 0, 5 } } };
    const ScenarioSet scenarios({ .count = 100, .shocks = { { 0.01, 0.0 } } });
    ReferenceBackend backend;
    const auto pnl = computePnl(backend, portfolio, market, scenarios);
    EXPECT_EQ(attributeShortfall(backend, portfolio, market, scenarios, pnl, 1), std::vector{ 0.0 });
}

TEST(RiskAttribution, RejectsBadInputs)
{
    const Market market{ { 100.0, 0.3, 0.0, 0.0 } };
    const Portfolio portfolio{ 1, { { InstrumentType::Underlying, 0 } }, { { 0, 0, 5 } } };
    const ScenarioSet scenarios({ .count = 100, .shocks = { { 0.01, 0.0 } } });
    ReferenceBackend backend;
    const auto run = [&](const PnlMatrix& pnl, const std::uint32_t account) {
        static_cast<void>(attributeShortfall(backend, portfolio, market, scenarios, pnl, account));
    };
    EXPECT_NO_THROW(run(PnlMatrix(1, 100), 0));
    EXPECT_THROW(run(PnlMatrix(1, 100), 1), std::invalid_argument);
    EXPECT_THROW(run(PnlMatrix(1, 99), 0), std::invalid_argument);
    EXPECT_THROW(run(PnlMatrix(2, 100), 0), std::invalid_argument);
}

} // namespace
} // namespace org::limitless::riskeron
