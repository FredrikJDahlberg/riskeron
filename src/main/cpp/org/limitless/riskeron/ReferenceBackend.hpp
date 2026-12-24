#pragma once

#include "org/limitless/riskeron/Backend.hpp"

namespace org::limitless::riskeron {

/**
 * The backend the others are checked against: double precision, one thread, and the plain formulas. It shares no
 * pricing code with them, so keep it simple rather than fast.
 */
class ReferenceBackend final : public Backend
{
  public:
    [[nodiscard]] std::string_view name() const noexcept override
    {
        return "reference";
    }

    [[nodiscard]] PnlMatrix computePnl(const Portfolio& portfolio, const Market& market,
                                       const ScenarioSet& scenarios) override;
};

} // namespace org::limitless::riskeron
