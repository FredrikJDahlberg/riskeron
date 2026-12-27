#include "org/limitless/riskeron/FastCpuBackend.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <thread>

#include "org/limitless/riskeron/detail/PriceBlock.hpp"
#include "org/limitless/riskeron/detail/SinglePrecision.hpp"

namespace org::limitless::riskeron {

namespace {

constexpr std::size_t BLOCK = detail::PRICE_BLOCK;

struct Holding
{
    std::uint32_t account;
    double scale;
};

struct PricedInstrument
{
    pricing::OptionTerms terms;
    std::uint32_t underlying;
    bool isOption;
    std::size_t firstHolding;
    std::size_t endHolding;
};

void addScaled(double* __restrict total, const float* __restrict pnl, const double scale, const std::size_t count)
{
    for (std::size_t i = 0; i < count; ++i)
    {
        total[i] += scale * static_cast<double>(pnl[i]);
    }
}

} // namespace

FastCpuBackend::FastCpuBackend(const unsigned threadCount) :
  m_threadCount(threadCount != 0 ? threadCount : std::max(1u, std::thread::hardware_concurrency()))
{}

PnlMatrix FastCpuBackend::computePnl(const Portfolio& portfolio, const Market& market, const ScenarioSet& scenarios)
{
    PnlMatrix result(portfolio.accountCount, scenarios.count());

    // The holdings of each instrument, adjacent and in the portfolio's order.
    std::vector<std::size_t> offsets(portfolio.instruments.size() + 1, 0);
    for (const auto& position : portfolio.positions)
    {
        ++offsets[position.instrument + 1];
    }
    for (std::size_t i = 1; i < offsets.size(); ++i)
    {
        offsets[i] += offsets[i - 1];
    }
    std::vector<Holding> holdings(portfolio.positions.size());
    auto next = offsets;
    for (const auto& position : portfolio.positions)
    {
        const auto& instrument = portfolio.instruments[position.instrument];
        holdings[next[position.instrument]++] = { position.account, detail::scaleOf(position, instrument,
                                                                                    market[instrument.underlying]) };
    }

    std::vector<PricedInstrument> priced;
    for (std::size_t i = 0; i < portfolio.instruments.size(); ++i)
    {
        const auto& instrument = portfolio.instruments[i];
        if (offsets[i] != offsets[i + 1])
        {
            auto terms = detail::termsOf(instrument, market[instrument.underlying]);
            detail::setBaseValue(terms);
            priced.push_back({ terms, instrument.underlying, instrument.type != InstrumentType::Underlying, offsets[i],
                               offsets[i + 1] });
        }
    }

    const auto shocks = detail::shocksOf(scenarios);
    const std::size_t scenarioCount = scenarios.count();
    const std::size_t blockCount = (scenarioCount + BLOCK - 1) / BLOCK;
    std::atomic<std::size_t> nextBlock{ 0 };

    const auto work = [&] {
        std::array<float, BLOCK> pnl;
        for (std::size_t block = nextBlock++; block < blockCount; block = nextBlock++)
        {
            const std::size_t first = block * BLOCK;
            const std::size_t count = std::min(BLOCK, scenarioCount - first);
            for (const auto& instrument : priced)
            {
                const std::size_t offset = instrument.underlying * scenarioCount + first;
                const float* spotReturn = shocks.spotReturn.data() + offset;
                const float* unitPnl = spotReturn;
                if (instrument.isOption)
                {
                    detail::priceBlock(instrument.terms, shocks.spotLogReturn.data() + offset, spotReturn,
                                       shocks.volatilityFactor.data() + offset, count, pnl.data());
                    unitPnl = pnl.data();
                }
                for (std::size_t h = instrument.firstHolding; h < instrument.endHolding; ++h)
                {
                    addScaled(result.account(holdings[h].account).data() + first, unitPnl, holdings[h].scale, count);
                }
            }
        }
    };

    const auto helperCount = std::min<std::size_t>(m_threadCount, std::max<std::size_t>(blockCount, 1)) - 1;
    std::vector<std::thread> helpers;
    helpers.reserve(helperCount);
    for (std::size_t i = 0; i < helperCount; ++i)
    {
        helpers.emplace_back(work);
    }
    work();
    for (auto& helper : helpers)
    {
        helper.join();
    }
    return result;
}

} // namespace org::limitless::riskeron
