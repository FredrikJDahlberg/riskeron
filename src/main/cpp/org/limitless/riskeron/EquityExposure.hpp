#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "org/limitless/riskeron/Model.hpp"

namespace org::limitless::riskeron {

/** What groups the underlyings of an equity portfolio: a sector each, and how strongly each follows some factors. */
struct EquityClassification
{
    std::uint32_t sectorCount = 0;
    std::vector<std::uint32_t> sectors; // one per underlying, 0 to sectorCount - 1
    std::size_t factorCount = 0;
    // Row by row, factorCount per underlying: its return for a factor return of 1. Beta is the loading on the market.
    std::vector<double> loadings;
};

/** @throws std::invalid_argument unless it describes every one of the underlyings */
void validate(const EquityClassification& classification, std::size_t underlyingCount);

struct SectorExposure
{
    double net = 0.0;
    double gross = 0.0;
};

/**
 * In money, of the equivalent position in each underlying: a stock counts with its value, an option with its delta.
 * Everything held in one underlying is netted first, so a hedged option adds little to gross.
 */
struct EquityExposure
{
    double longValue = 0.0;
    double shortValue = 0.0; // negative
    double net = 0.0;
    double gross = 0.0;
    std::vector<SectorExposure> sectors;
    std::vector<double> factors; // profit for a factor return of 1, to first order

    // Concentration, by share of gross. All 0 when gross is.
    std::uint32_t largestUnderlying = 0; // the first, of equals
    double largestShare = 0.0;
    double herfindahl = 0.0; // sum of the squared shares: 1 for a single name, 1 / n for n equal ones
};

struct EquityReport
{
    std::vector<EquityExposure> accounts;
    EquityExposure book; // accounts netted against each other
};

/** @throws std::invalid_argument for unusable inputs */
[[nodiscard]] EquityReport equityExposures(const Portfolio& portfolio, const Market& market,
                                           const EquityClassification& classification);

} // namespace org::limitless::riskeron
