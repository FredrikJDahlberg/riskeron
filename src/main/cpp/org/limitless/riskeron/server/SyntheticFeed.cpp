#include "org/limitless/riskeron/server/SyntheticFeed.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "org/limitless/riskeron/Random.hpp"
#include "org/limitless/riskeron/server/Codec.hpp"

namespace org::limitless::riskeron::server {

namespace {

constexpr std::size_t MAX_UNDERLYINGS = 400;
constexpr std::size_t CORRELATIONS_PER_MESSAGE = 1'000;
constexpr std::uint32_t PARENT_ACCOUNT_ID = 1'000;
constexpr std::uint64_t MESSAGES_PER_FILL = 10;  // once the portfolio is there
constexpr std::uint64_t MESSAGES_PER_HALT = 100; // or its end
constexpr std::uint32_t STOCK_MARKET_ID = 1;
constexpr std::uint32_t DERIVATIVES_MARKET_ID = 2;
constexpr std::uint32_t MARKET_COUNT = 2;

sbe::InstrumentKind::Value kindOf(const InstrumentType type)
{
    switch (type)
    {
        case InstrumentType::Call:
            return sbe::InstrumentKind::CALL;
        case InstrumentType::Put:
            return sbe::InstrumentKind::PUT;
        case InstrumentType::Future:
            return sbe::InstrumentKind::FUTURE;
        case InstrumentType::Underlying:
            break;
    }
    return sbe::InstrumentKind::UNDERLYING;
}

} // namespace

SyntheticFeed::SyntheticFeed(const SyntheticSize& size, const std::uint64_t seed, const std::uint32_t runIntervalMs) :
  m_seed(seed),
  m_runIntervalMs(runIntervalMs),
  m_futureCount(size.futures),
  m_inputs(syntheticInputs(size, seed))
{
    if (size.underlyings > MAX_UNDERLYINGS)
    {
        throw std::invalid_argument("too many underlyings for a ScenarioSet message");
    }
    const std::size_t factors = 2 * std::size_t{ size.underlyings };
    for (std::size_t row = 1; row < factors; ++row)
    {
        const auto start = m_inputs.scenarios.correlation.begin() + static_cast<std::ptrdiff_t>(row * factors);
        m_triangle.insert(m_triangle.end(), start, start + static_cast<std::ptrdiff_t>(row));
    }
    m_correlationParts = (m_triangle.size() + CORRELATIONS_PER_MESSAGE - 1) / CORRELATIONS_PER_MESSAGE;
}

std::uint64_t SyntheticFeed::setupCount() const
{
    return m_inputs.portfolio.instruments.size() + 1 + m_correlationParts + m_inputs.market.size() + m_futureCount +
           MARKET_COUNT + m_inputs.portfolio.accountCount + 1 + m_inputs.portfolio.positions.size();
}

std::vector<char> SyntheticFeed::message(const std::uint64_t index, const std::int64_t baseTimeNs) const
{
    const auto& [accountCount, instruments, positions] = m_inputs.portfolio;
    std::uint64_t i = index;
    if (i < instruments.size())
    {
        const auto& instrument = instruments[i];
        return encoded<sbe::InstrumentDefinition>([&](sbe::InstrumentDefinition& message) {
            message.instrumentId(static_cast<std::uint32_t>(i + 1))
                .underlyingId(instrument.underlying + 1)
                .strike(instrument.strike)
                .multiplier(instrument.multiplier)
                .expiryNs(baseTimeNs + std::llround(instrument.expiryYears * 365 * 24 * 3600) * 1'000'000'000)
                .kind(kindOf(instrument.type))
                .marketId(instrument.type == InstrumentType::Underlying ? STOCK_MARKET_ID : DERIVATIVES_MARKET_ID);
        });
    }
    i -= instruments.size();
    if (i == 0)
    {
        return scenarioSet();
    }
    i -= 1;
    if (i < m_correlationParts)
    {
        return correlations(i);
    }
    i -= m_correlationParts;
    if (i < m_inputs.market.size())
    {
        return marketData(static_cast<std::uint32_t>(i), 1.0);
    }
    i -= m_inputs.market.size();
    if (i < m_futureCount)
    {
        return futurePrice(static_cast<std::uint32_t>(i), 1.0);
    }
    i -= m_futureCount;
    if (i < MARKET_COUNT)
    {
        return marketState(static_cast<std::uint32_t>(i + 1), std::nullopt, true, baseTimeNs);
    }
    i -= MARKET_COUNT;
    if (i <= accountCount)
    {
        return accountDefinition(static_cast<std::uint32_t>(i));
    }
    i -= accountCount + 1;
    if (i < positions.size())
    {
        return fill(index, positions[i].account, positions[i].instrument, positions[i].quantity);
    }
    i -= positions.size();

    // From here on prices move around where they started, with a fill now and then.
    const auto random = philox({ static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i >> 32), 0, 2 },
                               { static_cast<std::uint32_t>(m_seed), static_cast<std::uint32_t>(m_seed >> 32) });
    if (i % MESSAGES_PER_FILL == MESSAGES_PER_FILL - 1 && accountCount > 0)
    {
        const std::int64_t lots = 1 + random[2] % 10;
        return fill(index, random[0] % accountCount, static_cast<std::uint32_t>(random[1] % instruments.size()),
                    random[3] % 2 == 0 ? lots : -lots);
    }
    if (i % MESSAGES_PER_HALT == MESSAGES_PER_HALT / 2)
    {
        return marketState(STOCK_MARKET_ID, 1, i / MESSAGES_PER_HALT % 2 == 1, baseTimeNs);
    }
    const double factor = std::exp(0.02 * (random[0] * 0x1p-32 - 0.5));
    const std::size_t moved = i % (m_inputs.market.size() + m_futureCount);
    return moved < m_inputs.market.size()
               ? marketData(static_cast<std::uint32_t>(moved), factor)
               : futurePrice(static_cast<std::uint32_t>(moved - m_inputs.market.size()), factor);
}

bool SyntheticFeed::isOfFeed(const std::uint16_t templateId)
{
    switch (templateId)
    {
        case sbe::InstrumentDefinition::sbeTemplateId():
        case sbe::ScenarioSet::sbeTemplateId():
        case sbe::ScenarioCorrelation::sbeTemplateId():
        case sbe::MarketData::sbeTemplateId():
        case sbe::FuturePrice::sbeTemplateId():
        case sbe::MarketStateChange::sbeTemplateId():
        case sbe::AccountDefinition::sbeTemplateId():
        case sbe::Fill::sbeTemplateId():
            return true;
        default:
            return false;
    }
}

std::vector<char> SyntheticFeed::tradeCheck(const std::uint64_t index, const std::uint64_t correlationId) const
{
    const auto& portfolio = m_inputs.portfolio;
    return encoded<sbe::TradeCheck>([&](sbe::TradeCheck& message) {
        message.correlationId(correlationId)
            .orderId(correlationId)
            .quantity(index % 2 == 0 ? 10 : -10)
            .accountId(accountId(static_cast<std::uint32_t>(index % std::max(portfolio.accountCount, 1u))))
            .instrumentId(static_cast<std::uint32_t>(index % portfolio.instruments.size() + 1));
    });
}

std::vector<char> SyntheticFeed::scenarioSet() const
{
    const auto& definition = m_inputs.scenarios;
    return encoded<sbe::ScenarioSet>([&](sbe::ScenarioSet& message) {
        message.seed(definition.seed)
            .setId(definition.id)
            .scenarioCount(definition.count)
            .runIntervalMs(m_runIntervalMs)
            .correlationCount(static_cast<std::uint32_t>(m_triangle.size()));
        auto& shocks = message.shocksCount(static_cast<std::uint16_t>(definition.shocks.size()));
        for (std::size_t i = 0; i < definition.shocks.size(); ++i)
        {
            shocks.next()
                .underlyingId(static_cast<std::uint32_t>(i + 1))
                .spot(definition.shocks[i].spot)
                .volatility(definition.shocks[i].volatility);
        }
    });
}

std::vector<char> SyntheticFeed::correlations(const std::size_t part) const
{
    const std::size_t offset = part * CORRELATIONS_PER_MESSAGE;
    const std::size_t count = std::min(CORRELATIONS_PER_MESSAGE, m_triangle.size() - offset);
    return encoded<sbe::ScenarioCorrelation>([&](sbe::ScenarioCorrelation& message) {
        message.setId(m_inputs.scenarios.id).firstIndex(static_cast<std::uint32_t>(offset));
        auto& values = message.valuesCount(static_cast<std::uint16_t>(count));
        for (std::size_t i = 0; i < count; ++i)
        {
            values.next().correlation(m_triangle[offset + i]);
        }
    });
}

// The account above all others, then those. A limit of 0 lets an account trade only what does not add to its risk, so
// there is something to see of a limit whatever the size of the portfolio.
std::vector<char> SyntheticFeed::accountDefinition(const std::uint32_t index) const
{
    using Message = sbe::AccountDefinition;
    return encoded<Message>([&](Message& message) {
        message.accountId(index == 0 ? PARENT_ACCOUNT_ID : accountId(index - 1))
            .parentId(index == 0 ? Message::parentIdNullValue() : PARENT_ACCOUNT_ID)
            .valueAtRisk99Limit(index % 2 == 0 ? Message::valueAtRisk99LimitNullValue() : 0.0)
            .expectedShortfall975Limit(Message::expectedShortfall975LimitNullValue())
            .scope(sbe::Scope::ACCOUNT);
    });
}

std::vector<char> SyntheticFeed::marketData(const std::uint32_t underlying, const double spotFactor) const
{
    const auto& market = m_inputs.market[underlying];
    return encoded<sbe::MarketData>([&](sbe::MarketData& message) {
        message.underlyingId(underlying + 1)
            .spot(market.spot * spotFactor)
            .volatility(market.volatility)
            .rate(market.rate)
            .dividendYield(market.dividendYield)
            .marketId(STOCK_MARKET_ID);
    });
}

std::vector<char> SyntheticFeed::marketState(const std::uint32_t marketId,
                                             const std::optional<std::uint32_t> underlyingId, const bool isOpen,
                                             const std::int64_t eventTimeNs)
{
    using Message = sbe::MarketStateChange;
    return encoded<Message>([&](Message& message) {
        message.eventTimeNs(eventTimeNs)
            .marketId(marketId)
            .underlyingId(underlyingId.value_or(Message::underlyingIdNullValue()))
            .state(isOpen ? sbe::MarketState::OPEN : sbe::MarketState::HALTED);
    });
}

std::vector<char> SyntheticFeed::futurePrice(const std::uint32_t future, const double factor) const
{
    const auto& instruments = m_inputs.portfolio.instruments;
    const std::size_t index = instruments.size() - m_futureCount + future;
    return encoded<sbe::FuturePrice>([&](sbe::FuturePrice& message) {
        message.price(instruments[index].price * factor).instrumentId(static_cast<std::uint32_t>(index + 1));
    });
}

std::vector<char> SyntheticFeed::fill(const std::uint64_t index, const std::uint32_t account,
                                      const std::uint32_t instrument, const std::int64_t quantity) const
{
    const auto& traded = m_inputs.portfolio.instruments[instrument];
    return encoded<sbe::Fill>([&](sbe::Fill& message) {
        message.fillId(index)
            .quantity(quantity)
            // Risk does not depend on it. The spot stands in for an option's price, which nobody has computed.
            .price(m_inputs.market[traded.underlying].spot)
            .accountId(accountId(account))
            .instrumentId(instrument + 1)
            .orderId(sbe::Fill::orderIdNullValue());
    });
}

} // namespace org::limitless::riskeron::server
