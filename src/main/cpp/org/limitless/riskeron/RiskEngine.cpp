#include "org/limitless/riskeron/RiskEngine.hpp"

#include <algorithm>
#include <functional>
#include <numeric>
#include <stdexcept>

#include "org/limitless/riskeron/BlackScholes.hpp"

namespace org::limitless::riskeron {

TailRisk tailRisk(const std::span<const double> pnl)
{
    if (pnl.empty())
    {
        throw std::invalid_argument("tail risk needs at least one outcome");
    }
    const std::size_t varRank = (pnl.size() + 99) / 100;
    const std::size_t shortfallCount = (pnl.size() + 39) / 40;

    // The smallest outcomes first, up to the larger of the two ranks. Sorted, so the sum has one order.
    std::vector<double> worst(shortfallCount);
    std::partial_sort_copy(pnl.begin(), pnl.end(), worst.begin(), worst.end());
    const double sum = std::accumulate(worst.begin(), worst.end(), 0.0);
    return { -worst[varRank - 1], -sum / static_cast<double>(shortfallCount) };
}

std::vector<Exposure> exposures(const Portfolio& portfolio, const Market& market)
{
    std::vector<Valuation> units(portfolio.instruments.size());
    std::transform(portfolio.instruments.begin(), portfolio.instruments.end(), units.begin(),
                   [&](const Instrument& instrument) { return valuate(instrument, market[instrument.underlying]); });

    std::vector<Exposure> result(portfolio.accountCount);
    for (const auto& position : portfolio.positions)
    {
        const auto& instrument = portfolio.instruments[position.instrument];
        const auto& unit = units[position.instrument];
        const double spot = market[instrument.underlying].spot;
        const double size = static_cast<double>(position.quantity) * instrument.multiplier;
        auto& total = result[position.account];
        total.value += size * unit.value;
        total.delta += size * unit.delta * spot;
        total.gamma += size * unit.gamma * spot * spot * 0.01;
        total.vega += size * unit.vega * 0.01;
        total.theta += size * unit.theta / 365.0;
    }
    return result;
}

PnlMatrix computePnl(Backend& backend, const Portfolio& portfolio, const Market& market, const ScenarioSet& scenarios)
{
    validate(portfolio, market);
    if (scenarios.underlyingCount() != market.size())
    {
        throw std::invalid_argument("the scenario set and the market have different underlyings");
    }

    return backend.computePnl(portfolio, market, scenarios);
}

RiskReport summarize(const PnlMatrix& pnl, const Portfolio& portfolio, const Market& market)
{
    const auto accountExposures = exposures(portfolio, market);

    RiskReport report;
    report.accounts.reserve(portfolio.accountCount);
    std::vector<double> bookPnl(pnl.scenarioCount(), 0.0);
    for (std::size_t account = 0; account < portfolio.accountCount; ++account)
    {
        const auto accountPnl = pnl.account(account);
        const auto& exposure = accountExposures[account];
        report.accounts.push_back({ tailRisk(accountPnl), exposure });
        std::transform(bookPnl.begin(), bookPnl.end(), accountPnl.begin(), bookPnl.begin(), std::plus<>());
        report.book.exposure.value += exposure.value;
        report.book.exposure.delta += exposure.delta;
        report.book.exposure.gamma += exposure.gamma;
        report.book.exposure.vega += exposure.vega;
        report.book.exposure.theta += exposure.theta;
    }
    report.book.tail = tailRisk(bookPnl);
    return report;
}

RiskReport computeRisk(Backend& backend, const Portfolio& portfolio, const Market& market, const ScenarioSet& scenarios)
{
    auto report = summarize(computePnl(backend, portfolio, market, scenarios), portfolio, market);
    report.scenarioSetId = scenarios.id();
    report.backend = backend.name();
    return report;
}

} // namespace org::limitless::riskeron
