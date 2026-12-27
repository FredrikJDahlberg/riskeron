#include "org/limitless/riskeron/ScenarioPricer.hpp"

#include <algorithm>
#include <array>

#include "org/limitless/riskeron/detail/PriceBlock.hpp"
#include "org/limitless/riskeron/detail/SinglePrecision.hpp"

namespace org::limitless::riskeron {

ScenarioPricer::ScenarioPricer(const ScenarioSet& scenarios) :
  m_scenarioCount(scenarios.count()),
  m_shocks(std::make_unique<const detail::Shocks>(detail::shocksOf(scenarios)))
{}

ScenarioPricer::~ScenarioPricer() = default;

double ScenarioPricer::scaleOf(const Instrument& instrument, const UnderlyingMarket& market)
{
    return detail::scaleOf({ 0, 0, 1 }, instrument, market);
}

UnitPnl ScenarioPricer::price(const Instrument& instrument, const UnderlyingMarket& market) const
{
    const std::size_t offset = instrument.underlying * m_scenarioCount;
    const float* const spotReturn = m_shocks->spotReturn.data() + offset;
    UnitPnl unit{ scaleOf(instrument, market), {} };
    if (instrument.type == InstrumentType::Underlying)
    {
        unit.values.assign(spotReturn, spotReturn + m_scenarioCount);
        return unit;
    }
    auto terms = detail::termsOf(instrument, market);
    detail::setBaseValue(terms);
    unit.values.resize(m_scenarioCount);
    std::array<float, detail::PRICE_BLOCK> block;
    for (std::size_t first = 0; first < m_scenarioCount; first += detail::PRICE_BLOCK)
    {
        const std::size_t count = std::min(detail::PRICE_BLOCK, m_scenarioCount - first);
        detail::priceBlock(terms, m_shocks->spotLogReturn.data() + offset + first, spotReturn + first,
                           m_shocks->volatilityFactor.data() + offset + first, count, block.data());
        std::copy_n(block.begin(), count, unit.values.begin() + static_cast<std::ptrdiff_t>(first));
    }
    return unit;
}

} // namespace org::limitless::riskeron
