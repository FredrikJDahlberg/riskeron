#pragma once

#include <cstdint>
#include <optional>

#include "org/limitless/riskeron/RiskEngine.hpp"

namespace org::limitless::riskeron {

/** How large each figure may become. Without a value there is no limit. */
struct RiskLimits
{
    std::optional<double> valueAtRisk99;
    std::optional<double> expectedShortfall975;

    [[nodiscard]] bool isLimited() const
    {
        return valueAtRisk99.has_value() || expectedShortfall975.has_value();
    }

    bool operator==(const RiskLimits&) const = default;
};

struct LimitBreach
{
    enum class Figure : std::uint8_t
    {
        ValueAtRisk99,
        ExpectedShortfall975
    };

    Figure figure = Figure::ValueAtRisk99;
    double risk = 0.0; // what the figure would become
    double limit = 0.0;
};

/**
 * Whether a trade breaks a limit: it takes a figure over its limit, or further over it. One that leaves the figure
 * where it is or lowers it is allowed over the limit too, or nobody could trade back under it.
 *
 * @return the first figure that does; nothing if the trade is within the limits
 */
[[nodiscard]] std::optional<LimitBreach> breachOf(const RiskLimits& limits, const TailRisk& before,
                                                  const TailRisk& after);

/**
 * The same with orders that are open. Trading over the limit is for whoever is over it by what is held. Orders alone
 * are no reason: they can be closed.
 *
 * @param held   of the positions
 * @param before of the positions with the worst that the open orders can do
 * @param after  of these and the trade
 */
[[nodiscard]] std::optional<LimitBreach> breachOf(const RiskLimits& limits, const TailRisk& held,
                                                  const TailRisk& before, const TailRisk& after);

} // namespace org::limitless::riskeron
