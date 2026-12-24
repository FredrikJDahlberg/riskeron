#include "org/limitless/riskeron/EquityExposure.hpp"

#include <cmath>
#include <stdexcept>

#include "org/limitless/riskeron/BlackScholes.hpp"

namespace org::limitless::riskeron {

namespace {

// @param values money in each underlying
EquityExposure summarize(const std::vector<double>& values, const EquityClassification& classification)
{
    EquityExposure result;
    result.sectors.resize(classification.sectorCount);
    result.factors.resize(classification.factorCount, 0.0);
    double largest = 0.0;
    double squares = 0.0;
    for (std::size_t underlying = 0; underlying < values.size(); ++underlying)
    {
        const double value = values[underlying];
        const double size = std::abs(value);
        (value > 0.0 ? result.longValue : result.shortValue) += value;
        auto& sector = result.sectors[classification.sectors[underlying]];
        sector.net += value;
        sector.gross += size;
        for (std::size_t factor = 0; factor < classification.factorCount; ++factor)
        {
            result.factors[factor] += value * classification.loadings[underlying * classification.factorCount + factor];
        }
        squares += size * size;
        if (size > largest)
        {
            largest = size;
            result.largestUnderlying = static_cast<std::uint32_t>(underlying);
        }
    }
    result.net = result.longValue + result.shortValue;
    result.gross = result.longValue - result.shortValue;
    if (result.gross > 0.0)
    {
        result.largestShare = largest / result.gross;
        result.herfindahl = squares / (result.gross * result.gross);
    }
    return result;
}

} // namespace

void validate(const EquityClassification& classification, const std::size_t underlyingCount)
{
    if (classification.sectors.size() != underlyingCount)
    {
        throw std::invalid_argument("every underlying needs a sector");
    }
    for (const auto sector : classification.sectors)
    {
        if (sector >= classification.sectorCount)
        {
            throw std::invalid_argument("unknown sector");
        }
    }
    if (classification.loadings.size() != underlyingCount * classification.factorCount)
    {
        throw std::invalid_argument("every underlying needs a loading on every factor");
    }
    for (const double loading : classification.loadings)
    {
        if (!std::isfinite(loading))
        {
            throw std::invalid_argument("loadings must be finite");
        }
    }
}

EquityReport equityExposures(const Portfolio& portfolio, const Market& market,
                             const EquityClassification& classification)
{
    validate(portfolio, market);
    validate(classification, market.size());

    std::vector<double> unitValues;
    unitValues.reserve(portfolio.instruments.size());
    for (const auto& instrument : portfolio.instruments)
    {
        const auto& underlying = market[instrument.underlying];
        unitValues.push_back(valuate(instrument, underlying).delta * underlying.spot * instrument.multiplier);
    }

    std::vector<std::vector<const Position*>> positionsOf(portfolio.accountCount);
    for (const auto& position : portfolio.positions)
    {
        positionsOf[position.account].push_back(&position);
    }

    EquityReport report;
    report.accounts.reserve(portfolio.accountCount);
    std::vector<double> bookValues(market.size(), 0.0);
    std::vector<double> values;
    for (const auto& positions : positionsOf)
    {
        values.assign(market.size(), 0.0);
        for (const auto* const position : positions)
        {
            const double value = static_cast<double>(position->quantity) * unitValues[position->instrument];
            const auto underlying = portfolio.instruments[position->instrument].underlying;
            values[underlying] += value;
            bookValues[underlying] += value;
        }
        report.accounts.push_back(summarize(values, classification));
    }
    report.book = summarize(bookValues, classification);
    return report;
}

} // namespace org::limitless::riskeron
