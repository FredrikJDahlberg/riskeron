#include "org/limitless/riskeron/RiskLimits.hpp"

namespace org::limitless::riskeron {

namespace {

// Says what is allowed rather than what is not, so that a figure that is not a number is not.
bool isWithin(const std::optional<double>& limit, const double held, const double before, const double after)
{
    return !limit || after <= *limit || (held > *limit && after <= before);
}

} // namespace

std::optional<LimitBreach> breachOf(const RiskLimits& limits, const TailRisk& before, const TailRisk& after)
{
    return breachOf(limits, before, before, after);
}

std::optional<LimitBreach> breachOf(const RiskLimits& limits, const TailRisk& held, const TailRisk& before,
                                    const TailRisk& after)
{
    if (!isWithin(limits.valueAtRisk99, held.valueAtRisk99, before.valueAtRisk99, after.valueAtRisk99))
    {
        return LimitBreach{ LimitBreach::Figure::ValueAtRisk99, after.valueAtRisk99, *limits.valueAtRisk99 };
    }
    if (!isWithin(limits.expectedShortfall975, held.expectedShortfall975, before.expectedShortfall975,
                  after.expectedShortfall975))
    {
        return LimitBreach{ LimitBreach::Figure::ExpectedShortfall975, after.expectedShortfall975,
                            *limits.expectedShortfall975 };
    }
    return std::nullopt;
}

} // namespace org::limitless::riskeron
