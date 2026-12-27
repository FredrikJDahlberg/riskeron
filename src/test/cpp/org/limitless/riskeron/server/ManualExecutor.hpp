#pragma once

#include <cstddef>
#include <utility>
#include <vector>

#include "org/limitless/riskeron/server/Executor.hpp"

namespace org::limitless::riskeron::server {

/** An Executor that does a step when it is told to, whichever one. */
class ManualExecutor final : public Executor
{
  public:
    void submit(Step step) override
    {
        m_waiting.push_back(std::move(step));
    }

    [[nodiscard]] unsigned width() const override
    {
        return 3;
    }

    [[nodiscard]] std::size_t waiting() const
    {
        return m_waiting.size();
    }

    void doStep(const std::size_t which)
    {
        const auto at = m_waiting.begin() + static_cast<std::ptrdiff_t>(which);
        if (!(*at)())
        {
            m_waiting.erase(at);
        }
    }

    void finish()
    {
        while (!m_waiting.empty())
        {
            doStep(0);
        }
    }

  private:
    std::vector<Step> m_waiting;
};

} // namespace org::limitless::riskeron::server
