#include "org/limitless/riskeron/server/TradeChecker.hpp"

#include <algorithm>
#include <functional>
#include <limits>
#include <utility>

namespace org::limitless::riskeron::server {

namespace {

void add(const std::span<double> sum, const std::span<const double> values)
{
    std::ranges::transform(sum, values, sum.begin(), std::plus<>());
}

void addScaled(const std::span<double> sum, const UnitPnl& unit, const double quantity)
{
    const double size = quantity * unit.scale;
    const float* const values = unit.values.data();
    for (std::size_t scenario = 0; scenario < sum.size(); ++scenario)
    {
        sum[scenario] += size * static_cast<double>(values[scenario]);
    }
}

// The tail of an account or a group.
template<typename Holder>
const TailRisk& tailOf(Holder& holder)
{
    if (!holder.tail)
    {
        holder.tail = tailRisk(holder.pnl);
    }
    return *holder.tail;
}

} // namespace

TradeChecker::TradeChecker(const Cut& cut, RiskModel model, std::shared_ptr<const ScenarioPricer> pricer, PnlMatrix pnl,
                           const std::size_t unitBytes) :
  m_cut(cut),
  m_model(std::move(model)),
  m_pricer(std::move(pricer)),
  m_unitCapacity(std::max<std::size_t>(unitBytes / (sizeof(float) * m_pricer->scenarioCount()), 1)),
  m_pnl(std::move(pnl))
{
    for (const std::uint32_t id : m_cut.inputs->scenarios->underlyingIds)
    {
        m_underlyings.emplace(id, static_cast<std::uint32_t>(m_underlyings.size()));
    }
}

void TradeChecker::prepare(const CheckContext& context, const std::size_t bytes)
{
    if (context.accounts == nullptr)
    {
        return;
    }
    const Accounts& accounts = *context.accounts;
    std::set<std::uint32_t> parents;
    for (const auto& [id, definition] : accounts.definitions())
    {
        if (definition.parentId)
        {
            parents.insert(*definition.parentId);
        }
    }
    // Found in one pass, because membersOf() looks at every account for each limit. Those that hold nothing do not
    // count for the sum, and are added by their first fill.
    std::map<RiskSubject, std::vector<std::uint32_t>> members;
    for (const std::uint32_t id : m_model.accountIds)
    {
        for (const auto& [subject, limits] : accounts.limitsOver(id))
        {
            if (subject.isBook || parents.contains(subject.accountId))
            {
                members[subject].push_back(id);
            }
            else
            {
                m_groups[subject].isOneAccount = true;
            }
        }
    }
    std::vector<const std::pair<const RiskSubject, std::vector<std::uint32_t>>*> largest;
    for (const auto& entry : members)
    {
        largest.push_back(&entry);
    }
    std::ranges::stable_sort(largest, [](const auto* a, const auto* b) {
        return std::pair(a->first.isBook, a->second.size()) > std::pair(b->first.isBook, b->second.size());
    });
    // One sum of the positions and one of the orders.
    const std::size_t count = std::min(largest.size(), bytes / (2 * sizeof(double) * m_pricer->scenarioCount()));
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto& [subject, ids] = *largest[i];
        Group group;
        group.pnl.assign(m_pricer->scenarioCount(), 0.0);
        for (const std::uint32_t id : ids)
        {
            add(group.pnl, account(id).pnl); // the cut's own positions, so there is nothing to update
        }
        static_cast<void>(tailOf(group));
        m_groups.emplace(subject, std::move(group));
        static_cast<void>(worstOf(subject, context.open, *m_cut.inputs, accounts));
    }
}

std::optional<CheckedTrade> TradeChecker::check(const std::uint32_t accountId, const std::uint32_t instrumentId,
                                                const std::int64_t quantity, const RiskInputs& inputs,
                                                const Accounts& accounts, const OpenOrders::Quantities& open)
{
    const auto traded = instrument(instrumentId, inputs);
    if (!traded)
    {
        return std::nullopt;
    }
    Account* const own = updated(accountId, inputs, accounts);
    if (own == nullptr)
    {
        return std::nullopt;
    }
    const auto unit = unitOf(instrumentId, *traded);
    const auto tailWithTrade = [&](const std::span<const double> pnl) {
        m_after.assign(pnl.begin(), pnl.end());
        addScaled(m_after, *unit, static_cast<double>(quantity));
        return tailRisk(m_after);
    };

    const Portfolio alone{ 1, { *traded }, { { 0, 0, quantity } } };
    CheckedTrade checked;
    checked.impact = { tailOf(*own), tailWithTrade(own->pnl), exposures(alone, m_model.market).front() };
    if (!accounts.isDefined(accountId))
    {
        return checked; // it is under no limit, because it may not trade
    }
    for (const auto& [subject, limits] : accounts.limitsOver(accountId))
    {
        Group* const group = updatedGroup(subject, inputs, accounts);
        if (group == nullptr)
        {
            return std::nullopt;
        }
        const Worst* const worst = worstOf(subject, open, inputs, accounts);
        if (worst == nullptr)
        {
            return std::nullopt;
        }
        const std::span<const double> pnl = group->isOneAccount ? own->pnl : std::span<double>(group->pnl);
        const TailRisk held = group->isOneAccount ? checked.impact.before : tailOf(*group);
        if (worst->pnl.empty())
        {
            const TailRisk withTrade = group->isOneAccount ? checked.impact.after : tailWithTrade(pnl);
            checked.levels.push_back({ subject, limits, held, held, withTrade });
        }
        else
        {
            m_after.assign(pnl.begin(), pnl.end());
            add(m_after, worst->pnl);
            const TailRisk before = tailRisk(m_after);
            addScaled(m_after, *unit, static_cast<double>(quantity));
            checked.levels.push_back({ subject, limits, held, before, tailRisk(m_after) });
        }
    }
    return checked;
}

const TradeChecker::Worst* TradeChecker::worstOf(const RiskSubject& subject, const OpenOrders::Quantities& open,
                                                 const RiskInputs& inputs, const Accounts& accounts)
{
    // By instrument, whoever has the orders. As doubles, because the sum of many int64 need not be one.
    std::map<std::uint32_t, std::pair<double, double>> totals;
    for (const auto& [key, quantity] : open)
    {
        if (subject.isBook || accounts.isWithin(key.first, subject.accountId))
        {
            auto& [bought, sold] = totals[key.second];
            bought += static_cast<double>(quantity.bought);
            sold += static_cast<double>(quantity.sold);
        }
    }
    auto& worst = m_worst[subject];
    if (totals.empty())
    {
        worst = {}; // which also leaves nothing of the rounding below
        return &worst;
    }
    // Only what has changed since the last time, which is an order or two of perhaps thousands.
    std::map<std::uint32_t, std::pair<double, double>> changes;
    for (const auto& [instrumentId, total] : totals)
    {
        if (!instrument(instrumentId, inputs))
        {
            return nullptr;
        }
        const auto known = worst.totals.find(instrumentId);
        const auto before = known != worst.totals.end() ? known->second : std::pair(0.0, 0.0);
        if (total != before)
        {
            changes[instrumentId] = { total.first - before.first, total.second - before.second };
        }
    }
    for (const auto& [instrumentId, before] : worst.totals)
    {
        if (!totals.contains(instrumentId))
        {
            changes[instrumentId] = { -before.first, -before.second };
        }
    }
    worst.pnl.resize(m_pricer->scenarioCount(), 0.0);
    for (const auto& [instrumentId, change] : changes)
    {
        const auto listed = instrument(instrumentId, inputs);
        if (!listed)
        {
            worst = {}; // a part of the changes may be in it
            return nullptr;
        }
        const auto unit = unitOf(instrumentId, *listed);
        const double bought = change.first * unit->scale;
        const double sold = change.second * unit->scale;
        const float* const values = unit->values.data();
        double* const pnl = worst.pnl.data();
        for (std::size_t scenario = 0; scenario < unit->values.size(); ++scenario)
        {
            const double value = values[scenario];
            pnl[scenario] += bought * std::min(value, 0.0) - sold * std::max(value, 0.0);
        }
    }
    worst.totals = std::move(totals);
    return &worst;
}

void TradeChecker::onFill(const std::uint32_t accountId)
{
    if (!m_groups.empty())
    {
        m_filled.insert(accountId);
    }
}

void TradeChecker::forgetGroups()
{
    m_groups.clear();
    m_worst.clear();
    m_filled.clear();
}

TradeChecker::Account* TradeChecker::updated(const std::uint32_t accountId, const RiskInputs& inputs,
                                             const Accounts& accounts)
{
    auto& own = account(accountId);
    // A position that was closed stays in the inputs as 0, so none is missed.
    for (auto held = inputs.positions.lower_bound({ accountId, 0 });
         held != inputs.positions.end() && held->first.first == accountId; ++held)
    {
        auto& known = own.positions[held->first.second];
        if (known == held->second && known == 0)
        {
            continue;
        }
        const auto listed = instrument(held->first.second, inputs);
        if (!listed)
        {
            return nullptr;
        }
        if (known == held->second)
        {
            continue;
        }
        const auto unit = unitOf(held->first.second, *listed);
        // Subtracted as doubles, because the difference of two int64 need not be one.
        const double change = static_cast<double>(held->second) - static_cast<double>(known);
        known = held->second;
        addScaled(own.pnl, *unit, change);
        own.tail.reset();
        for (auto& [subject, group] : m_groups)
        {
            if (!group.isOneAccount && (subject.isBook || accounts.isWithin(accountId, subject.accountId)))
            {
                addScaled(group.pnl, *unit, change);
                group.tail.reset();
            }
        }
    }
    return &own;
}

TradeChecker::Group* TradeChecker::updatedGroup(const RiskSubject& subject, const RiskInputs& inputs,
                                                const Accounts& accounts)
{
    while (!m_filled.empty())
    {
        if (updated(*m_filled.begin(), inputs, accounts) == nullptr)
        {
            return nullptr;
        }
        m_filled.erase(m_filled.begin());
    }
    if (const auto found = m_groups.find(subject); found != m_groups.end())
    {
        return &found->second;
    }

    Group group;
    const auto& positions = inputs.positions;
    std::vector<std::uint32_t> members;
    if (subject.isBook)
    {
        for (auto held = positions.begin(); held != positions.end();
             held = positions.upper_bound({ held->first.first, std::numeric_limits<std::uint32_t>::max() }))
        {
            members.push_back(held->first.first);
        }
    }
    else
    {
        members = accounts.membersOf(subject.accountId);
        group.isOneAccount = members.size() == 1;
    }
    if (!group.isOneAccount)
    {
        group.pnl.assign(m_pricer->scenarioCount(), 0.0);
        for (const std::uint32_t member : members)
        {
            const auto held = positions.lower_bound({ member, 0 });
            if (held == positions.end() || held->first.first != member)
            {
                continue; // it has never traded; its first fill adds it
            }
            const Account* const own = updated(member, inputs, accounts);
            if (own == nullptr)
            {
                return nullptr;
            }
            add(group.pnl, own->pnl);
        }
    }
    return &m_groups.emplace(subject, std::move(group)).first->second;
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
            own.pnl = m_pnl.account(static_cast<std::size_t>(found - ids.begin()));
            const auto& positions = m_cut.inputs->positions;
            for (auto held = positions.lower_bound({ accountId, 0 });
                 held != positions.end() && held->first.first == accountId; ++held)
            {
                own.positions.emplace(held->first.second, held->second);
            }
        }
        else
        {
            own.ownPnl.assign(m_pricer->scenarioCount(), 0.0);
            own.pnl = own.ownPnl;
        }
    }
    return own;
}

std::shared_ptr<const UnitPnl> TradeChecker::unitOf(const std::uint32_t instrumentId, const Instrument& listed)
{
    if (const auto found = m_units.find(instrumentId); found != m_units.end())
    {
        return found->second;
    }
    auto unit = std::make_shared<const UnitPnl>(m_pricer->price(listed, m_model.market[listed.underlying]));
    if (m_units.size() >= m_unitCapacity)
    {
        m_units.clear(); // whoever still uses one shares it
    }
    m_units.emplace(instrumentId, unit);
    return unit;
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
    if (underlying == m_underlyings.end() || !m_cut.inputs->hasPrice(instrumentId))
    {
        return std::nullopt;
    }
    return instrumentOf(*m_cut.inputs, instrumentId, underlying->second, m_cut.valuationTimeNs);
}

} // namespace org::limitless::riskeron::server
