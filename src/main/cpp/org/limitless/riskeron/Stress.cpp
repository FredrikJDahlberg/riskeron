#include "org/limitless/riskeron/Stress.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <utility>

#include "org/limitless/riskeron/Scenarios.hpp"

namespace org::limitless::riskeron {

StressTest uniformStress(std::string name, const std::size_t underlyingCount, const StressShock& shock)
{
    return { std::move(name), std::vector(underlyingCount, shock) };
}

StressTest sectorStress(std::string name, const EquityClassification& classification,
                        const std::span<const StressShock> shocks)
{
    validate(classification, classification.sectors.size());
    if (shocks.size() != classification.sectorCount)
    {
        throw std::invalid_argument("a sector stress needs a shock for every sector");
    }
    StressTest test{ std::move(name), {} };
    test.shocks.reserve(classification.sectors.size());
    for (const auto sector : classification.sectors)
    {
        test.shocks.push_back(shocks[sector]);
    }
    return test;
}

StressTest factorStress(std::string name, const EquityClassification& classification,
                        const std::span<const double> factorReturns, const double volatilityFactor)
{
    validate(classification, classification.sectors.size());
    if (factorReturns.size() != classification.factorCount)
    {
        throw std::invalid_argument("a factor stress needs a return for every factor");
    }
    for (const double value : factorReturns)
    {
        if (!std::isfinite(value) || value <= -1.0)
        {
            throw std::invalid_argument("a factor return must be finite and above -1");
        }
    }
    StressTest test{ std::move(name), {} };
    test.shocks.reserve(classification.sectors.size());
    for (std::size_t underlying = 0; underlying < classification.sectors.size(); ++underlying)
    {
        double logReturn = 0.0;
        for (std::size_t factor = 0; factor < factorReturns.size(); ++factor)
        {
            logReturn += classification.loadings[underlying * classification.factorCount + factor] *
                         std::log1p(factorReturns[factor]);
        }
        test.shocks.push_back({ std::expm1(logReturn), volatilityFactor });
    }
    return test;
}

StressReport computeStress(Backend& backend, const Portfolio& portfolio, const Market& market,
                           const std::span<const StressTest> tests)
{
    validate(portfolio, market);
    std::vector<double> returns(market.size() * tests.size());
    std::vector<double> volatilityFactors(returns.size());
    std::vector<std::string> names;
    names.reserve(tests.size());
    for (std::size_t index = 0; index < tests.size(); ++index)
    {
        const auto& test = tests[index];
        if (test.shocks.size() != market.size())
        {
            throw std::invalid_argument("stress test " + test.name + " needs a shock for every underlying");
        }
        names.push_back(test.name);
        for (std::size_t underlying = 0; underlying < market.size(); ++underlying)
        {
            returns[underlying * tests.size() + index] = test.shocks[underlying].spotReturn;
            volatilityFactors[underlying * tests.size() + index] = test.shocks[underlying].volatilityFactor;
        }
    }

    const auto scenarios = ScenarioSet::fromReturns(0, market.size(), returns, volatilityFactors);
    StressReport report{ std::move(names), backend.computePnl(portfolio, market, scenarios),
                         std::vector<double>(tests.size(), 0.0) };
    for (std::size_t account = 0; account < portfolio.accountCount; ++account)
    {
        const auto pnl = std::as_const(report.accounts).account(account);
        std::transform(report.book.begin(), report.book.end(), pnl.begin(), report.book.begin(), std::plus<>());
    }
    return report;
}

} // namespace org::limitless::riskeron
