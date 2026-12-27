#include "org/limitless/riskeron/PreTradeRisk.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "org/limitless/riskeron/BlackScholes.hpp"

namespace org::limitless::riskeron {

namespace {

const ScenarioSet& notNull(const std::shared_ptr<const ScenarioSet>& scenarios)
{
    if (scenarios == nullptr)
    {
        throw std::invalid_argument("no scenarios");
    }
    return *scenarios;
}

} // namespace

void addPnl(const std::span<double> pnl, const Instrument& instrument, const double quantity, const Market& market,
            const ScenarioSet& scenarios)
{
    const auto& base = market[instrument.underlying];
    const auto logReturn = scenarios.spotLogReturn(instrument.underlying);
    const double size = quantity * instrument.multiplier;
    if (!isOption(instrument.type))
    {
        const double value = size * valuate(instrument, base).delta * base.spot;
        for (std::size_t scenario = 0; scenario < pnl.size(); ++scenario)
        {
            pnl[scenario] += value * std::expm1(logReturn[scenario]);
        }
        return;
    }
    const auto volatilityFactor = scenarios.volatilityFactor(instrument.underlying);
    const double basePrice = price(instrument, base);
    for (std::size_t scenario = 0; scenario < pnl.size(); ++scenario)
    {
        auto shocked = base;
        shocked.spot *= std::exp(logReturn[scenario]);
        shocked.volatility *= volatilityFactor[scenario];
        pnl[scenario] += size * (price(instrument, shocked) - basePrice);
    }
}

PreTradeRisk::PreTradeRisk(Backend& backend, Portfolio portfolio, Market market,
                           std::shared_ptr<const ScenarioSet> scenarios) :
  m_portfolio(std::move(portfolio)),
  m_market(std::move(market)),
  m_scenarios(std::move(scenarios)),
  m_pnl(computePnl(backend, m_portfolio, m_market, notNull(m_scenarios)))
{
    m_portfolio.positions = {};
    m_tails.reserve(m_portfolio.accountCount);
    for (std::size_t account = 0; account < m_portfolio.accountCount; ++account)
    {
        m_tails.push_back(tailRisk(std::as_const(m_pnl).account(account)));
    }
}

TradeImpact PreTradeRisk::check(const Position& trade) const
{
    const auto pnl = pnlWith(trade);
    const auto& instrument = m_portfolio.instruments[trade.instrument];
    const Portfolio alone{ 1, { instrument }, { { 0, 0, trade.quantity } } };
    return { m_tails[trade.account], tailRisk(pnl), exposures(alone, m_market).front() };
}

void PreTradeRisk::apply(const Position& trade)
{
    const auto pnl = pnlWith(trade);
    std::copy(pnl.begin(), pnl.end(), m_pnl.account(trade.account).begin());
    m_tails[trade.account] = tailRisk(pnl);
}

std::vector<double> PreTradeRisk::pnlWith(const Position& trade) const
{
    if (trade.account >= m_portfolio.accountCount)
    {
        throw std::invalid_argument("unknown account");
    }
    if (trade.instrument >= m_portfolio.instruments.size())
    {
        throw std::invalid_argument("unknown instrument");
    }
    const auto held = m_pnl.account(trade.account);
    std::vector<double> pnl(held.begin(), held.end());
    addPnl(pnl, m_portfolio.instruments[trade.instrument], static_cast<double>(trade.quantity), m_market, *m_scenarios);
    return pnl;
}

} // namespace org::limitless::riskeron
