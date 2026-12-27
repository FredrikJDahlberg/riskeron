#include "org/limitless/riskeron/ReferenceBackend.hpp"

#include <cmath>

#include "org/limitless/riskeron/BlackScholes.hpp"

namespace org::limitless::riskeron {

PnlMatrix ReferenceBackend::computePnl(const Portfolio& portfolio, const Market& market, const ScenarioSet& scenarios)
{
    PnlMatrix result(portfolio.accountCount, scenarios.count());

    std::vector<std::vector<Position>> positionsOf(portfolio.instruments.size());
    for (const auto& position : portfolio.positions)
    {
        positionsOf[position.instrument].push_back(position);
    }

    for (std::size_t index = 0; index < portfolio.instruments.size(); ++index)
    {
        if (positionsOf[index].empty())
        {
            continue;
        }
        const auto& instrument = portfolio.instruments[index];
        const auto& base = market[instrument.underlying];
        const auto logReturn = scenarios.spotLogReturn(instrument.underlying);
        const auto volatilityFactor = scenarios.volatilityFactor(instrument.underlying);
        const double basePrice = price(instrument, base);
        // What a future makes does not show in what it is worth.
        const bool isFuture = instrument.type == InstrumentType::Future;
        const double futurePrice = isFuture && instrument.expiryYears > 0.0 ? instrument.price : 0.0;
        for (std::size_t scenario = 0; scenario < scenarios.count(); ++scenario)
        {
            auto shocked = base;
            shocked.spot *= std::exp(logReturn[scenario]);
            shocked.volatility *= volatilityFactor[scenario];
            const double gain =
                isFuture ? futurePrice * std::expm1(logReturn[scenario]) : price(instrument, shocked) - basePrice;
            const double unitPnl = gain * instrument.multiplier;
            for (const auto& position : positionsOf[index])
            {
                result.account(position.account)[scenario] += static_cast<double>(position.quantity) * unitPnl;
            }
        }
    }
    return result;
}

} // namespace org::limitless::riskeron
