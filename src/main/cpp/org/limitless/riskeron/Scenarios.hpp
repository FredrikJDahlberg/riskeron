#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace org::limitless::riskeron {

/** The size of one underlying's shocks over the horizon (one day, unless the caller scales them otherwise). */
struct ShockVolatility
{
    double spot = 0.0;       // standard deviation of the log return of spot
    double volatility = 0.0; // standard deviation of the log change of volatility
};

/**
 * What defines a scenario set: the same definition gives the same scenarios, whatever the number of threads. The last
 * digits may differ between platforms, whose math libraries differ.
 */
struct ScenarioDefinition
{
    std::uint32_t id = 0;
    std::uint64_t seed = 0;
    std::uint32_t count = 0;
    std::vector<ShockVolatility> shocks; // one per underlying
    // Correlation of the factors, row by row: every underlying's spot, then every underlying's volatility. Square, of
    // twice the number of underlyings. Empty means independent factors.
    std::vector<double> correlation;
};

/**
 * Instantaneous, correlated, lognormal shocks to spot and volatility. Rates and time do not move. Stored one underlying
 * after another, each with its scenarios adjacent, so a backend walks the scenarios of an instrument in order.
 */
class ScenarioSet
{
  public:
    /** @throws std::invalid_argument for a definition with bad numbers or a correlation that is not positive definite
     */
    explicit ScenarioSet(const ScenarioDefinition& definition);

    /**
     * Scenarios given outright, such as the daily returns of the last two years or a stress test.
     *
     * @param spotReturns       shocked spot / spot - 1, one underlying after another, each with its scenarios adjacent
     * @param volatilityFactors shocked volatility / volatility, laid out alike; empty leaves volatility alone
     * @throws std::invalid_argument for a return of -1 or less, a negative factor, or sizes that do not fit
     */
    [[nodiscard]] static ScenarioSet fromReturns(std::uint32_t id, std::size_t underlyingCount,
                                                 std::span<const double> spotReturns,
                                                 std::span<const double> volatilityFactors = {});

    /**
     * Some of these scenarios, in the order asked for, with exactly the same shocks. Their id is 0.
     *
     * @throws std::invalid_argument for no scenarios or an unknown one
     */
    [[nodiscard]] ScenarioSet select(std::span<const std::size_t> chosen) const;

    [[nodiscard]] std::uint32_t id() const noexcept
    {
        return m_id;
    }

    [[nodiscard]] std::size_t count() const noexcept
    {
        return m_count;
    }

    [[nodiscard]] std::size_t underlyingCount() const noexcept
    {
        return m_underlyingCount;
    }

    /** ln(shocked spot / spot), one per scenario. */
    [[nodiscard]] std::span<const double> spotLogReturn(const std::size_t underlying) const
    {
        return row(m_spotLogReturn, underlying);
    }

    /** Shocked volatility / volatility, one per scenario. */
    [[nodiscard]] std::span<const double> volatilityFactor(const std::size_t underlying) const
    {
        return row(m_volatilityFactor, underlying);
    }

  private:
    ScenarioSet() = default;

    [[nodiscard]] std::span<const double> row(const std::vector<double>& values, const std::size_t underlying) const
    {
        return std::span(values).subspan(underlying * m_count, m_count);
    }

    std::uint32_t m_id = 0;
    std::size_t m_count = 0;
    std::size_t m_underlyingCount = 0;
    std::vector<double> m_spotLogReturn;
    std::vector<double> m_volatilityFactor;
};

} // namespace org::limitless::riskeron
