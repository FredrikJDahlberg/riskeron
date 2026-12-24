#include "org/limitless/riskeron/PreTradeRisk.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>

#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/SyntheticPortfolio.hpp"

namespace org::limitless::riskeron {
namespace {

class PreTrade : public testing::Test
{
  protected:
    SyntheticInputs m_inputs = syntheticInputs({ .accounts = 3, .scenarios = 2'000 }, 9);
    std::shared_ptr<const ScenarioSet> m_scenarios = std::make_shared<ScenarioSet>(m_inputs.scenarios);
    ReferenceBackend m_backend;
    PreTradeRisk m_risk{ m_backend, m_inputs.portfolio, m_inputs.market, m_scenarios };

    AccountRisk recomputed(const std::uint32_t account)
    {
        return computeRisk(m_backend, m_inputs.portfolio, m_inputs.market, *m_scenarios).accounts[account];
    }

    static void expectSame(const TailRisk& actual, const TailRisk& expected)
    {
        EXPECT_NEAR(actual.valueAtRisk99, expected.valueAtRisk99, 1e-9 * std::abs(expected.valueAtRisk99));
        EXPECT_NEAR(actual.expectedShortfall975, expected.expectedShortfall975,
                    1e-9 * std::abs(expected.expectedShortfall975));
    }
};

// Instruments 0 to 9 are stocks, the rest options.
TEST_F(PreTrade, EqualsAFullRecomputation)
{
    for (const Position trade : { Position{ 1, 3, 5'000 }, Position{ 1, 3, -5'000 }, Position{ 1, 200, 80 } })
    {
        const auto before = recomputed(1);
        const auto impact = m_risk.check(trade);
        expectSame(impact.before, before.tail);
        m_inputs.portfolio.positions.push_back(trade);
        const auto after = recomputed(1);
        expectSame(impact.after, after.tail);
        EXPECT_NEAR(impact.trade.delta, after.exposure.delta - before.exposure.delta, 1e-6);
        EXPECT_NEAR(impact.trade.vega, after.exposure.vega - before.exposure.vega, 1e-6);
        m_risk.apply(trade);
    }
}

TEST_F(PreTrade, AffectsOnlyItsAccount)
{
    const auto before = m_risk.check({ 0, 0, 0 });
    expectSame(before.after, before.before);
    m_risk.apply({ 1, 0, 10'000 });
    const auto same = m_risk.check({ 0, 0, 0 });
    EXPECT_EQ(same.before.valueAtRisk99, before.before.valueAtRisk99);
}

TEST_F(PreTrade, RejectsBadInputs)
{
    EXPECT_THROW(static_cast<void>(m_risk.check({ 3, 0, 1 })), std::invalid_argument);
    EXPECT_THROW(m_risk.apply({ 0, 500, 1 }), std::invalid_argument);
    EXPECT_THROW(PreTradeRisk(m_backend, m_inputs.portfolio, m_inputs.market, nullptr), std::invalid_argument);
    const auto other = std::make_shared<ScenarioSet>(ScenarioDefinition{ .count = 10, .shocks = { { 0.01, 0.0 } } });
    EXPECT_THROW(PreTradeRisk(m_backend, m_inputs.portfolio, m_inputs.market, other), std::invalid_argument);
}

} // namespace
} // namespace org::limitless::riskeron
