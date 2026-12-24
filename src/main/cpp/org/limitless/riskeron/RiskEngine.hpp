#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "org/limitless/riskeron/Backend.hpp"

namespace org::limitless::riskeron {

/** Losses are positive. A negative figure means that even the tail makes a profit. */
struct TailRisk
{
    double valueAtRisk99 = 0.0;
    double expectedShortfall975 = 0.0;
};

/** Sums over positions, in money, so that underlyings with different prices can be added. */
struct Exposure
{
    double value = 0.0;
    double delta = 0.0; // value of the equivalent position in the underlyings
    double gamma = 0.0; // change of delta when every spot rises 1 %
    double vega = 0.0;  // per volatility point (0.01)
    double theta = 0.0; // per calendar day, of 365
};

struct AccountRisk
{
    TailRisk tail;
    Exposure exposure;
};

struct RiskReport
{
    std::uint32_t scenarioSetId = 0;
    std::string backend;
    std::vector<AccountRisk> accounts;
    AccountRisk book; // all accounts together
};

/**
 * 99 % value at risk and 97.5 % expected shortfall of equally likely outcomes. With n of them, the first is the k-th
 * largest loss, k = n / 100, and the second the mean of the n / 40 largest, both rounded up.
 *
 * @throws std::invalid_argument without outcomes
 */
[[nodiscard]] TailRisk tailRisk(std::span<const double> pnl);

/** Value and Greeks of each account, in double precision. */
[[nodiscard]] std::vector<Exposure> exposures(const Portfolio& portfolio, const Market& market);

/**
 * Validates the inputs and revalues the portfolio with the backend.
 *
 * @throws std::invalid_argument for unusable inputs
 */
[[nodiscard]] PnlMatrix computePnl(Backend& backend, const Portfolio& portfolio, const Market& market,
                                   const ScenarioSet& scenarios);

/** Sums up each account and the book from what computePnl() gave for them. Leaves out the set's id and the backend. */
[[nodiscard]] RiskReport summarize(const PnlMatrix& pnl, const Portfolio& portfolio, const Market& market);

/**
 * Validates the inputs, revalues the portfolio with the backend, and sums up each account and the book.
 *
 * @throws std::invalid_argument for unusable inputs
 */
[[nodiscard]] RiskReport computeRisk(Backend& backend, const Portfolio& portfolio, const Market& market,
                                     const ScenarioSet& scenarios);

} // namespace org::limitless::riskeron
