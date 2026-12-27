#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "org/limitless/riskeron/Model.hpp"
#include "org/limitless/riskeron/Scenarios.hpp"

namespace org::limitless::riskeron {

namespace detail {
struct Shocks;
}

/** The profit of one of an instrument in every scenario: `scale * values[scenario]`. The scale is positive. */
struct UnitPnl
{
    double scale = 0.0;
    std::vector<float> values;
};

/**
 * Prices one instrument at a time on the calling thread, exactly as FastCpuBackend does. It keeps the shocks ready, so
 * that they are prepared once for a scenario set and not for each instrument. May be used by several threads at once.
 */
class ScenarioPricer
{
  public:
    explicit ScenarioPricer(const ScenarioSet& scenarios);
    ~ScenarioPricer();

    [[nodiscard]] std::size_t scenarioCount() const noexcept
    {
        return m_scenarioCount;
    }

    /** The scale of price(). For the underlying itself it is all that depends on the market. */
    [[nodiscard]] static double scaleOf(const Instrument& instrument, const UnderlyingMarket& market);

    /**
     * @param instrument one that would pass validate()
     * @param market     of its underlying
     */
    [[nodiscard]] UnitPnl price(const Instrument& instrument, const UnderlyingMarket& market) const;

  private:
    std::size_t m_scenarioCount;
    std::unique_ptr<const detail::Shocks> m_shocks;
};

} // namespace org::limitless::riskeron
