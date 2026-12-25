#pragma once

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "org/limitless/riskeron/Model.hpp"
#include "org/limitless/riskeron/Scenarios.hpp"

namespace org::limitless::riskeron {

/** Profit and loss for every account and scenario, an account's scenarios adjacent. */
class PnlMatrix
{
  public:
    PnlMatrix(const std::size_t accountCount, const std::size_t scenarioCount) :
      m_accountCount(accountCount),
      m_scenarioCount(scenarioCount),
      m_values(accountCount * scenarioCount, 0.0)
    {}

    [[nodiscard]] std::size_t accountCount() const noexcept
    {
        return m_accountCount;
    }

    [[nodiscard]] std::size_t scenarioCount() const noexcept
    {
        return m_scenarioCount;
    }

    [[nodiscard]] std::span<double> account(const std::size_t index)
    {
        return std::span(m_values).subspan(index * m_scenarioCount, m_scenarioCount);
    }

    [[nodiscard]] std::span<const double> account(const std::size_t index) const
    {
        return std::span(m_values).subspan(index * m_scenarioCount, m_scenarioCount);
    }

  private:
    std::size_t m_accountCount;
    std::size_t m_scenarioCount;
    std::vector<double> m_values;
};

/** Revalues a portfolio under every scenario. The inputs have passed validate(). */
class Backend
{
  public:
    virtual ~Backend() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

    /** Each account's value under each scenario less its value in the base market. */
    [[nodiscard]] virtual PnlMatrix computePnl(const Portfolio& portfolio, const Market& market,
                                               const ScenarioSet& scenarios) = 0;
};

} // namespace org::limitless::riskeron
