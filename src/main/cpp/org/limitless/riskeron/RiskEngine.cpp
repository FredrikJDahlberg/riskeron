#include "org/limitless/riskeron/RiskEngine.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numeric>
#include <stdexcept>

#include "org/limitless/riskeron/BlackScholes.hpp"
#include "org/limitless/riskeron/detail/Binomial.hpp"

namespace org::limitless::riskeron {

namespace {

void requireOutcomes(const std::span<const double> pnl)
{
    if (pnl.empty())
    {
        throw std::invalid_argument("tail risk needs at least one outcome");
    }
}

std::size_t shortfallCountOf(const std::size_t outcomes)
{
    return (outcomes + 39) / 40;
}

// Leaves out most outcomes that are not among the `count` smallest, which costs less than ranking them all. Empty if it
// cannot tell, and then all of them have to be ranked.
std::vector<double> smallOutcomes(const std::span<const double> pnl, const std::size_t count)
{
    constexpr std::size_t STRIDE = 16;
    constexpr std::size_t WORTHWHILE = 2'000;
    if (pnl.size() < WORTHWHILE)
    {
        return {};
    }
    // A bound that somewhat more than `count` outcomes should be below, from a sample.
    std::vector<double> sample;
    sample.reserve(pnl.size() / STRIDE + 1);
    for (std::size_t i = 0; i < pnl.size(); i += STRIDE)
    {
        sample.push_back(pnl[i]);
    }
    const auto rank = static_cast<std::ptrdiff_t>(count * 3 / 2 / STRIDE + 4);
    std::nth_element(sample.begin(), sample.begin() + rank, sample.end());
    const double bound = sample[static_cast<std::size_t>(rank)];

    std::vector<double> small(pnl.size());
    std::size_t found = 0;
    for (const double outcome : pnl)
    {
        small[found] = outcome;
        found += static_cast<std::size_t>(!(outcome > bound)); // keeps what is not a number
    }
    small.resize(found);
    // With `count` outcomes up to the bound, none above it can be among the smallest.
    if (found < count || std::ranges::any_of(small, [](const double outcome) { return std::isnan(outcome); }))
    {
        return {};
    }
    return small;
}

} // namespace

TailRisk tailRisk(const std::span<const double> pnl)
{
    requireOutcomes(pnl);
    const std::size_t varRank = (pnl.size() + 99) / 100;
    const std::size_t shortfallCount = shortfallCountOf(pnl.size());

    // The smallest outcomes first, up to the larger of the two ranks. Sorted, so the sum has one order.
    std::vector<double> worst(shortfallCount);
    const auto small = smallOutcomes(pnl, shortfallCount);
    const auto candidates = small.empty() ? pnl : std::span<const double>(small);
    std::partial_sort_copy(candidates.begin(), candidates.end(), worst.begin(), worst.end());
    const double sum = std::accumulate(worst.begin(), worst.end(), 0.0);
    return { -worst[varRank - 1], -sum / static_cast<double>(shortfallCount) };
}

LossInterval valueAtRiskInterval(const std::span<const double> pnl)
{
    requireOutcomes(pnl);
    // How many losses exceed the true value at risk is binomial. The k-th largest loss is above it if at least k do.
    constexpr double TAIL = 0.01;
    constexpr double ERROR = 0.025; // on either side
    std::size_t upperRank = 0;      // 0 is none
    std::size_t lowerRank = 0;
    detail::BinomialProbabilities probabilities(pnl.size(), TAIL);
    double cumulative = 0.0;
    for (std::size_t exceeding = 0; exceeding < pnl.size(); ++exceeding)
    {
        cumulative += probabilities.next();
        lowerRank = exceeding + 1;
        if (cumulative <= ERROR)
        {
            upperRank = exceeding + 1;
        }
        if (cumulative >= 1.0 - ERROR)
        {
            break;
        }
    }

    std::vector<double> worst(lowerRank);
    std::partial_sort_copy(pnl.begin(), pnl.end(), worst.begin(), worst.end());
    return { -worst[lowerRank - 1], upperRank != 0 ? -worst[upperRank - 1] : std::numeric_limits<double>::infinity() };
}

std::vector<std::size_t> shortfallScenarios(const std::span<const double> pnl)
{
    requireOutcomes(pnl);
    std::vector<std::size_t> scenarios(pnl.size());
    std::iota(scenarios.begin(), scenarios.end(), std::size_t{ 0 });
    const auto end = scenarios.begin() + static_cast<std::ptrdiff_t>(shortfallCountOf(pnl.size()));
    std::nth_element(scenarios.begin(), end - 1, scenarios.end(), [&](const std::size_t a, const std::size_t b) {
        return pnl[a] != pnl[b] ? pnl[a] < pnl[b] : a < b;
    });
    scenarios.erase(end, scenarios.end());
    std::sort(scenarios.begin(), scenarios.end());
    return scenarios;
}

std::vector<double> bookPnl(const PnlMatrix& pnl)
{
    std::vector<double> book(pnl.scenarioCount(), 0.0);
    for (std::size_t account = 0; account < pnl.accountCount(); ++account)
    {
        const auto accountPnl = pnl.account(account);
        std::transform(book.begin(), book.end(), accountPnl.begin(), book.begin(), std::plus<>());
    }
    return book;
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
    for (std::size_t account = 0; account < portfolio.accountCount; ++account)
    {
        const auto& exposure = accountExposures[account];
        report.accounts.push_back({ tailRisk(pnl.account(account)), exposure });
        report.book.exposure.value += exposure.value;
        report.book.exposure.delta += exposure.delta;
        report.book.exposure.gamma += exposure.gamma;
        report.book.exposure.vega += exposure.vega;
        report.book.exposure.theta += exposure.theta;
    }
    report.book.tail = tailRisk(bookPnl(pnl));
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
