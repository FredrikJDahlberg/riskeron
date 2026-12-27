#include "org/limitless/riskeron/server/ScenarioBook.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace org::limitless::riskeron::server {

namespace {

// Half of what an int64 holds. The other half is far more than `reach` can be wrong by: it rounds sums of numbers up to
// this size, by about 500 each time.
constexpr double LARGEST_SUM = 4.6e18;

void addTimes(std::vector<std::uint64_t>& sum, const std::vector<std::uint64_t>& values, const std::uint64_t quantity)
{
    if (quantity == 0)
    {
        return;
    }
    sum.resize(values.size(), 0);
    std::uint64_t* const sums = sum.data();
    const std::uint64_t* const terms = values.data();
    for (std::size_t scenario = 0; scenario < values.size(); ++scenario)
    {
        sums[scenario] += quantity * terms[scenario];
    }
}

} // namespace

bool ScenarioBook::Sum::isUsable() const
{
    return unusable == 0 && reach <= LARGEST_SUM;
}

ScenarioBook::ScenarioBook(std::shared_ptr<const ScenarioPricer> pricer,
                           const std::vector<std::uint32_t>& underlyingIds, const std::int64_t valuationTimeNs,
                           const double priceLimit) :
  m_pricer(std::move(pricer)),
  m_valuationTimeNs(valuationTimeNs),
  m_priceLimit(priceLimit)
{
    for (const std::uint32_t id : underlyingIds)
    {
        m_underlyings.emplace(id, static_cast<std::uint32_t>(m_underlyings.size()));
    }
}

void ScenarioBook::setInstrument(const std::uint32_t instrumentId, const ListedInstrument& listed)
{
    auto& instrument = m_instruments[instrumentId];
    if (instrument.listed == listed)
    {
        return;
    }
    if (instrument.listed)
    {
        m_listedOn[instrument.listed->underlyingId].erase(instrumentId);
        if (instrument.listed->underlyingId != listed.underlyingId || instrument.listed->type != listed.type)
        {
            instrument.futurePrice = 0.0; // as in RiskState
        }
    }
    m_listedOn[listed.underlyingId].insert(instrumentId);
    instrument.listed = listed;
    instrument.isScalable = false; // its underlying may be another
    reprice(instrument);
}

void ScenarioBook::setMarket(const std::uint32_t underlyingId, const UnderlyingMarket& market)
{
    m_market.insert_or_assign(underlyingId, market);
    if (const auto found = m_listedOn.find(underlyingId); found != m_listedOn.end())
    {
        for (const std::uint32_t instrumentId : found->second)
        {
            if (auto& instrument = m_instruments.at(instrumentId); hasMoved(instrument, m_priceLimit))
            {
                reprice(instrument);
            }
        }
    }
}

void ScenarioBook::setFuturePrice(const std::uint32_t instrumentId, const double price)
{
    auto& instrument = m_instruments[instrumentId];
    instrument.futurePrice = price;
    if (hasMoved(instrument, m_priceLimit))
    {
        reprice(instrument);
    }
}

void ScenarioBook::setValuationTime(const std::int64_t valuationTimeNs)
{
    if (m_valuationTimeNs == valuationTimeNs)
    {
        return;
    }
    m_valuationTimeNs = valuationTimeNs;
    for (auto& [id, instrument] : m_instruments)
    {
        if (instrument.listed && instrument.listed->type != InstrumentType::Underlying)
        {
            reprice(instrument);
        }
    }
}

void ScenarioBook::refresh()
{
    for (auto& [id, instrument] : m_instruments)
    {
        if (hasMoved(instrument, 0.0))
        {
            reprice(instrument);
        }
    }
}

bool ScenarioBook::hasMoved(const Priced& instrument, const double limit) const
{
    if (instrument.unit.values.empty())
    {
        return true; // it may have a price now
    }
    if (instrument.listed->type == InstrumentType::Future)
    {
        return std::abs(instrument.futurePrice - instrument.usedFuturePrice) / instrument.usedFuturePrice > limit;
    }
    const auto& market = m_market.at(instrument.listed->underlyingId);
    const auto& used = instrument.used;
    double move = std::abs(market.spot - used.spot) / used.spot;
    if (instrument.listed->type == InstrumentType::Underlying)
    {
        return move > limit;
    }
    if (market.rate != used.rate || market.dividendYield != used.dividendYield)
    {
        return true;
    }
    // No option gains or loses more with volatility than 0.4 * spot * sqrt(time) for each unit of it.
    const double years = std::max(instrumentOf(*instrument.listed, 0, m_valuationTimeNs, 0.0).expiryYears, 0.0);
    move += 0.4 * std::sqrt(years) * std::abs(market.volatility - used.volatility);
    return move > limit;
}

bool ScenarioBook::hasOrders(const Priced& instrument)
{
    return std::ranges::any_of(instrument.amounts,
                               [](const auto& entry) { return entry.second.bought != 0 || entry.second.sold != 0; });
}

void ScenarioBook::setPosition(const std::uint32_t accountId, const std::uint32_t instrumentId,
                               const std::int64_t quantity)
{
    changeAccount(accountId, instrumentId, { quantity - amountsOf(accountId, instrumentId).held, 0, 0 });
}

void ScenarioBook::setOpenOrders(const std::uint32_t accountId, const std::uint32_t instrumentId,
                                 const OpenQuantity& open)
{
    const Amounts before = amountsOf(accountId, instrumentId);
    changeAccount(accountId, instrumentId, { 0, open.bought - before.bought, open.sold - before.sold });
}

void ScenarioBook::setAccounts(const Accounts& accounts)
{
    std::map<std::uint32_t, std::vector<Holder>> before;
    for (const auto& [accountId, instrumentIds] : m_instrumentsOf)
    {
        before.emplace(accountId, holdersOver(accountId));
    }
    m_accounts = accounts;
    m_groups.clear();
    for (const auto& [id, definition] : m_accounts.definitions())
    {
        if (definition.parentId && m_accounts.definitions().at(*definition.parentId).limits.isLimited())
        {
            m_groups.insert(*definition.parentId);
        }
    }
    for (const auto& [accountId, old] : before)
    {
        const auto now = holdersOver(accountId);
        if (now == old)
        {
            continue;
        }
        for (const std::uint32_t instrumentId : m_instrumentsOf.at(accountId))
        {
            auto& instrument = m_instruments.at(instrumentId);
            const Amounts own = amountsOf(accountId, instrumentId);
            clearUnits(own.bought != 0 || own.sold != 0);
            addUnits(instrument, 1);
            for (const auto& holder : old)
            {
                if (std::ranges::count(now, holder) == 0)
                {
                    change(instrument, holder, { -own.held, -own.bought, -own.sold });
                }
            }
            for (const auto& holder : now)
            {
                if (std::ranges::count(old, holder) == 0)
                {
                    change(instrument, holder, own);
                }
            }
        }
    }
}

std::optional<std::vector<double>> ScenarioBook::heldPnl(const Holder& holder) const
{
    return pnlOf(holder, &Totals::held);
}

std::optional<std::vector<double>> ScenarioBook::worstOrderPnl(const Holder& holder) const
{
    return pnlOf(holder, &Totals::worst);
}

std::optional<TailRisk> ScenarioBook::tailOf(const Holder& holder)
{
    const auto found = m_totals.find(holder);
    if (found == m_totals.end())
    {
        return TailRisk{};
    }
    auto& totals = found->second;
    if (!totals.tail)
    {
        if (const auto pnl = heldPnl(holder))
        {
            totals.tail = tailRisk(*pnl);
        }
    }
    return totals.tail;
}

std::vector<Holder> ScenarioBook::holders() const
{
    std::vector<Holder> holders;
    for (const auto& [holder, totals] : m_totals)
    {
        holders.push_back(holder);
    }
    return holders;
}

std::optional<std::vector<double>> ScenarioBook::pnlOf(const Holder& holder, Sum Totals::* const sum) const
{
    std::vector<double> pnl(m_pricer->scenarioCount(), 0.0);
    const auto found = m_totals.find(holder);
    if (found == m_totals.end())
    {
        return pnl;
    }
    const Sum& profits = found->second.*sum;
    if (!profits.isUsable())
    {
        return std::nullopt;
    }
    std::ranges::transform(profits.pnl, pnl.begin(), [](const std::uint64_t units) {
        return static_cast<double>(static_cast<std::int64_t>(units)) * UNIT;
    });
    return pnl;
}

// The book and the groups that an account is in.
std::vector<Holder> ScenarioBook::holdersOver(const std::uint32_t accountId) const
{
    std::vector<Holder> holders{ { Holder::Kind::Book, 0 } };
    const auto& definitions = m_accounts.definitions();
    for (std::optional<std::uint32_t> id = accountId; id;)
    {
        if (m_groups.contains(*id))
        {
            holders.push_back({ Holder::Kind::Group, *id });
        }
        const auto found = definitions.find(*id);
        id = found != definitions.end() ? found->second.parentId : std::nullopt;
    }
    return holders;
}

ScenarioBook::Amounts ScenarioBook::amountsOf(const std::uint32_t accountId, const std::uint32_t instrumentId) const
{
    const auto instrument = m_instruments.find(instrumentId);
    if (instrument == m_instruments.end())
    {
        return {};
    }
    const auto& amounts = instrument->second.amounts;
    const auto found = amounts.find({ Holder::Kind::Account, accountId });
    return found != amounts.end() ? found->second : Amounts{};
}

void ScenarioBook::changeAccount(const std::uint32_t accountId, const std::uint32_t instrumentId, const Amounts& by)
{
    if (by.isNothing())
    {
        return;
    }
    auto& instrument = m_instruments[instrumentId];
    if (instrument.amounts.empty())
    {
        price(instrument);
    }
    clearUnits(by.bought != 0 || by.sold != 0);
    addUnits(instrument, 1);
    change(instrument, { Holder::Kind::Account, accountId }, by);
    for (const auto& holder : holdersOver(accountId))
    {
        change(instrument, holder, by);
    }

    auto& instruments = m_instrumentsOf[accountId];
    if (instrument.amounts.contains({ Holder::Kind::Account, accountId }))
    {
        instruments.insert(instrumentId);
        return;
    }
    instruments.erase(instrumentId);
    if (instruments.empty())
    {
        m_instrumentsOf.erase(accountId);
    }
    if (instrument.amounts.empty())
    {
        instrument.unit = {};
    }
}

void ScenarioBook::change(Priced& instrument, const Holder& holder, const Amounts& by)
{
    const auto [entry, isNew] = instrument.amounts.try_emplace(holder);
    auto& amounts = entry->second;
    auto& totals = m_totals[holder];
    totals.instruments += isNew ? 1 : 0;
    weigh(totals, instrument, amounts, false);
    amounts.held += by.held;
    amounts.bought += by.bought;
    amounts.sold += by.sold;
    weigh(totals, instrument, amounts, true);
    addPnl(totals, by);
    if (amounts.isNothing())
    {
        instrument.amounts.erase(entry);
        if (--totals.instruments == 0)
        {
            m_totals.erase(holder);
        }
    }
}

// Prices anew, and moves everyone who has the instrument from the old profits to the new ones.
void ScenarioBook::reprice(Priced& instrument)
{
    if (instrument.amounts.empty())
    {
        return; // the first to have it has it priced
    }
    for (const auto& [holder, amounts] : instrument.amounts)
    {
        weigh(m_totals.at(holder), instrument, amounts, false);
    }
    clearUnits(hasOrders(instrument));
    addUnits(instrument, std::uint64_t{ 0 } - 1);
    if (!rescale(instrument))
    {
        price(instrument);
    }
    addUnits(instrument, 1);
    for (const auto& [holder, amounts] : instrument.amounts)
    {
        auto& totals = m_totals.at(holder);
        weigh(totals, instrument, amounts, true);
        addPnl(totals, amounts);
    }
}

// The returns of a stock or a future are those of the scenarios, whatever its price. False if there is more to do.
bool ScenarioBook::rescale(Priced& instrument) const
{
    if (instrument.unit.values.empty() || !instrument.isScalable)
    {
        return false;
    }
    const auto& market = m_market.at(instrument.listed->underlyingId);
    const double scale =
        ScenarioPricer::scaleOf(instrumentOf(*instrument.listed, 0, m_valuationTimeNs, instrument.futurePrice), market);
    if (!(scale / UNIT * instrument.largestValue <= LARGEST_SUM))
    {
        return false;
    }
    instrument.unit.scale = scale;
    instrument.used = market;
    instrument.usedFuturePrice = instrument.futurePrice;
    instrument.largest = scale / UNIT * instrument.largestValue + 1.0;
    return true;
}

void ScenarioBook::price(Priced& instrument) const
{
    instrument.unit = {};
    instrument.largest = 0.0;
    if (!instrument.listed)
    {
        return;
    }
    const auto underlying = m_underlyings.find(instrument.listed->underlyingId);
    const auto market = m_market.find(instrument.listed->underlyingId);
    const bool lacksPrice = instrument.listed->type == InstrumentType::Future && instrument.futurePrice == 0.0;
    if (underlying == m_underlyings.end() || market == m_market.end() || lacksPrice)
    {
        return;
    }
    const auto listed = instrumentOf(*instrument.listed, underlying->second, m_valuationTimeNs, instrument.futurePrice);
    auto unit = m_pricer->price(listed, market->second);
    double largestValue = 0.0;
    bool isFinite = std::isfinite(unit.scale);
    for (const float value : unit.values)
    {
        largestValue = std::max(largestValue, std::abs(static_cast<double>(value)));
        isFinite = isFinite && std::isfinite(value);
    }
    if (isFinite && unit.scale / UNIT * largestValue <= LARGEST_SUM)
    {
        instrument.unit = std::move(unit);
        instrument.used = market->second;
        instrument.usedFuturePrice = instrument.futurePrice;
        instrument.isScalable = !isOption(listed.type);
        instrument.largestValue = largestValue;
        instrument.largest = instrument.unit.scale / UNIT * largestValue + 1.0; // for the rounding
    }
}

void ScenarioBook::clearUnits(const bool withLosses)
{
    m_units.all.assign(m_pricer->scenarioCount(), 0);
    m_units.hasLosses = withLosses;
    if (withLosses)
    {
        m_units.losses.assign(m_pricer->scenarioCount(), 0);
    }
}

void ScenarioBook::addUnits(const Priced& instrument, const std::uint64_t times)
{
    const double size = instrument.unit.scale / UNIT;
    const auto& values = instrument.unit.values;
    const auto profitIn = [&](const std::size_t scenario) {
        return static_cast<std::int64_t>(std::llrint(size * static_cast<double>(values[scenario])));
    };
    std::uint64_t* const all = m_units.all.data();
    for (std::size_t scenario = 0; scenario < values.size(); ++scenario)
    {
        all[scenario] += times * static_cast<std::uint64_t>(profitIn(scenario));
    }
    if (m_units.hasLosses)
    {
        std::uint64_t* const losses = m_units.losses.data();
        for (std::size_t scenario = 0; scenario < values.size(); ++scenario)
        {
            losses[scenario] += times * static_cast<std::uint64_t>(std::min<std::int64_t>(profitIn(scenario), 0));
        }
    }
}

void ScenarioBook::addPnl(Totals& totals, const Amounts& amounts) const
{
    if (amounts.held != 0)
    {
        addTimes(totals.held.pnl, m_units.all, static_cast<std::uint64_t>(amounts.held));
        totals.tail.reset();
    }
    // What is bought loses with the losses, and what is sold with the gains, which are all less the losses.
    if (amounts.bought != 0 || amounts.sold != 0)
    {
        addTimes(totals.worst.pnl, m_units.losses, static_cast<std::uint64_t>(amounts.bought + amounts.sold));
        addTimes(totals.worst.pnl, m_units.all, static_cast<std::uint64_t>(-amounts.sold));
    }
}

void ScenarioBook::weigh(Totals& totals, const Priced& instrument, const Amounts& amounts, const bool isAdded)
{
    const auto count = [&](Sum& sum, const Quantity quantity) {
        if (quantity == 0)
        {
            return;
        }
        const double reach = std::abs(static_cast<double>(quantity)) * instrument.largest;
        if (instrument.unit.values.empty() || reach > LARGEST_SUM)
        {
            sum.unusable += isAdded ? 1 : std::size_t{ 0 } - 1;
        }
        else
        {
            sum.reach += isAdded ? reach : -reach;
        }
    };
    count(totals.held, amounts.held);
    count(totals.worst, amounts.bought + amounts.sold);
    if (totals.held.unusable != 0)
    {
        totals.tail.reset();
    }
}

} // namespace org::limitless::riskeron::server
