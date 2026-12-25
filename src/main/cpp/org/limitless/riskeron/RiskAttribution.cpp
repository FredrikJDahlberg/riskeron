#include "org/limitless/riskeron/RiskAttribution.hpp"

#include <algorithm>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>

#include "org/limitless/riskeron/RiskEngine.hpp"

namespace org::limitless::riskeron {

namespace {

// How many scenarios are revalued at a time, which bounds the memory. 10,000 scenarios have a tail of 250.
constexpr std::size_t CHUNK = 1'000;

} // namespace

std::vector<double> attributeShortfall(Backend& backend, const Portfolio& portfolio, const Market& market,
                                       const ScenarioSet& scenarios, const PnlMatrix& pnl,
                                       const std::optional<std::uint32_t> account)
{
    validate(portfolio, market);
    if (pnl.scenarioCount() != scenarios.count() || pnl.accountCount() != portfolio.accountCount)
    {
        throw std::invalid_argument("the P&L is not of this portfolio and these scenarios");
    }
    if (account && *account >= portfolio.accountCount)
    {
        throw std::invalid_argument("unknown account");
    }
    const auto isCounted = [&](const Position& position) { return !account || position.account == *account; };

    // One unit of every instrument held, each in an account of its own: profit is proportional to the quantity.
    constexpr auto NONE = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> unitOf(portfolio.instruments.size(), NONE);
    Portfolio units;
    for (const auto& position : portfolio.positions)
    {
        if (isCounted(position) && unitOf[position.instrument] == NONE)
        {
            const std::uint32_t unit = units.accountCount++;
            unitOf[position.instrument] = unit;
            units.instruments.push_back(portfolio.instruments[position.instrument]);
            units.positions.push_back({ unit, unit, 1 });
        }
    }

    std::vector<double> result(portfolio.positions.size(), 0.0);
    if (units.positions.empty())
    {
        return result;
    }
    const auto tail = shortfallScenarios(account ? pnl.account(*account) : bookPnl(pnl));
    std::vector<double> unitPnl(units.accountCount, 0.0);
    for (std::size_t first = 0; first < tail.size(); first += CHUNK)
    {
        const auto chosen = std::span(tail).subspan(first, std::min(CHUNK, tail.size() - first));
        const auto chunk = computePnl(backend, units, market, scenarios.select(chosen));
        for (std::size_t unit = 0; unit < unitPnl.size(); ++unit)
        {
            const auto values = chunk.account(unit);
            unitPnl[unit] = std::accumulate(values.begin(), values.end(), unitPnl[unit]);
        }
    }
    for (std::size_t i = 0; i < result.size(); ++i)
    {
        const auto& position = portfolio.positions[i];
        if (isCounted(position))
        {
            result[i] = -static_cast<double>(position.quantity) * unitPnl[unitOf[position.instrument]] /
                        static_cast<double>(tail.size());
        }
    }
    return result;
}

} // namespace org::limitless::riskeron
