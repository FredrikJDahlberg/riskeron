#include "org/limitless/riskeron/FastCpuBackend.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <thread>

#include "org/limitless/riskeron/detail/SinglePrecision.hpp"
#include "org/limitless/riskeron/kernel/OptionKernel.hpp"

namespace org::limitless::riskeron {

namespace {

// Small enough that a block of shocks and results stays in the first-level cache.
constexpr std::size_t BLOCK = 512;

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

// Always a full block: a fixed count lets the compiler drop the scalar remainder, whose rounding could differ.
void priceBlock(const pricing::OptionTerms& source, const float* __restrict spotLogReturn,
                const float* __restrict spotReturn, const float* __restrict volatilityFactor, float* __restrict pnl)
{
    const pricing::OptionTerms terms = source;
    for (std::size_t i = 0; i < BLOCK; ++i)
    {
        pnl[i] = pricing::optionPnl(terms, spotLogReturn[i], spotReturn[i], volatilityFactor[i]);
    }
}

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
            terms.baseValue = pricing::optionValue(terms, 0.0f, 0.0f, 1.0f);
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
        std::array<float, BLOCK> padded[3];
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
                    const float* spotLogReturn = shocks.spotLogReturn.data() + offset;
                    const float* volatilityFactor = shocks.volatilityFactor.data() + offset;
                    if (count < BLOCK)
                    {
                        const float* const sources[] = { spotLogReturn, spotReturn, volatilityFactor };
                        for (std::size_t k = 0; k < 3; ++k)
                        {
                            padded[k].fill(0.0f);
                            std::copy_n(sources[k], count, padded[k].begin());
                        }
                        spotLogReturn = padded[0].data();
                        spotReturn = padded[1].data();
                        volatilityFactor = padded[2].data();
                    }
                    priceBlock(instrument.terms, spotLogReturn, spotReturn, volatilityFactor, pnl.data());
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
