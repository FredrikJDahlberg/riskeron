#include "org/limitless/riskeron/SyntheticPortfolio.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "org/limitless/riskeron/Random.hpp"

namespace org::limitless::riskeron {

namespace {

// A uniform number in [0, 1). Unlike those of <random>, it is the same with every standard library.
class Uniform
{
  public:
    explicit Uniform(const std::uint64_t seed) : m_seed(seed)
    {}

    double next()
    {
        const auto bits =
            philox({ static_cast<std::uint32_t>(m_index), static_cast<std::uint32_t>(m_index >> 32), 0, 1 },
                   { static_cast<std::uint32_t>(m_seed), static_cast<std::uint32_t>(m_seed >> 32) });
        ++m_index;
        return bits[0] * 0x1p-32;
    }

    double between(const double low, const double high)
    {
        return low + (high - low) * next();
    }

    std::uint32_t below(const std::uint32_t limit)
    {
        return static_cast<std::uint32_t>(next() * limit);
    }

  private:
    std::uint64_t m_seed;
    std::uint64_t m_index = 0;
};

} // namespace

SyntheticInputs syntheticInputs(const SyntheticSize& size, const std::uint64_t seed)
{
    if (size.underlyings == 0 || size.instruments < size.underlyings ||
        size.instruments - size.underlyings < size.futures)
    {
        throw std::invalid_argument("needs an underlying, and at least as many instruments as underlyings and futures");
    }
    Uniform uniform(seed);
    SyntheticInputs inputs;

    for (std::uint32_t i = 0; i < size.underlyings; ++i)
    {
        const double volatility = uniform.between(0.12, 0.60);
        inputs.market.push_back({ .spot = std::round(100.0 * std::exp(uniform.between(2.5, 6.5))) / 100.0,
                                  .volatility = volatility,
                                  .rate = 0.03,
                                  .dividendYield = uniform.between(0.0, 0.03) });
        inputs.scenarios.shocks.push_back({ .spot = volatility / std::sqrt(252.0), .volatility = 0.05 });
        inputs.portfolio.instruments.push_back({ .type = InstrumentType::Underlying, .underlying = i });
    }

    constexpr double EXPIRIES[] = { 1.0 / 365, 7.0 / 365, 30.0 / 365, 91.0 / 365, 182.0 / 365, 1.0, 2.0 };
    while (inputs.portfolio.instruments.size() < size.instruments - size.futures)
    {
        const std::uint32_t underlying = uniform.below(size.underlyings);
        const auto& market = inputs.market[underlying];
        const double expiry = EXPIRIES[uniform.below(std::size(EXPIRIES))];
        // Strikes within about 2.5 standard deviations of spot, as listed options mostly are.
        const double strike =
            market.spot * std::exp(uniform.between(-2.5, 2.5) * market.volatility * std::sqrt(expiry));
        inputs.portfolio.instruments.push_back(
            { .type = uniform.next() < 0.5 ? InstrumentType::Call : InstrumentType::Put,
              .underlying = underlying,
              .strike = std::max(0.01, std::round(100.0 * strike) / 100.0),
              .expiryYears = expiry,
              .multiplier = 100.0 });
    }

    for (std::uint32_t i = 0; i < size.futures; ++i)
    {
        const std::uint32_t underlying = i % size.underlyings;
        const auto& market = inputs.market[underlying];
        const double expiry = EXPIRIES[2 + i / size.underlyings % 3];
        const double price = market.spot * std::exp((market.rate - market.dividendYield) * expiry);
        inputs.portfolio.instruments.push_back({ .type = InstrumentType::Future,
                                                 .underlying = underlying,
                                                 .expiryYears = expiry,
                                                 .multiplier = 100.0,
                                                 .price = std::round(100.0 * price) / 100.0 });
    }

    inputs.portfolio.accountCount = size.accounts;
    for (std::uint32_t account = 0; account < size.accounts; ++account)
    {
        for (std::uint32_t i = 0; i < size.positionsPerAccount; ++i)
        {
            const std::uint32_t instrument = uniform.below(size.instruments);
            const std::int64_t lots = 1 + uniform.below(100);
            const std::int64_t quantity = instrument < size.underlyings ? 100 * lots : lots;
            inputs.portfolio.positions.push_back({ account, instrument, uniform.next() < 0.5 ? -quantity : quantity });
        }
    }

    // Spots move together, volatilities too, and the two in opposite directions.
    inputs.scenarios.id = 1;
    inputs.scenarios.seed = seed;
    inputs.scenarios.count = size.scenarios;
    const std::size_t factors = 2 * std::size_t{ size.underlyings };
    inputs.scenarios.correlation.resize(factors * factors);
    for (std::size_t i = 0; i < factors; ++i)
    {
        for (std::size_t j = 0; j < factors; ++j)
        {
            const bool sameKind = (i < size.underlyings) == (j < size.underlyings);
            inputs.scenarios.correlation[i * factors + j] = i == j ? 1.0 : (sameKind ? 0.5 : -0.35);
        }
    }
    return inputs;
}

} // namespace org::limitless::riskeron
