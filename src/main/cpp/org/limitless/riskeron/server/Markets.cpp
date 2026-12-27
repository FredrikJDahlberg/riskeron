#include "org/limitless/riskeron/server/Markets.hpp"

namespace org::limitless::riskeron::server {

void Markets::list(const std::uint32_t instrumentId, const std::optional<std::uint32_t> marketId)
{
    if (marketId)
    {
        m_marketOf.insert_or_assign(instrumentId, *marketId);
    }
    else
    {
        m_marketOf.erase(instrumentId);
    }
}

void Markets::setState(const std::uint32_t marketId, const MarketState state, const std::int64_t sinceNs,
                       const std::int64_t clusterTimeNs)
{
    m_markets.insert_or_assign(marketId, Market{ state, sinceNs, clusterTimeNs });
}

void Markets::setState(const Part& part, const MarketState state, const std::int64_t sinceNs,
                       const std::int64_t clusterTimeNs)
{
    if (state == MarketState::Open)
    {
        m_parts.erase(part);
    }
    else
    {
        m_parts.insert_or_assign(part, PartState{ state, sinceNs });
    }
    hear(part.first, clusterTimeNs);
}

void Markets::hear(const std::uint32_t marketId, const std::int64_t clusterTimeNs)
{
    m_markets[marketId].heardNs = clusterTimeNs;
}

std::optional<std::uint32_t> Markets::marketOf(const std::uint32_t instrumentId) const
{
    const auto found = m_marketOf.find(instrumentId);
    return found != m_marketOf.end() ? std::optional(found->second) : std::nullopt;
}

MarketStatus Markets::statusOf(const Part& part) const
{
    MarketStatus status;
    if (const auto market = m_markets.find(part.first); market != m_markets.end())
    {
        status = { market->second.state, market->second.sinceNs, market->second.heardNs };
    }
    if (const auto found = m_parts.find(part); found != m_parts.end() && found->second.state > status.state)
    {
        status.state = found->second.state;
        status.sinceNs = found->second.sinceNs;
    }
    return status;
}

MarketStatus Markets::statusOf(const std::uint32_t instrumentId, const std::uint32_t underlyingId) const
{
    const auto marketId = marketOf(instrumentId);
    return marketId ? statusOf(Part{ *marketId, underlyingId }) : MarketStatus{};
}

Markets Markets::of(std::map<std::uint32_t, std::uint32_t> listings, std::map<std::uint32_t, Market> markets,
                    std::map<Part, PartState> parts)
{
    Markets all;
    all.m_marketOf = std::move(listings);
    all.m_markets = std::move(markets);
    all.m_parts = std::move(parts);
    return all;
}

} // namespace org::limitless::riskeron::server
