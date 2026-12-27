#include "org/limitless/riskeron/Backtest.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/detail/Binomial.hpp"

namespace org::limitless::riskeron {

BacktestResult backtest(const std::span<const BacktestDay> days)
{
    if (days.empty())
    {
        throw std::invalid_argument("a backtest needs at least one day");
    }
    constexpr double TAIL = 0.01;
    BacktestResult result;
    result.days = days.size();
    result.expectedBreaches = TAIL * static_cast<double>(days.size());
    for (std::size_t day = 0; day < days.size(); ++day)
    {
        if (!std::isfinite(days[day].valueAtRisk99) || !std::isfinite(days[day].pnl))
        {
            throw std::invalid_argument("value at risk and profit must be finite");
        }
        if (-days[day].pnl > days[day].valueAtRisk99)
        {
            result.breaches.push_back(day);
        }
    }

    // Each tail is added up by itself: one less the other would lose the digits of a small one.
    detail::BinomialProbabilities probabilities(days.size(), TAIL);
    double fewer = 0.0;
    double same = 0.0;
    double more = 0.0;
    for (std::size_t count = 0; count <= days.size(); ++count)
    {
        const double probability = probabilities.next();
        (count < result.breaches.size() ? fewer : count == result.breaches.size() ? same : more) += probability;
    }
    result.probabilityOfAsMany = same + more;
    result.probabilityOfAsFew = fewer + same;
    result.zone = more <= 0.0001 ? BacktestZone::Red : more <= 0.05 ? BacktestZone::Yellow : BacktestZone::Green;
    return result;
}

BacktestReport backtest(Backend& backend, const Portfolio& portfolio, const std::span<const Market> history,
                        const std::size_t firstDay, const ScenarioSource& scenariosOf)
{
    if (history.size() < 2 || firstDay > history.size() - 2)
    {
        throw std::invalid_argument("a backtest needs a day after the first");
    }
    if (std::ranges::any_of(portfolio.instruments,
                            [](const Instrument& instrument) { return instrument.type == InstrumentType::Future; }))
    {
        throw std::invalid_argument("a backtest cannot have futures, whose own prices the history lacks");
    }
    for (const auto& market : history)
    {
        if (market.size() != history.front().size())
        {
            throw std::invalid_argument("every day must have the same underlyings");
        }
        validate(portfolio, market);
    }

    std::vector<std::vector<BacktestDay>> accounts(portfolio.accountCount);
    std::vector<BacktestDay> book;
    auto today = exposures(portfolio, history[firstDay]);
    for (std::size_t day = firstDay; day + 1 < history.size(); ++day)
    {
        const auto pnl = computePnl(backend, portfolio, history[day], scenariosOf(history.first(day + 1)));
        auto tomorrow = exposures(portfolio, history[day + 1]);
        double bookProfit = 0.0;
        for (std::size_t account = 0; account < accounts.size(); ++account)
        {
            const double profit = tomorrow[account].value - today[account].value;
            accounts[account].push_back({ tailRisk(pnl.account(account)).valueAtRisk99, profit });
            bookProfit += profit;
        }
        book.push_back({ tailRisk(bookPnl(pnl)).valueAtRisk99, bookProfit });
        today = std::move(tomorrow);
    }

    BacktestReport report;
    report.accounts.reserve(accounts.size());
    for (const auto& days : accounts)
    {
        report.accounts.push_back(backtest(days));
    }
    report.book = backtest(book);
    return report;
}

ScenarioSet pastMoves(const std::span<const Market> markets)
{
    if (markets.size() < 2)
    {
        throw std::invalid_argument("moves need at least two markets");
    }
    const std::size_t underlyingCount = markets.front().size();
    std::vector<double> returns;
    std::vector<double> volatilityFactors;
    returns.reserve(underlyingCount * (markets.size() - 1));
    volatilityFactors.reserve(returns.capacity());
    for (const auto& market : markets)
    {
        if (market.size() != underlyingCount)
        {
            throw std::invalid_argument("every day must have the same underlyings");
        }
    }
    for (std::size_t underlying = 0; underlying < underlyingCount; ++underlying)
    {
        for (std::size_t day = 1; day < markets.size(); ++day)
        {
            const auto& before = markets[day - 1][underlying];
            const auto& after = markets[day][underlying];
            returns.push_back(after.spot / before.spot - 1.0);
            // Without volatility on either day there is no move of it.
            const bool isUnmoved = after.volatility == before.volatility;
            volatilityFactors.push_back(isUnmoved ? 1.0 : after.volatility / before.volatility);
        }
    }
    return ScenarioSet::fromReturns(0, underlyingCount, returns, volatilityFactors);
}

} // namespace org::limitless::riskeron
