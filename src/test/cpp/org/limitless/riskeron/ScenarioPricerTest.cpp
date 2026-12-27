#include "org/limitless/riskeron/ScenarioPricer.hpp"

#include <gtest/gtest.h>

#include "org/limitless/riskeron/FastCpuBackend.hpp"
#include "org/limitless/riskeron/SyntheticPortfolio.hpp"

namespace org::limitless::riskeron {
namespace {

// To the last digit, or a trade would be worth something else as an order than once it is held.
TEST(ScenarioPricer, EqualsTheFastBackend)
{
    for (const std::uint32_t count : { 1u, 511u, 512u, 5'001u })
    {
        const auto inputs = syntheticInputs({ .scenarios = count }, 6);
        const ScenarioSet scenarios(inputs.scenarios);
        const ScenarioPricer pricer(scenarios);
        Portfolio portfolio;
        portfolio.instruments = inputs.portfolio.instruments;
        portfolio.accountCount = static_cast<std::uint32_t>(portfolio.instruments.size());
        for (std::uint32_t i = 0; i < portfolio.accountCount; ++i)
        {
            portfolio.positions.push_back({ i, i, 1 });
        }
        const auto expected = FastCpuBackend{}.computePnl(portfolio, inputs.market, scenarios);
        for (std::uint32_t i = 0; i < portfolio.accountCount; ++i)
        {
            const auto& instrument = portfolio.instruments[i];
            const auto unit = pricer.price(instrument, inputs.market[instrument.underlying]);
            ASSERT_EQ(unit.values.size(), count);
            ASSERT_GT(unit.scale, 0.0);
            for (std::size_t scenario = 0; scenario < count; ++scenario)
            {
                ASSERT_EQ(unit.scale * static_cast<double>(unit.values[scenario]), expected.account(i)[scenario]);
            }
        }
    }
}

} // namespace
} // namespace org::limitless::riskeron
