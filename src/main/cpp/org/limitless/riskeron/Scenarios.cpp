#include "org/limitless/riskeron/Scenarios.hpp"

#include <cmath>
#include <stdexcept>

#include "org/limitless/riskeron/Random.hpp"

namespace org::limitless::riskeron {

namespace {

// The lower triangular factor L of the correlation, L * L^T, row by row. Empty for independent factors.
std::vector<double> choleskyOf(const std::vector<double>& correlation, const std::size_t size)
{
    if (correlation.empty())
    {
        return {};
    }
    if (correlation.size() != size * size)
    {
        throw std::invalid_argument("correlation must be square, of twice the number of underlyings");
    }
    for (std::size_t i = 0; i < size; ++i)
    {
        for (std::size_t j = 0; j <= i; ++j)
        {
            const double value = correlation[i * size + j];
            const bool valid = i == j ? value == 1.0 : std::abs(value) <= 1.0 && value == correlation[j * size + i];
            if (!valid)
            {
                throw std::invalid_argument("correlation must be symmetric, with 1 on the diagonal");
            }
        }
    }
    std::vector<double> factor(size * size, 0.0);
    for (std::size_t i = 0; i < size; ++i)
    {
        for (std::size_t j = 0; j <= i; ++j)
        {
            double sum = correlation[i * size + j];
            for (std::size_t k = 0; k < j; ++k)
            {
                sum -= factor[i * size + k] * factor[j * size + k];
            }
            if (i != j)
            {
                factor[i * size + j] = sum / factor[j * size + j];
            }
            else if (sum > 1e-12)
            {
                factor[i * size + i] = std::sqrt(sum);
            }
            else
            {
                throw std::invalid_argument("correlation is not positive definite");
            }
        }
    }
    return factor;
}

} // namespace

ScenarioSet::ScenarioSet(const ScenarioDefinition& definition) :
  m_id(definition.id),
  m_count(definition.count),
  m_underlyingCount(definition.shocks.size())
{
    if (m_count == 0)
    {
        throw std::invalid_argument("a scenario set needs at least one scenario");
    }
    for (const auto& shock : definition.shocks)
    {
        if (!std::isfinite(shock.spot) || shock.spot < 0.0 || !std::isfinite(shock.volatility) ||
            shock.volatility < 0.0)
        {
            throw std::invalid_argument("shock volatilities must be finite and not negative");
        }
    }

    const std::size_t factorCount = 2 * m_underlyingCount;
    const auto cholesky = choleskyOf(definition.correlation, factorCount);

    // Independent normals, one factor after another. Each generator stream gives a pair of factors.
    std::vector<double> normals(factorCount * m_count);
    for (std::size_t factor = 0; factor < factorCount; factor += 2)
    {
        for (std::size_t scenario = 0; scenario < m_count; ++scenario)
        {
            const auto [first, second] = normalPair(definition.seed, static_cast<std::uint32_t>(factor / 2), scenario);
            normals[factor * m_count + scenario] = first;
            normals[(factor + 1) * m_count + scenario] = second;
        }
    }

    std::vector<double> factorValues(m_count);
    const auto correlate = [&](const std::size_t factor) {
        const double* const own = normals.data() + factor * m_count;
        if (cholesky.empty())
        {
            factorValues.assign(own, own + m_count);
            return;
        }
        factorValues.assign(m_count, 0.0);
        for (std::size_t source = 0; source <= factor; ++source)
        {
            const double weight = cholesky[factor * factorCount + source];
            const double* const values = normals.data() + source * m_count;
            for (std::size_t scenario = 0; scenario < m_count; ++scenario)
            {
                factorValues[scenario] += weight * values[scenario];
            }
        }
    };

    m_spotLogReturn.resize(m_underlyingCount * m_count);
    m_volatilityFactor.resize(m_underlyingCount * m_count);
    for (std::size_t underlying = 0; underlying < m_underlyingCount; ++underlying)
    {
        const auto& shock = definition.shocks[underlying];
        correlate(underlying);
        for (std::size_t scenario = 0; scenario < m_count; ++scenario)
        {
            m_spotLogReturn[underlying * m_count + scenario] = shock.spot * factorValues[scenario];
        }
        correlate(m_underlyingCount + underlying);
        for (std::size_t scenario = 0; scenario < m_count; ++scenario)
        {
            m_volatilityFactor[underlying * m_count + scenario] = std::exp(shock.volatility * factorValues[scenario]);
        }
    }
}

ScenarioSet ScenarioSet::fromReturns(const std::uint32_t id, const std::size_t underlyingCount,
                                     const std::span<const double> spotReturns,
                                     const std::span<const double> volatilityFactors)
{
    if (underlyingCount == 0 || spotReturns.empty() || spotReturns.size() % underlyingCount != 0)
    {
        throw std::invalid_argument("returns must be the same number, at least one, for every underlying");
    }
    if (!volatilityFactors.empty() && volatilityFactors.size() != spotReturns.size())
    {
        throw std::invalid_argument("there must be as many volatility factors as returns");
    }
    ScenarioSet result;
    result.m_id = id;
    result.m_underlyingCount = underlyingCount;
    result.m_count = spotReturns.size() / underlyingCount;
    result.m_spotLogReturn.reserve(spotReturns.size());
    for (const double value : spotReturns)
    {
        if (!std::isfinite(value) || value <= -1.0)
        {
            throw std::invalid_argument("a return must be finite and above -1");
        }
        result.m_spotLogReturn.push_back(std::log1p(value));
    }
    for (const double factor : volatilityFactors)
    {
        if (!std::isfinite(factor) || factor < 0.0)
        {
            throw std::invalid_argument("a volatility factor must be finite and not negative");
        }
    }
    result.m_volatilityFactor.assign(volatilityFactors.begin(), volatilityFactors.end());
    result.m_volatilityFactor.resize(spotReturns.size(), 1.0);
    return result;
}

ScenarioSet ScenarioSet::select(const std::span<const std::size_t> chosen) const
{
    if (chosen.empty())
    {
        throw std::invalid_argument("a scenario set needs at least one scenario");
    }
    for (const std::size_t scenario : chosen)
    {
        if (scenario >= m_count)
        {
            throw std::invalid_argument("unknown scenario");
        }
    }
    ScenarioSet result;
    result.m_count = chosen.size();
    result.m_underlyingCount = m_underlyingCount;
    result.m_spotLogReturn.reserve(m_underlyingCount * chosen.size());
    result.m_volatilityFactor.reserve(m_underlyingCount * chosen.size());
    for (std::size_t underlying = 0; underlying < m_underlyingCount; ++underlying)
    {
        const auto logReturn = spotLogReturn(underlying);
        const auto factor = volatilityFactor(underlying);
        for (const std::size_t scenario : chosen)
        {
            result.m_spotLogReturn.push_back(logReturn[scenario]);
            result.m_volatilityFactor.push_back(factor[scenario]);
        }
    }
    return result;
}

} // namespace org::limitless::riskeron
