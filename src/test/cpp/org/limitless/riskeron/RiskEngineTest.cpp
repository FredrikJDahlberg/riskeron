#include "org/limitless/riskeron/RiskEngine.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <stdexcept>

#include "org/limitless/riskeron/BlackScholes.hpp"
#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/SyntheticPortfolio.hpp"

namespace org::limitless::riskeron {
namespace {

TEST(TailRisk, PicksTheRightLosses)
{
    // Losses 1 to 10,000, in a scrambled order (7 has no factor in common with 10,000).
    std::vector<double> pnl;
    for (int i = 0; i < 10'000; ++i)
    {
        pnl.push_back(-static_cast<double>(1 + i * 7 % 10'000));
    }
    const auto risk = tailRisk(pnl);
    EXPECT_DOUBLE_EQ(risk.valueAtRisk99, 9'901.0);        // the 100th largest
    EXPECT_DOUBLE_EQ(risk.expectedShortfall975, 9'875.5); // the mean of 9,751 to 10,000
}

TEST(TailRisk, HandlesFewOutcomes)
{
    const auto risk = tailRisk(std::vector{ 3.0, -5.0, 1.0 });
    EXPECT_DOUBLE_EQ(risk.valueAtRisk99, 5.0);
    EXPECT_DOUBLE_EQ(risk.expectedShortfall975, 5.0);
    EXPECT_DOUBLE_EQ(tailRisk(std::vector{ 2.0 }).valueAtRisk99, -2.0);
    EXPECT_THROW(static_cast<void>(tailRisk({})), std::invalid_argument);
}

// A stock's loss is lognormal, so both figures have closed forms.
TEST(RiskEngine, StockMatchesTheClosedForm)
{
    constexpr double DEVIATION = 0.02;
    const Market market{ { 100.0, 0.3, 0.0, 0.0 } };
    const Portfolio portfolio{ 1, { { InstrumentType::Underlying, 0 } }, { { 0, 0, 1'000 } } };
    const ScenarioSet scenarios({ .seed = 11, .count = 1'000'000, .shocks = { { DEVIATION, 0.0 } } });
    ReferenceBackend backend;
    const auto risk = computeRisk(backend, portfolio, market, scenarios).accounts[0].tail;

    const double var = 100'000.0 * (1.0 - std::exp(-2.3263478740408408 * DEVIATION));
    const double shortfall =
        100'000.0 * (1.0 - std::exp(0.5 * DEVIATION * DEVIATION) * normalCdf(-1.959963984540054 - DEVIATION) / 0.025);
    EXPECT_NEAR(risk.valueAtRisk99, var, 0.005 * var);
    EXPECT_NEAR(risk.expectedShortfall975, shortfall, 0.005 * shortfall);
}

TEST(RiskEngine, SumsExposures)
{
    const Market market{ { 200.0, 0.3, 0.02, 0.0 } };
    const Portfolio portfolio{ 2,
                               { { InstrumentType::Underlying, 0 }, { InstrumentType::Call, 0, 210.0, 0.5, 100.0 } },
                               { { 0, 0, 50 }, { 0, 1, -2 }, { 1, 1, 3 } } };
    const auto unit = valuate(portfolio.instruments[1], market[0]);
    const auto result = exposures(portfolio, market);
    EXPECT_NEAR(result[0].value, 50 * 200.0 - 200 * unit.value, 1e-9);
    EXPECT_NEAR(result[0].delta, 50 * 200.0 - 200 * unit.delta * 200.0, 1e-9);
    EXPECT_NEAR(result[1].gamma, 300 * unit.gamma * 200.0 * 2.0, 1e-9);
    EXPECT_NEAR(result[1].vega, 300 * unit.vega / 100.0, 1e-9);
    EXPECT_NEAR(result[1].theta, 300 * unit.theta / 365.0, 1e-9);
}

TEST(RiskEngine, BookIsAllAccountsTogether)
{
    auto inputs = syntheticInputs({ .accounts = 4, .scenarios = 2'000 }, 3);
    const ScenarioSet scenarios(inputs.scenarios);
    ReferenceBackend backend;
    const auto separate = computeRisk(backend, inputs.portfolio, inputs.market, scenarios);
    for (auto& position : inputs.portfolio.positions)
    {
        position.account = 0;
    }
    const auto merged = computeRisk(backend, inputs.portfolio, inputs.market, scenarios).accounts[0];
    EXPECT_NEAR(separate.book.tail.valueAtRisk99, merged.tail.valueAtRisk99, 1e-6 * merged.tail.valueAtRisk99);
    EXPECT_NEAR(separate.book.exposure.vega, merged.exposure.vega, 1e-6);
    EXPECT_EQ(separate.scenarioSetId, 1u);
    EXPECT_EQ(separate.backend, "reference");
}

TEST(RiskEngine, HandlesAccountsWithoutPositions)
{
    const Market market{ { 100.0, 0.3, 0.0, 0.0 } };
    const ScenarioSet scenarios({ .count = 10, .shocks = { { 0.01, 0.0 } } });
    ReferenceBackend backend;
    const auto report = computeRisk(backend, { 2, {}, {} }, market, scenarios);
    ASSERT_EQ(report.accounts.size(), 2u);
    EXPECT_EQ(report.accounts[1].tail.valueAtRisk99, 0.0);
}

TEST(RiskEngine, RejectsBadInputs)
{
    const Market market{ { 100.0, 0.3, 0.0, 0.0 } };
    const Instrument call{ InstrumentType::Call, 0, 100.0, 1.0, 1.0 };
    const ScenarioSet scenarios({ .count = 10, .shocks = { { 0.01, 0.0 } } });
    ReferenceBackend backend;
    const auto run = [&](const Portfolio& portfolio, const Market& with) {
        static_cast<void>(computeRisk(backend, portfolio, with, scenarios));
    };
    EXPECT_NO_THROW(run({ 1, { call }, { { 0, 0, 1 } } }, market));
    EXPECT_THROW(run({ 1, { call }, { { 1, 0, 1 } } }, market), std::invalid_argument);
    EXPECT_THROW(run({ 1, { call }, { { 0, 1, 1 } } }, market), std::invalid_argument);
    EXPECT_THROW(run({ 1, { { InstrumentType::Call, 1, 100.0, 1.0, 1.0 } }, {} }, market), std::invalid_argument);
    EXPECT_THROW(run({ 1, { { InstrumentType::Put, 0, 0.0, 1.0, 1.0 } }, {} }, market), std::invalid_argument);
    EXPECT_THROW(run({ 1, { call }, {} }, { { std::numeric_limits<double>::quiet_NaN(), 0.3, 0.0, 0.0 } }),
                 std::invalid_argument);
    EXPECT_THROW(run({ 1, { call }, {} }, { market[0], market[0] }), std::invalid_argument);
}

// Historical simulation: 500 daily returns, of which the fifth worst is the value at risk.
TEST(RiskEngine, UsesPastReturns)
{
    std::vector<double> returns;
    for (int day = 1; day <= 500; ++day)
    {
        returns.push_back(-0.0001 * day);
    }
    const Market market{ { 100.0, 0.3, 0.0, 0.0 } };
    const Portfolio portfolio{ 1, { { InstrumentType::Underlying, 0 } }, { { 0, 0, 1'000 } } };
    ReferenceBackend backend;
    const auto risk = computeRisk(backend, portfolio, market, ScenarioSet::fromReturns(1, 1, returns)).accounts[0].tail;
    EXPECT_NEAR(risk.valueAtRisk99, 100'000.0 * 0.0496, 1e-6);
    EXPECT_NEAR(risk.expectedShortfall975, 100'000.0 * 0.0494, 1e-6); // the mean of days 488 to 500
}

} // namespace
} // namespace org::limitless::riskeron
