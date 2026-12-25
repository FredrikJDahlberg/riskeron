#pragma once

#include <cmath>
#include <cstddef>

// Internal to the library.
namespace org::limitless::riskeron::detail {

/** The probabilities of 0, 1, 2 and so on successes in a number of independent trials, one after another. */
class BinomialProbabilities
{
  public:
    /** @param success the probability of one, between 0 and 1 */
    BinomialProbabilities(const std::size_t trials, const double success) :
      m_trials(static_cast<double>(trials)),
      m_odds(success / (1.0 - success)),
      m_logProbability(m_trials * std::log1p(-success))
    {}

    /** To be called at most once more than there are trials. */
    [[nodiscard]] double next()
    {
        const double probability = std::exp(m_logProbability);
        m_logProbability += std::log((m_trials - m_successes) / (m_successes + 1.0) * m_odds);
        m_successes += 1.0;
        return probability;
    }

  private:
    double m_trials;
    double m_odds;
    double m_successes = 0.0;
    double m_logProbability; // the first ones underflow with many trials
};

} // namespace org::limitless::riskeron::detail
