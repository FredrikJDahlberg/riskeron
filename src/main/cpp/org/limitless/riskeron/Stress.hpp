#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "org/limitless/riskeron/Backend.hpp"
#include "org/limitless/riskeron/EquityExposure.hpp"
#include "org/limitless/riskeron/Model.hpp"

namespace org::limitless::riskeron {

/** A move of one underlying, at once. */
struct StressShock
{
    double spotReturn = 0.0;       // -0.2 is a fall of 20 %; above -1
    double volatilityFactor = 1.0; // 1.5 is a rise of volatility by half
};

/** A named "what if", with a shock for every underlying. */
struct StressTest
{
    std::string name;
    std::vector<StressShock> shocks;
};

/** Every underlying moves alike. */
[[nodiscard]] StressTest uniformStress(std::string name, std::size_t underlyingCount, const StressShock& shock);

/**
 * Every underlying moves as its sector does.
 *
 * @param shocks one per sector
 * @throws std::invalid_argument if there are not as many as sectors
 */
[[nodiscard]] StressTest sectorStress(std::string name, const EquityClassification& classification,
                                      std::span<const StressShock> shocks);

/**
 * Every underlying moves by its loadings. Log returns are what is scaled and added, so that a beta of 2 makes a market
 * fall of 60 % one of 84 %, and not of 120 %.
 *
 * @param factorReturns    one per factor, above -1
 * @param volatilityFactor of every underlying
 * @throws std::invalid_argument if there are not as many returns as factors, or one is unusable
 */
[[nodiscard]] StressTest factorStress(std::string name, const EquityClassification& classification,
                                      std::span<const double> factorReturns, double volatilityFactor = 1.0);

struct StressReport
{
    std::vector<std::string> names;
    PnlMatrix accounts;       // profit of each account in each test, in the order of names
    std::vector<double> book; // of all accounts together
};

/**
 * Revalues the portfolio in every test, options in full and not by their Greeks.
 *
 * @throws std::invalid_argument for unusable inputs, or without tests
 */
[[nodiscard]] StressReport computeStress(Backend& backend, const Portfolio& portfolio, const Market& market,
                                         std::span<const StressTest> tests);

} // namespace org::limitless::riskeron
