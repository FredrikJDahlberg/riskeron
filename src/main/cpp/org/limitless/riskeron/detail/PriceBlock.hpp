#pragma once

#include <cstddef>

#include "org/limitless/riskeron/kernel/OptionKernel.hpp"

// The vectorized loop over the kernel. Internal to the library.
namespace org::limitless::riskeron::detail {

/** Small enough that a block of shocks and results stays in the first-level cache. */
inline constexpr std::size_t PRICE_BLOCK = 512;

/** Sets baseValue the way priceBlock() prices, so that no shock is exactly no P&L. */
void setBaseValue(pricing::OptionTerms& terms);

/**
 * Prices up to a block of scenarios. The rest of a short block is priced as well, without a shock: a fixed count lets
 * the compiler drop the scalar remainder, whose rounding could differ.
 *
 * @param pnl room for a whole block, whatever the count
 */
void priceBlock(const pricing::OptionTerms& terms, const float* spotLogReturn, const float* spotReturn,
                const float* volatilityFactor, std::size_t count, float* pnl);

} // namespace org::limitless::riskeron::detail
