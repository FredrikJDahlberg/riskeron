#pragma once

#include <vector>

#include "org/limitless/riskeron/Model.hpp"
#include "org/limitless/riskeron/Scenarios.hpp"
#include "org/limitless/riskeron/kernel/OptionKernel.hpp"

// What the single-precision backends prepare in double precision before they start. Internal to the library.
namespace org::limitless::riskeron::detail {

/** The shocks as floats, laid out as in ScenarioSet: one underlying after another. */
struct Shocks
{
    std::vector<float> spotLogReturn;
    std::vector<float> spotReturn; // exp(spotLogReturn) - 1, taken in double precision
    std::vector<float> volatilityFactor;
};

[[nodiscard]] Shocks shocksOf(const ScenarioSet& scenarios);

/**
 * The kernel's terms for an instrument, all but baseValue: the processor that prices the shocks has to compute that
 * too, or no shock would not give exactly no P&L. The underlying itself, or a future, becomes a forward plus an option
 * worth nothing.
 */
[[nodiscard]] pricing::OptionTerms termsOf(const Instrument& instrument, const UnderlyingMarket& market);

/** What the kernel's result is multiplied by to give the money made by a position. */
[[nodiscard]] double scaleOf(const Position& position, const Instrument& instrument, const UnderlyingMarket& market);

} // namespace org::limitless::riskeron::detail
