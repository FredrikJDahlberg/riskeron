#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numeric>
#include <optional>
#include <string>

#include "org/limitless/riskeron/FastCpuBackend.hpp"
#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/RiskAttribution.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/Stress.hpp"
#include "org/limitless/riskeron/SyntheticPortfolio.hpp"
#if defined(RISKERON_METAL)
#include "org/limitless/riskeron/MetalBackend.hpp"
#endif

namespace org::limitless::riskeron {
namespace {

// The design's tolerance: 0.01 % of the figure. A hedged book's figure can be near zero, so there is an absolute one
// too, relative to the money at stake: the sum of its positions' sizes.
constexpr double RELATIVE = 1e-4;
constexpr double OF_GROSS = 1e-8;

double grossOf(const Portfolio& portfolio, const Market& market, const std::uint32_t account)
{
    double gross = 0.0;
    for (const auto& position : portfolio.positions)
    {
        if (position.account == account)
        {
            const auto& instrument = portfolio.instruments[position.instrument];
            gross += std::abs(static_cast<double>(position.quantity)) * instrument.multiplier *
                     market[instrument.underlying].spot;
        }
    }
    return gross;
}

void expectClose(const TailRisk& actual, const TailRisk& expected, const double gross)
{
    EXPECT_NEAR(actual.valueAtRisk99, expected.valueAtRisk99,
                std::max(RELATIVE * std::abs(expected.valueAtRisk99), OF_GROSS * gross));
    EXPECT_NEAR(actual.expectedShortfall975, expected.expectedShortfall975,
                std::max(RELATIVE * std::abs(expected.expectedShortfall975), OF_GROSS * gross));
}

// The backends that are checked against the reference, all by the same tests.
class SinglePrecisionBackend : public testing::TestWithParam<std::string>
{
  protected:
    void SetUp() override
    {
        if (GetParam() == "FastCpu")
        {
            m_backend = std::make_unique<FastCpuBackend>();
        }
#if defined(RISKERON_METAL)
        else if (!MetalBackend::isAvailable())
        {
            GTEST_SKIP() << "no Metal device";
        }
        else
        {
            m_backend = std::make_unique<MetalBackend>();
        }
#endif
    }

    std::unique_ptr<Backend> m_backend;
};

INSTANTIATE_TEST_SUITE_P(All, SinglePrecisionBackend,
#if defined(RISKERON_METAL)
                         testing::Values("FastCpu", "Metal"),
#else
                         testing::Values("FastCpu"),
#endif
                         [](const auto& info) { return info.param; });

TEST_P(SinglePrecisionBackend, MatchesTheReferenceOnSyntheticPortfolios)
{
    for (const std::uint64_t seed : { 1, 2, 3 })
    {
        const auto inputs = syntheticInputs({}, seed);
        const ScenarioSet scenarios(inputs.scenarios);
        ReferenceBackend reference;
        const auto expected = computeRisk(reference, inputs.portfolio, inputs.market, scenarios);
        const auto actual = computeRisk(*m_backend, inputs.portfolio, inputs.market, scenarios);
        double gross = 0.0;
        for (std::uint32_t account = 0; account < inputs.portfolio.accountCount; ++account)
        {
            SCOPED_TRACE("seed " + std::to_string(seed) + " account " + std::to_string(account));
            const double accountGross = grossOf(inputs.portfolio, inputs.market, account);
            expectClose(actual.accounts[account].tail, expected.accounts[account].tail, accountGross);
            gross += accountGross;
        }
        expectClose(actual.book.tail, expected.book.tail, gross);
    }
}

// Every kind of option alone, scenario by scenario, including the ones that are hard in single precision.
// The tolerances are the shortfall's own, of the account's gross. The backend picks its own worst scenarios, so that
// the figures have to add up to its shortfall.
TEST_P(SinglePrecisionBackend, AttributesTheWholeShortfall)
{
    const auto inputs = syntheticInputs({ .futures = 40 }, 4);
    const auto& portfolio = inputs.portfolio;
    const ScenarioSet scenarios(inputs.scenarios);
    const auto pnl = computePnl(*m_backend, portfolio, inputs.market, scenarios);
    const auto report = summarize(pnl, portfolio, inputs.market);
    const auto check = [&](const std::optional<std::uint32_t> account, const double shortfall, const double gross) {
        const auto shares = attributeShortfall(*m_backend, portfolio, inputs.market, scenarios, pnl, account);
        EXPECT_NEAR(std::accumulate(shares.begin(), shares.end(), 0.0), shortfall,
                    std::max(RELATIVE * std::abs(shortfall), OF_GROSS * gross));
    };
    double gross = 0.0;
    for (std::uint32_t account = 0; account < portfolio.accountCount; ++account)
    {
        SCOPED_TRACE("account " + std::to_string(account));
        const double accountGross = grossOf(portfolio, inputs.market, account);
        check(account, report.accounts[account].tail.expectedShortfall975, accountGross);
        gross += accountGross;
    }
    check(std::nullopt, report.book.tail.expectedShortfall975, gross);
}

TEST_P(SinglePrecisionBackend, MatchesTheReferencePerScenario)
{
    const Market market{ { 100.0, 0.25, 0.04, 0.01 } };
    Portfolio portfolio;
    portfolio.instruments.push_back({ .type = InstrumentType::Underlying });
    for (const double years : { -0.1, 0.0, 1.0 / 365, 1.0 })
    {
        portfolio.instruments.push_back({ .type = InstrumentType::Future, .expiryYears = years, .price = 103.0 });
    }
    for (const auto type : { InstrumentType::Call, InstrumentType::Put })
    {
        for (const double strike : { 1.0, 50.0, 90.0, 100.0, 101.0, 120.0, 400.0 })
        {
            for (const double years : { -0.1, 0.0, 1.0 / 365 / 24, 1.0 / 365, 0.1, 1.0, 10.0 })
            {
                portfolio.instruments.push_back({ .type = type, .strike = strike, .expiryYears = years });
            }
        }
    }
    portfolio.accountCount = static_cast<std::uint32_t>(portfolio.instruments.size());
    for (std::uint32_t i = 0; i < portfolio.accountCount; ++i)
    {
        portfolio.positions.push_back({ i, i, 1 });
    }
    const ScenarioSet scenarios({ .seed = 5, .count = 5'000, .shocks = { { 0.03, 0.1 } } });
    const auto expected = ReferenceBackend{}.computePnl(portfolio, market, scenarios);
    const auto actual = m_backend->computePnl(portfolio, market, scenarios);
    for (std::uint32_t i = 0; i < portfolio.accountCount; ++i)
    {
        const auto& instrument = portfolio.instruments[i];
        double worst = 0.0;
        for (std::size_t scenario = 0; scenario < scenarios.count(); ++scenario)
        {
            worst = std::max(worst, std::abs(actual.account(i)[scenario] - expected.account(i)[scenario]));
        }
        // The difference of two prices, each of two values of the distribution function good to 2.5e-7, times the
        // larger of spot and strike. Processors without fused multiply-add come closest to it.
        EXPECT_LT(worst, 1.0e-6 * std::max(100.0, instrument.strike))
            << static_cast<int>(instrument.type) << " strike " << instrument.strike << " years "
            << instrument.expiryYears;
    }
}

TEST_P(SinglePrecisionBackend, WithoutVolatilityMatchesTheReference)
{
    const Market market{ { 100.0, 0.0, 0.0, 0.0 } };
    const Portfolio portfolio{ 1, { { InstrumentType::Call, 0, 95.0, 1.0, 1.0 } }, { { 0, 0, 1 } } };
    const ScenarioSet scenarios({ .count = 1'000, .shocks = { { 0.05, 0.1 } } });
    const auto expected = ReferenceBackend{}.computePnl(portfolio, market, scenarios);
    const auto actual = m_backend->computePnl(portfolio, market, scenarios);
    for (std::size_t i = 0; i < scenarios.count(); ++i)
    {
        EXPECT_NEAR(actual.account(0)[i], expected.account(0)[i], 1e-4);
    }
}

TEST(FastCpuBackend, DoesNotDependOnTheNumberOfThreads)
{
    // Not a multiple of the block size, so that the last block is short.
    const auto inputs = syntheticInputs({ .scenarios = 5'001 }, 4);
    const ScenarioSet scenarios(inputs.scenarios);
    const auto one = FastCpuBackend{ 1 }.computePnl(inputs.portfolio, inputs.market, scenarios);
    for (const unsigned threads : { 2u, 7u, 32u })
    {
        const auto many = FastCpuBackend{ threads }.computePnl(inputs.portfolio, inputs.market, scenarios);
        for (std::uint32_t account = 0; account < inputs.portfolio.accountCount; ++account)
        {
            EXPECT_TRUE(std::ranges::equal(one.account(account), many.account(account)));
        }
    }
}

TEST_P(SinglePrecisionBackend, NoShockIsExactlyNoPnl)
{
    auto inputs = syntheticInputs({ .scenarios = 600 }, 9);
    std::ranges::fill(inputs.scenarios.shocks, ShockVolatility{});
    const ScenarioSet scenarios(inputs.scenarios);
    ReferenceBackend reference;
    for (Backend* const backend : { static_cast<Backend*>(&reference), m_backend.get() })
    {
        const auto pnl = backend->computePnl(inputs.portfolio, inputs.market, scenarios);
        for (std::uint32_t account = 0; account < inputs.portfolio.accountCount; ++account)
        {
            EXPECT_TRUE(std::ranges::all_of(pnl.account(account), [](const double value) { return value == 0.0; }))
                << backend->name();
        }
    }
}

// A long call, a short put and a short forward cancel out in every scenario.
TEST_P(SinglePrecisionBackend, ParityHedgeHasNoRisk)
{
    const Market market{ { 100.0, 0.3, 0.0, 0.0 } };
    const Portfolio portfolio{ 1,
                               { { InstrumentType::Underlying, 0 },
                                 { InstrumentType::Call, 0, 97.0, 0.5, 100.0 },
                                 { InstrumentType::Put, 0, 97.0, 0.5, 100.0 } },
                               { { 0, 0, -1'000 }, { 0, 1, 10 }, { 0, 2, -10 } } };
    const ScenarioSet scenarios({ .count = 2'000, .shocks = { { 0.02, 0.05 } } });
    const auto exact = ReferenceBackend{}.computePnl(portfolio, market, scenarios);
    const auto fast = m_backend->computePnl(portfolio, market, scenarios);
    for (std::size_t i = 0; i < scenarios.count(); ++i)
    {
        EXPECT_NEAR(exact.account(0)[i], 0.0, 1e-8);
        EXPECT_NEAR(fast.account(0)[i], 0.0, 1e-3); // of $100,000 a side
    }
}

TEST_P(SinglePrecisionBackend, CanBeUsedAgainWithOtherSizes)
{
    for (const SyntheticSize& size :
         { SyntheticSize{ .scenarios = 3'000 },
           SyntheticSize{ .underlyings = 2, .instruments = 40, .accounts = 3, .scenarios = 700 },
           SyntheticSize{ .instruments = 900, .accounts = 30, .scenarios = 4'000, .futures = 30 } })
    {
        const auto inputs = syntheticInputs(size, 6);
        const ScenarioSet scenarios(inputs.scenarios);
        ReferenceBackend reference;
        const auto expected = computeRisk(reference, inputs.portfolio, inputs.market, scenarios).book.tail;
        const auto actual = computeRisk(*m_backend, inputs.portfolio, inputs.market, scenarios).book.tail;
        EXPECT_NEAR(actual.valueAtRisk99, expected.valueAtRisk99, RELATIVE * std::abs(expected.valueAtRisk99));
    }
}

TEST_P(SinglePrecisionBackend, NoPositionsIsNoPnl)
{
    const Portfolio portfolio{ 2, { { InstrumentType::Underlying, 0 } }, {} };
    const ScenarioSet scenarios({ .count = 10, .shocks = { { 0.01, 0.0 } } });
    const auto pnl = m_backend->computePnl(portfolio, { { 100.0, 0.2, 0.0, 0.0 } }, scenarios);
    EXPECT_TRUE(std::ranges::all_of(pnl.account(1), [](const double value) { return value == 0.0; }));
}

#if defined(RISKERON_METAL)
TEST(MetalBackend, DoesNotDependOnTheTiles)
{
    if (!MetalBackend::isAvailable())
    {
        GTEST_SKIP() << "no Metal device";
    }
    const auto inputs = syntheticInputs({ .scenarios = 1'001 }, 4);
    const ScenarioSet scenarios(inputs.scenarios);
    const auto whole = MetalBackend{}.computePnl(inputs.portfolio, inputs.market, scenarios);
    // One instrument at a time, and 100 at a time.
    for (const std::size_t tileBytes : { std::size_t{ 1 }, 100 * 1'001 * sizeof(float) })
    {
        const auto tiled = MetalBackend{ tileBytes }.computePnl(inputs.portfolio, inputs.market, scenarios);
        for (std::uint32_t account = 0; account < inputs.portfolio.accountCount; ++account)
        {
            EXPECT_TRUE(std::ranges::equal(whole.account(account), tiled.account(account)));
        }
    }
}
#endif

// Far larger moves than those of a day. 1e-6 of the money at stake is what single precision leaves of a price.
TEST_P(SinglePrecisionBackend, MatchesTheReferenceUnderStress)
{
    const auto inputs = syntheticInputs({}, 21);
    std::vector<StressTest> tests;
    for (const double spotReturn : { -0.9, -0.5, -0.2, 0.0, 0.2, 1.0 })
    {
        for (const double volatilityFactor : { 0.5, 1.0, 3.0 })
        {
            tests.push_back(uniformStress("", inputs.market.size(), { spotReturn, volatilityFactor }));
        }
    }
    ReferenceBackend reference;
    const auto expected = computeStress(reference, inputs.portfolio, inputs.market, tests);
    const auto actual = computeStress(*m_backend, inputs.portfolio, inputs.market, tests);
    for (std::uint32_t account = 0; account < inputs.portfolio.accountCount; ++account)
    {
        const double gross = grossOf(inputs.portfolio, inputs.market, account);
        for (std::size_t test = 0; test < tests.size(); ++test)
        {
            EXPECT_NEAR(actual.accounts.account(account)[test], expected.accounts.account(account)[test], 1e-6 * gross)
                << "account " << account << ", spot " << tests[test].shocks[0].spotReturn << ", volatility "
                << tests[test].shocks[0].volatilityFactor;
        }
    }
}

} // namespace
} // namespace org::limitless::riskeron
