#pragma once

#include <cstddef>
#include <functional>
#include <span>
#include <vector>

#include "org/limitless/riskeron/Backend.hpp"

namespace org::limitless::riskeron {

/** A 99 % value at risk, and the profit made over the horizon that it was for. */
struct BacktestDay
{
    double valueAtRisk99 = 0.0;
    double pnl = 0.0;
};

/**
 * The Basel committee's zones. Yellow starts where a right model would have as many breaches or fewer with a
 * probability of 95 %, red where it is 99.99 %. For 250 days these are 5 and 10 breaches.
 */
enum class BacktestZone
{
    Green,
    Yellow,
    Red
};

struct BacktestResult
{
    std::size_t days = 0;
    std::vector<std::size_t> breaches; // the days, from 0, that lost more than the value at risk
    double expectedBreaches = 0.0;
    // How likely a right model is to have at least, and at most, this many breaches. A small first figure means that
    // the risk is understated, a small second one that it is overstated. This takes the days to be independent;
    // breaches that come together are a fault too, which these figures do not show.
    double probabilityOfAsMany = 1.0;
    double probabilityOfAsFew = 1.0;
    BacktestZone zone = BacktestZone::Green;
};

/**
 * Judges figures of value at risk by what happened.
 *
 * @throws std::invalid_argument without days, or for a figure that is not finite
 */
[[nodiscard]] BacktestResult backtest(std::span<const BacktestDay> days);

struct BacktestReport
{
    std::vector<BacktestResult> accounts;
    BacktestResult book;
};

/** Makes the scenarios for a day from the markets up to and including it, the last of which is that day's. */
using ScenarioSource = std::function<ScenarioSet(std::span<const Market> past)>;

/**
 * Replays history: computes the value at risk of each day as it would have been then, and compares it with what the
 * portfolio made until the next. The portfolio is the same every day, with the same time to expiry, so that the profit
 * is that of the market's moves alone. Time decay is thus left out, as it is of the value at risk.
 *
 * @param history  the market of each day, all of the same underlyings, with prices adjusted for splits
 * @param firstDay the first to compute a value at risk for: how many days the source needs before it
 * @throws std::invalid_argument for unusable inputs, for futures, or without a day after the first
 */
[[nodiscard]] BacktestReport backtest(Backend& backend, const Portfolio& portfolio, std::span<const Market> history,
                                      std::size_t firstDay, const ScenarioSource& scenariosOf);

/**
 * Historical simulation: the moves of spot and volatility from each market to the next, as scenarios.
 *
 * @throws std::invalid_argument for fewer than two markets, or unusable ones
 */
[[nodiscard]] ScenarioSet pastMoves(std::span<const Market> markets);

} // namespace org::limitless::riskeron
