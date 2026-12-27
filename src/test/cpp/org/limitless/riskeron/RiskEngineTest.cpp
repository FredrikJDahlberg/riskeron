#include "org/limitless/riskeron/RiskEngine.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

#include <cmath>
#include <limits>
#include <memory>
#include <stdexcept>

#include "org/limitless/riskeron/BlackScholes.hpp"
#include "org/limitless/riskeron/FastCpuBackend.hpp"
#include "org/limitless/riskeron/PreTradeRisk.hpp"
#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/SyntheticPortfolio.hpp"

namespace org::limitless::riskeron {
namespace {

// Ranks all outcomes, without a bound from a sample.
TailRisk plainTailRisk(std::vector<double> pnl)
{
    std::ranges::sort(pnl);
    const std::size_t count = (pnl.size() + 39) / 40;
    double sum = 0.0;
    for (std::size_t i = 0; i < count; ++i)
    {
        sum += pnl[i];
    }
    return { -pnl[(pnl.size() + 99) / 100 - 1], -sum / static_cast<double>(count) };
}

TEST(RiskEngine, TailRiskIsOfTheSmallestOutcomesHoweverTheyLie)
{
    std::mt19937_64 random(3);
    std::normal_distribution<double> normal(0.0, 1'000.0);
    for (const std::size_t size : { 1u, 40u, 1'999u, 2'000u, 2'001u, 10'000u, 100'003u })
    {
        SCOPED_TRACE(size);
        std::vector<double> pnl(size);
        std::ranges::generate(pnl, [&] { return normal(random); });
        const auto check = [&](const char* order) {
            const auto actual = tailRisk(pnl);
            const auto expected = plainTailRisk(pnl);
            EXPECT_EQ(actual.valueAtRisk99, expected.valueAtRisk99) << order;
            EXPECT_EQ(actual.expectedShortfall975, expected.expectedShortfall975) << order;
        };
        check("any");
        auto rounded = pnl;
        std::ranges::transform(pnl, pnl.begin(), [](const double x) { return std::round(x / 500.0); });
        check("many equal");
        pnl = rounded;
        std::ranges::sort(pnl);
        check("ascending");
        std::ranges::reverse(pnl);
        check("descending");
        // The sample sees only the smallest, so that too few are below its bound.
        for (std::size_t i = 0; i < size; ++i)
        {
            pnl[i] = i % 16 == 0 ? -1e6 - static_cast<double>(i) : static_cast<double>(i);
        }
        check("every sixteenth small");
        for (std::size_t i = 0; i < size; ++i)
        {
            pnl[i] = i % 16 == 0 ? static_cast<double>(i) : -static_cast<double>(i);
        }
        check("every sixteenth large");
        std::ranges::fill(pnl, 7.0);
        check("all equal");
    }
}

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

// The ranks are those of exact integer arithmetic on the binomial distribution.
TEST(ValueAtRiskInterval, HasTheRanksOfTheBinomialDistribution)
{
    const auto interval = [](const int count) {
        std::vector<double> pnl; // the k-th largest loss is count + 1 - k
        for (int i = 1; i <= count; ++i)
        {
            pnl.push_back(-static_cast<double>(i));
        }
        return valueAtRiskInterval(pnl);
    };
    EXPECT_EQ(interval(10'000).upper, 10'001.0 - 81.0);
    EXPECT_EQ(interval(10'000).lower, 10'001.0 - 121.0);
    EXPECT_EQ(interval(2'000).upper, 2'001.0 - 12.0);
    EXPECT_EQ(interval(2'000).lower, 2'001.0 - 30.0);
    EXPECT_EQ(interval(368).upper, 368.0);
    EXPECT_EQ(interval(368).lower, 369.0 - 9.0);
    EXPECT_TRUE(std::isinf(interval(367).upper));
    EXPECT_EQ(interval(367).lower, 368.0 - 9.0);
    EXPECT_EQ(interval(100).lower, 101.0 - 4.0);
    EXPECT_TRUE(std::isinf(interval(1).upper));
    EXPECT_EQ(interval(1).lower, 1.0);
    EXPECT_THROW(static_cast<void>(valueAtRiskInterval({})), std::invalid_argument);
    // So many that 0.99 to their power underflows.
    const auto many = interval(1'000'000);
    EXPECT_LT(many.lower, 990'001.0);
    EXPECT_GT(many.upper, 990'001.0);
    EXPECT_NEAR(many.upper - many.lower, 2.0 * 1.96 * std::sqrt(9'900.0), 3.0);
}

// Of 1,000 sets, 950 or a few more should have the true figure within their bounds. The limits are four standard
// deviations of that number, 6.9, from 950, and from the 960 that whole ranks may make it.
TEST(ValueAtRiskInterval, HoldsTheTrueFigureAsOftenAsItSays)
{
    constexpr double TRUE_FIGURE = 2.3263478740408408 * 0.02;
    int held = 0;
    for (std::uint64_t seed = 1; seed <= 1'000; ++seed)
    {
        const ScenarioSet scenarios({ .seed = seed, .count = 2'000, .shocks = { { 0.02, 0.0 } } });
        const auto interval = valueAtRiskInterval(scenarios.spotLogReturn(0));
        held += interval.lower <= TRUE_FIGURE && TRUE_FIGURE <= interval.upper ? 1 : 0;
    }
    EXPECT_GE(held, 922);
    EXPECT_LE(held, 988);
}

TEST(TailRisk, NamesTheScenariosOfTheShortfall)
{
    std::vector<double> pnl(80, 1.0);
    pnl[60] = -3.0;
    pnl[5] = -2.0;
    EXPECT_EQ(shortfallScenarios(pnl), (std::vector<std::size_t>{ 5, 60 }));
    EXPECT_EQ(shortfallScenarios(std::vector(80, 1.0)), (std::vector<std::size_t>{ 0, 1 }));
    EXPECT_THROW(static_cast<void>(shortfallScenarios({})), std::invalid_argument);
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

// By hand: 3 futures of 100 at 2,010 on an index at 2,000, which falls by 10 %.
TEST(RiskEngine, AFutureMakesTheMoveOfTheUnderlyingOnItsOwnPrice)
{
    const Market market{ { 2'000.0, 0.2, 0.03, 0.0 } };
    Instrument future{ .type = InstrumentType::Future, .expiryYears = 0.1, .multiplier = 100.0, .price = 2'010.0 };
    const auto scenarios = ScenarioSet::fromReturns(1, 1, std::vector{ -0.10, 0.05 }, std::vector{ 1.0, 1.5 });
    const std::vector<std::shared_ptr<Backend>> backends{ std::make_shared<ReferenceBackend>(),
                                                          std::make_shared<FastCpuBackend>(1) };
    for (const auto& backend : backends)
    {
        const auto pnl = computePnl(*backend, { 1, { future }, { { 0, 0, 3 } } }, market, scenarios);
        EXPECT_NEAR(pnl.account(0)[0], -60'300.0, 0.01);
        EXPECT_NEAR(pnl.account(0)[1], 30'150.0, 0.01);
    }
    const auto exposure = exposures({ 1, { future }, { { 0, 0, 3 } } }, market).front();
    EXPECT_EQ(exposure.value, 0.0);
    EXPECT_NEAR(exposure.delta, 603'000.0, 1e-6);

    std::vector<double> added(2, 0.0);
    addPnl(added, future, 3.0, market, scenarios);
    EXPECT_NEAR(added[0], -60'300.0, 1e-6);

    future.expiryYears = 0.0;
    for (const auto& backend : backends)
    {
        const auto pnl = computePnl(*backend, { 1, { future }, { { 0, 0, 3 } } }, market, scenarios);
        EXPECT_EQ(pnl.account(0)[0], 0.0);
    }
    future.price = 0.0;
    EXPECT_THROW(validate({ 1, { future }, {} }, market), std::invalid_argument);
}

} // namespace
} // namespace org::limitless::riskeron
