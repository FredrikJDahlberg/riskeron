#pragma once

#include <cstddef>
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

/** Bounds of a loss. The upper one is infinite if there are too few outcomes to give any. */
struct LossInterval
{
    double lower = 0.0;
    double upper = 0.0;
};

/**
 * Where the 99 % value at risk would lie with endless scenarios, with a confidence of at least 95 %. The bounds are
 * losses among the outcomes, such as the 81st and the 121st largest of 10,000, and assume nothing of how losses are
 * distributed. Fewer than 368 outcomes give no upper bound.
 *
 * This is the error of sampling alone: it says nothing of whether the model is right. The outcomes have to be
 * independent, which simulated ones are and those of past days only roughly.
 *
 * @throws std::invalid_argument without outcomes
 */
[[nodiscard]] LossInterval valueAtRiskInterval(std::span<const double> pnl);

/**
 * The outcomes whose mean loss is the expected shortfall of tailRisk(), as ascending indices. Of equal outcomes the
 * first ones count.
 *
 * @throws std::invalid_argument without outcomes
 */
[[nodiscard]] std::vector<std::size_t> shortfallScenarios(std::span<const double> pnl);

/** The profit of all accounts together in each scenario. */
[[nodiscard]] std::vector<double> bookPnl(const PnlMatrix& pnl);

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
