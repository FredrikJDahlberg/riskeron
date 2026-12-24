#include "org/limitless/riskeron/server/TradeChecker.hpp"

#include <algorithm>
#include <utility>

namespace org::limitless::riskeron::server {

TradeChecker::TradeChecker(const Cut& cut, RiskModel model, std::shared_ptr<const ScenarioSet> scenarios,
                           PnlMatrix pnl) :
  m_cut(cut),
  m_model(std::move(model)),
  m_scenarios(std::move(scenarios)),
  m_pnl(std::move(pnl))
{
    for (const std::uint32_t id : m_cut.inputs->scenarios->underlyingIds)
    {
        m_underlyings.emplace(id, static_cast<std::uint32_t>(m_underlyings.size()));
    }
}

std::optional<TradeImpact> TradeChecker::check(const std::uint32_t accountId, const std::uint32_t instrumentId,
                                               const std::int64_t quantity, const RiskInputs& inputs)
{
    const auto traded = instrument(instrumentId, inputs);
    if (!traded)
    {
        return std::nullopt;
    }
    auto& own = account(accountId);
    bool hasChanged = false;
    bool isCovered = true;
    // A position that was closed stays in the inputs as 0, so none is missed.
    for (auto held = inputs.positions.lower_bound({ accountId, 0 });
         held != inputs.positions.end() && held->first.first == accountId; ++held)
    {
        auto& known = own.positions[held->first.second];
        if (known == held->second && (known == 0 || instrument(held->first.second, inputs)))
        {
            continue;
        }
        const auto changed = instrument(held->first.second, inputs);
        if (!changed)
        {
            isCovered = false;
            break;
        }
        // Subtracted as doubles, because the difference of two int64 need not be one.
        addPnl(own.pnl, *changed, static_cast<double>(held->second) - static_cast<double>(known), m_model.market,
               *m_scenarios);
        known = held->second;
        hasChanged = true;
    }
    if (hasChanged)
    {
        own.tail = tailRisk(own.pnl);
    }
    if (!isCovered)
    {
        return std::nullopt;
    }
    auto pnl = own.pnl;
    addPnl(pnl, *traded, static_cast<double>(quantity), m_model.market, *m_scenarios);
    const Portfolio alone{ 1, { *traded }, { { 0, 0, quantity } } };
    return TradeImpact{ own.tail, tailRisk(pnl), exposures(alone, m_model.market).front() };
}

TradeChecker::Account& TradeChecker::account(const std::uint32_t accountId)
{
    const auto [entry, isNew] = m_accounts.try_emplace(accountId);
    auto& own = entry->second;
    if (isNew)
    {
        const auto& ids = m_model.accountIds;
        const auto found = std::ranges::lower_bound(ids, accountId);
        if (found != ids.end() && *found == accountId)
        {
            const auto pnl = std::as_const(m_pnl).account(static_cast<std::size_t>(found - ids.begin()));
            own.pnl.assign(pnl.begin(), pnl.end());
            const auto& positions = m_cut.inputs->positions;
            for (auto held = positions.lower_bound({ accountId, 0 });
                 held != positions.end() && held->first.first == accountId; ++held)
            {
                own.positions.emplace(held->first.second, held->second);
            }
        }
        else
        {
            own.pnl.assign(m_scenarios->count(), 0.0);
        }
        own.tail = tailRisk(own.pnl);
    }
    return own;
}

// In the library's terms, if the cut has it and it was not redefined since.
std::optional<Instrument> TradeChecker::instrument(const std::uint32_t instrumentId, const RiskInputs& inputs) const
{
    const auto& listed = m_cut.inputs->instruments;
    const auto then = listed.find(instrumentId);
    const auto now = inputs.instruments.find(instrumentId);
    if (then == listed.end() || now == inputs.instruments.end() || then->second != now->second)
    {
        return std::nullopt;
    }
    const auto underlying = m_underlyings.find(then->second.underlyingId);
    if (underlying == m_underlyings.end())
    {
        return std::nullopt;
    }
    return instrumentOf(then->second, underlying->second, m_cut.valuationTimeNs);
}

} // namespace org::limitless::riskeron::server
