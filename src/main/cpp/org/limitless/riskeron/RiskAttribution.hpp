#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "org/limitless/riskeron/Backend.hpp"

namespace org::limitless::riskeron {

/**
 * How much each position adds to the 97.5 % expected shortfall of its account, or of the whole book: its mean loss in
 * the scenarios that the shortfall is the mean of. These add up to the shortfall. A hedge has a negative figure.
 *
 * A position 1 % larger raises the shortfall by about 1 % of its figure. Removing it altogether may change the
 * shortfall by another amount than the figure, as other scenarios may then be the worst.
 *
 * Only those scenarios are revalued, one in 40.
 *
 * @param pnl     what computePnl() gave for the same portfolio, market and scenarios
 * @param account whose shortfall; none is the book, which has its own worst scenarios
 * @return one figure per position of the portfolio, in its order; 0 for positions of other accounts
 * @throws std::invalid_argument for unusable inputs or an unknown account
 */
[[nodiscard]] std::vector<double> attributeShortfall(Backend& backend, const Portfolio& portfolio, const Market& market,
                                                     const ScenarioSet& scenarios, const PnlMatrix& pnl,
                                                     std::optional<std::uint32_t> account = std::nullopt);

} // namespace org::limitless::riskeron
