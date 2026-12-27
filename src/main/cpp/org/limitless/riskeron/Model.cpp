#include "org/limitless/riskeron/Model.hpp"

#include <cmath>
#include <stdexcept>
#include <string>

namespace org::limitless::riskeron {

namespace {

void require(const bool condition, const char* what, const std::size_t index)
{
    if (!condition)
    {
        throw std::invalid_argument(std::string(what) + " at index " + std::to_string(index));
    }
}

} // namespace

void validate(const Portfolio& portfolio, const Market& market)
{
    for (std::size_t i = 0; i < market.size(); ++i)
    {
        const auto& row = market[i];
        require(std::isfinite(row.spot) && row.spot > 0.0, "spot must be positive", i);
        require(std::isfinite(row.volatility) && row.volatility >= 0.0, "volatility must not be negative", i);
        require(std::isfinite(row.rate) && std::isfinite(row.dividendYield), "rate and yield must be finite", i);
    }
    for (std::size_t i = 0; i < portfolio.instruments.size(); ++i)
    {
        const auto& instrument = portfolio.instruments[i];
        require(instrument.underlying < market.size(), "unknown underlying", i);
        require(std::isfinite(instrument.multiplier) && instrument.multiplier > 0.0, "multiplier must be positive", i);
        if (instrument.type == InstrumentType::Underlying)
        {
            continue;
        }
        require(std::isfinite(instrument.expiryYears), "expiry must be finite", i);
        if (instrument.type == InstrumentType::Future)
        {
            require(std::isfinite(instrument.price) && instrument.price > 0.0, "a future's price must be positive", i);
            continue;
        }
        require(isOption(instrument.type), "unknown instrument type", i);
        require(std::isfinite(instrument.strike) && instrument.strike > 0.0, "strike must be positive", i);
    }
    for (std::size_t i = 0; i < portfolio.positions.size(); ++i)
    {
        const auto& position = portfolio.positions[i];
        require(position.account < portfolio.accountCount, "unknown account", i);
        require(position.instrument < portfolio.instruments.size(), "unknown instrument", i);
    }
}

} // namespace org::limitless::riskeron
