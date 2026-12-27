#include "org/limitless/riskeron/detail/SinglePrecision.hpp"

#include <algorithm>
#include <cmath>

namespace org::limitless::riskeron::detail {

Shocks shocksOf(const ScenarioSet& scenarios)
{
    const std::size_t size = scenarios.underlyingCount() * scenarios.count();
    Shocks shocks{ std::vector<float>(size), std::vector<float>(size), std::vector<float>(size) };
    for (std::size_t underlying = 0; underlying < scenarios.underlyingCount(); ++underlying)
    {
        const auto logReturn = scenarios.spotLogReturn(underlying);
        const auto volatilityFactor = scenarios.volatilityFactor(underlying);
        const std::size_t offset = underlying * scenarios.count();
        for (std::size_t scenario = 0; scenario < scenarios.count(); ++scenario)
        {
            shocks.spotLogReturn[offset + scenario] = static_cast<float>(logReturn[scenario]);
            shocks.spotReturn[offset + scenario] = static_cast<float>(std::expm1(logReturn[scenario]));
            shocks.volatilityFactor[offset + scenario] = static_cast<float>(volatilityFactor[scenario]);
        }
    }
    return shocks;
}

pricing::OptionTerms termsOf(const Instrument& instrument, const UnderlyingMarket& market)
{
    pricing::OptionTerms terms{};
    if (!isOption(instrument.type))
    {
        terms.spot = 1.0f;
        terms.moneyness = -1.0f;
        terms.side = 1.0f;
        terms.forward = 1.0f;
        return terms;
    }
    const double time = std::max(instrument.expiryYears, 0.0);
    const double spot = market.spot / instrument.strike * std::exp(-market.dividendYield * time);
    const double strike = std::exp(-market.rate * time);
    const bool callIsOut = spot <= strike;
    const bool isCall = instrument.type == InstrumentType::Call;
    terms.spot = static_cast<float>(spot);
    terms.strike = static_cast<float>(strike);
    terms.moneyness = static_cast<float>(std::log(spot / strike));
    terms.deviation = static_cast<float>(market.volatility * std::sqrt(time));
    terms.side = callIsOut ? 1.0f : -1.0f;
    terms.forward = isCall == callIsOut ? 0.0f : (isCall ? 1.0f : -1.0f);
    return terms;
}

double scaleOf(const Position& position, const Instrument& instrument, const UnderlyingMarket& market)
{
    double unit = instrument.strike;
    if (instrument.type == InstrumentType::Underlying)
    {
        unit = market.spot;
    }
    else if (instrument.type == InstrumentType::Future)
    {
        unit = instrument.expiryYears > 0.0 ? instrument.price : 0.0;
    }
    return static_cast<double>(position.quantity) * instrument.multiplier * unit;
}

} // namespace org::limitless::riskeron::detail
