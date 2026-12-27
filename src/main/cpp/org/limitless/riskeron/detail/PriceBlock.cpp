#include "org/limitless/riskeron/detail/PriceBlock.hpp"

#include <algorithm>
#include <array>

namespace org::limitless::riskeron::detail {

namespace {

void priceWholeBlock(const pricing::OptionTerms& source, const float* __restrict spotLogReturn,
                     const float* __restrict spotReturn, const float* __restrict volatilityFactor,
                     float* __restrict pnl)
{
    const pricing::OptionTerms terms = source;
    for (std::size_t i = 0; i < PRICE_BLOCK; ++i)
    {
        pnl[i] = pricing::optionPnl(terms, spotLogReturn[i], spotReturn[i], volatilityFactor[i]);
    }
}

} // namespace

void setBaseValue(pricing::OptionTerms& terms)
{
    terms.baseValue = pricing::optionValue(terms, 0.0f, 0.0f, 1.0f);
}

void priceBlock(const pricing::OptionTerms& terms, const float* const spotLogReturn, const float* const spotReturn,
                const float* const volatilityFactor, const std::size_t count, float* const pnl)
{
    if (count >= PRICE_BLOCK)
    {
        priceWholeBlock(terms, spotLogReturn, spotReturn, volatilityFactor, pnl);
        return;
    }
    const float* const sources[] = { spotLogReturn, spotReturn, volatilityFactor };
    std::array<std::array<float, PRICE_BLOCK>, 3> padded{};
    for (std::size_t k = 0; k < 3; ++k)
    {
        std::copy_n(sources[k], count, padded[k].begin());
    }
    priceWholeBlock(terms, padded[0].data(), padded[1].data(), padded[2].data(), pnl);
}

} // namespace org::limitless::riskeron::detail
