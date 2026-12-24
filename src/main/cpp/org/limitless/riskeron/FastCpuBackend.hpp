#pragma once

#include "org/limitless/riskeron/Backend.hpp"

namespace org::limitless::riskeron {

/**
 * Single-precision pricing, vectorized by the compiler and spread over threads: what a GPU has to beat. The threads
 * share out blocks of scenarios, and a block is computed the same way whichever takes it, so the result does not depend
 * on the number of threads.
 */
class FastCpuBackend final : public Backend
{
  public:
    /** @param threadCount 0 for one per hardware thread */
    explicit FastCpuBackend(unsigned threadCount = 0);

    [[nodiscard]] std::string_view name() const noexcept override
    {
        return "fast-cpu";
    }

    [[nodiscard]] unsigned threadCount() const noexcept
    {
        return m_threadCount;
    }

    [[nodiscard]] PnlMatrix computePnl(const Portfolio& portfolio, const Market& market,
                                       const ScenarioSet& scenarios) override;

  private:
    unsigned m_threadCount;
};

} // namespace org::limitless::riskeron
