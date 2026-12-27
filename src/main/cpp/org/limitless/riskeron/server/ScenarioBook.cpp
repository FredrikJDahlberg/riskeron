#include "org/limitless/riskeron/server/ScenarioBook.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace org::limitless::riskeron::server {

namespace {

// Half of what an int64 holds. The other half is far more than `reach` can be wrong by: it rounds sums of numbers up to
// this size, by about 500 each time.
constexpr double LARGEST_SUM = 4.6e18;

Exposure exposureOf(Instrument instrument, const UnderlyingMarket& market)
{
    instrument.underlying = 0;
    return exposures({ 1, { instrument }, { { 0, 0, 1 } } }, { market }).front();
}

void addTimes(Exposure& sum, const Exposure& one, const double quantity)
{
    sum.value += quantity * one.value;
    sum.delta += quantity * one.delta;
    sum.gamma += quantity * one.gamma;
    sum.vega += quantity * one.vega;
    sum.theta += quantity * one.theta;
}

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

struct ScenarioBook::Mailbox
{
    std::mutex mutex;
    std::vector<std::shared_ptr<Repricing>> done;
    bool isClosed = false; // the book is gone. What is done has the mailbox too, so left here it would never be freed.
};

// Made and taken in by the book's thread. In between it belongs to the executor's threads, which only read what the
// book shares with it: units, which nobody changes, and amounts, which the book copies before a change.
struct ScenarioBook::Repricing : std::enable_shared_from_this<Repricing>
{
    struct Entry
    {
        Priced* instrument; // for the book's thread alone: the book may be gone
        Instrument listed;
        Unit before;
        std::shared_ptr<const AmountsOf> amounts;
        Unit after;
    };

    // The work of one that takes part.
    struct Part
    {
        Units units;
        std::map<Holder, Sums> sums;
    };

    static constexpr std::size_t STEP = 8; // instruments, under a millisecond

    std::uint32_t underlyingId = 0;
    UnderlyingMarket market;
    std::shared_ptr<const ScenarioPricer> pricer;
    std::shared_ptr<Mailbox> mailbox;
    std::vector<Entry> entries;

    std::atomic<std::size_t> next = 0;
    std::atomic<std::size_t> parts = 0; // that are not finished
    std::atomic<bool> isGivenUp = false;
    std::atomic<bool> hasFailed = false;
    std::mutex mutex;
    std::map<Holder, Sums> sums; // by how much they change

    // Does a step. Returns whether there is more to do.
    bool work(Part& part) noexcept
    {
        try
        {
            for (std::size_t i = 0; i < STEP; ++i)
            {
                const std::size_t index = next.fetch_add(1);
                if (index >= entries.size() || isGivenUp)
                {
                    finish(part);
                    return false;
                }
                auto& entry = entries[index];
                auto after = rescaled(entry.before, entry.listed, market);
                entry.after = after ? std::move(*after) : unitOf(*pricer, entry.listed, market);
                shift(part.sums, part.units, pricer->scenarioCount(), entry.before, entry.after, *entry.amounts);
            }
            return true;
        }
        catch (...)
        {
            hasFailed = true;
            isGivenUp = true;
        }
        leave();
        return false;
    }

    void finish(Part& part)
    {
        {
            const std::lock_guard lock(mutex);
            if (sums.empty())
            {
                sums = std::move(part.sums);
            }
            else
            {
                for (const auto& [holder, by] : part.sums)
                {
                    addSum(sums[holder].held, by.held);
                    addSum(sums[holder].worst, by.worst);
                }
            }
        }
        leave();
    }

    void leave() noexcept
    {
        if (parts.fetch_sub(1) == 1)
        {
            const std::lock_guard lock(mailbox->mutex);
            if (!mailbox->isClosed)
            {
                mailbox->done.push_back(shared_from_this()); // there is room reserved
            }
        }
    }
};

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

ScenarioBook::~ScenarioBook()
{
    for (const auto& [id, due] : m_due)
    {
        if (due.repricing != nullptr)
        {
            due.repricing->isGivenUp = true;
        }
    }
    if (m_mailbox != nullptr)
    {
        std::vector<std::shared_ptr<Repricing>> done; // freed after the lock
        const std::lock_guard lock(m_mailbox->mutex);
        m_mailbox->isClosed = true;
        done.swap(m_mailbox->done);
    }
}

void ScenarioBook::priceOn(Executor& executor)
{
    m_executor = &executor;
    m_mailbox = std::make_shared<Mailbox>();
    m_mailbox->done.reserve(LARGEST_REPRICING_COUNT);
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
    instrument.unit.isScalable = false; // its underlying may be another
    reprice(instrument);
}

void ScenarioBook::setMarket(const std::uint32_t underlyingId, const UnderlyingMarket& market, const std::int64_t seqNo)
{
    m_market.insert_or_assign(underlyingId, market);
    if (const auto due = m_due.find(underlyingId);
        due != m_due.end() && due->second.repricing != nullptr && !due->second.next)
    {
        // Even if it has not moved from what the units are of: they are about to be of something else.
        due->second.next = seqNo;
    }
    const auto found = m_listedOn.find(underlyingId);
    if (found == m_listedOn.end())
    {
        return;
    }
    bool isDue = false;
    for (const std::uint32_t instrumentId : found->second)
    {
        auto& instrument = m_instruments.at(instrumentId);
        if (instrument.amounts->empty() || !hasMoved(instrument, m_priceLimit))
        {
            continue;
        }
        if (m_executor != nullptr && instrument.unit.values != nullptr)
        {
            isDue = true;
        }
        else
        {
            reprice(instrument); // at once, as those who have it lack figures until then
        }
    }
    if (!isDue)
    {
        return;
    }
    if (m_due.try_emplace(underlyingId, Due{ nullptr, seqNo, {} }).second)
    {
        m_turns.push_back(underlyingId);
        startRepricing();
    }
}

void ScenarioBook::startRepricing()
{
    while (!m_turns.empty() && m_due.size() - m_turns.size() < LARGEST_REPRICING_COUNT)
    {
        const std::uint32_t underlyingId = m_turns.front();
        m_turns.pop_front();
        const auto repricing = std::make_shared<Repricing>();
        repricing->underlyingId = underlyingId;
        repricing->market = m_market.at(underlyingId);
        repricing->pricer = m_pricer;
        repricing->mailbox = m_mailbox;
        for (const std::uint32_t instrumentId : m_listedOn.at(underlyingId))
        {
            auto& instrument = m_instruments.at(instrumentId);
            if (instrument.unit.values != nullptr && hasMoved(instrument, m_priceLimit))
            {
                repricing->entries.push_back({ &instrument,
                                               instrumentOf(*instrument.listed, m_underlyings.at(underlyingId),
                                                            m_valuationTimeNs, instrument.futurePrice),
                                               instrument.unit,
                                               instrument.amounts,
                                               {} });
                instrument.repricing = repricing.get();
                instrument.isShared = true;
            }
        }
        if (repricing->entries.empty())
        {
            m_due.erase(underlyingId); // it has moved back, or nobody has anything on it any more
            continue;
        }
        m_due.at(underlyingId).repricing = repricing;
        const std::size_t steps = (repricing->entries.size() + Repricing::STEP - 1) / Repricing::STEP;
        const std::size_t parts = std::min<std::size_t>(steps, m_executor->width());
        repricing->parts = parts;
        for (std::size_t i = 0; i < parts; ++i)
        {
            m_executor->submit(
                [repricing, part = std::make_shared<Repricing::Part>()] { return repricing->work(*part); });
        }
    }
}

bool ScenarioBook::takeIn()
{
    if (m_due.empty())
    {
        return false;
    }
    std::shared_ptr<Repricing> repricing;
    {
        const std::lock_guard lock(m_mailbox->mutex);
        if (m_mailbox->done.empty())
        {
            return false;
        }
        repricing = std::move(m_mailbox->done.front());
        m_mailbox->done.erase(m_mailbox->done.begin());
    }
    if (repricing->hasFailed)
    {
        throw std::runtime_error("new prices could not be worked out");
    }
    auto& sums = repricing->sums;
    const std::size_t scenarioCount = m_pricer->scenarioCount();
    for (auto& entry : repricing->entries)
    {
        auto& instrument = *entry.instrument;
        const bool isWanted = instrument.repricing == repricing.get();
        if (!isWanted)
        {
            // It got another unit in the meantime, with which everyone's sums are up to date.
            shift(sums, m_units, scenarioCount, entry.after, entry.before, *entry.amounts);
            continue;
        }
        if (!instrument.isShared)
        {
            // Fills or orders came in the meantime. They are in the sums at the old prices.
            AmountsOf before;
            AmountsOf now;
            for (const auto& [holder, amounts] : *entry.amounts)
            {
                const auto found = instrument.amounts->find(holder);
                if (found == instrument.amounts->end() || !(found->second == amounts))
                {
                    before.emplace(holder, amounts);
                }
            }
            for (const auto& [holder, amounts] : *instrument.amounts)
            {
                const auto found = entry.amounts->find(holder);
                if (found == entry.amounts->end() || !(found->second == amounts))
                {
                    now.emplace(holder, amounts);
                }
            }
            shift(sums, m_units, scenarioCount, entry.after, entry.before, before);
            shift(sums, m_units, scenarioCount, entry.before, entry.after, now);
        }
        std::swap(instrument.unit, entry.after);
        instrument.repricing = nullptr;
        instrument.isShared = false;
    }
    for (const auto& [holder, by] : sums)
    {
        // Whoever has nothing any more has no sums, and by is then nothing either.
        if (const auto found = m_totals.find(holder); found != m_totals.end())
        {
            auto& totals = found->second;
            addSum(totals.sums.held, by.held);
            addSum(totals.sums.worst, by.worst);
            totals.tail.reset();
            totals.tailWithOrders.reset();
        }
    }

    const std::uint32_t underlyingId = repricing->underlyingId;
    // To free all that takes a while too. What the book goes on sharing is not freed by it.
    m_executor->submit([done = std::move(repricing)]() mutable {
        done.reset();
        return false;
    });
    const auto next = m_due.at(underlyingId).next;
    m_due.erase(underlyingId);
    if (next)
    {
        m_due.emplace(underlyingId, Due{ nullptr, *next, {} });
        m_turns.push_back(underlyingId); // behind the others
    }
    startRepricing();
    return true;
}

std::optional<std::int64_t> ScenarioBook::oldestDue() const
{
    std::optional<std::int64_t> oldest;
    for (const auto& [id, due] : m_due)
    {
        oldest = std::min(oldest.value_or(due.since), due.since);
    }
    return oldest;
}

ScenarioBook::AmountsOf& ScenarioBook::changeable(Priced& instrument)
{
    if (std::exchange(instrument.isShared, false))
    {
        instrument.amounts = std::make_shared<AmountsOf>(*instrument.amounts);
    }
    return *instrument.amounts;
}

void ScenarioBook::withdraw(Priced& instrument)
{
    if (instrument.repricing != nullptr)
    {
        changeable(instrument);
        instrument.repricing = nullptr;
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
    if (instrument.unit.values == nullptr)
    {
        return true; // it may have a price now
    }
    if (instrument.listed->type == InstrumentType::Future)
    {
        return std::abs(instrument.futurePrice - instrument.unit.futurePrice) / instrument.unit.futurePrice > limit;
    }
    const auto& market = m_market.at(instrument.listed->underlyingId);
    const auto& used = instrument.unit.market;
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

bool ScenarioBook::hasOrders(const AmountsOf& amounts)
{
    return std::ranges::any_of(amounts,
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
            clear(m_units, m_pricer->scenarioCount(), own.bought != 0 || own.sold != 0);
            add(m_units, instrument.unit, 1);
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
    return pnlOf(holder, &Sums::held);
}

std::optional<std::vector<double>> ScenarioBook::worstOrderPnl(const Holder& holder) const
{
    return pnlOf(holder, &Sums::worst);
}

std::optional<TailRisk> ScenarioBook::tailOf(const Holder& holder)
{
    const auto found = m_totals.find(holder);
    if (found == m_totals.end())
    {
        return TailRisk{};
    }
    auto& tail = found->second.tail;
    if (!tail)
    {
        tail = tailWith(holder, false, 0, 0.0);
    }
    return tail;
}

std::optional<TailRisk> ScenarioBook::tailWith(const Holder& holder, const bool withOrders, const std::int64_t quantity,
                                               const double largest)
{
    const auto found = m_totals.find(holder);
    const Totals* const totals = found != m_totals.end() ? &found->second : nullptr;
    double reach = std::abs(static_cast<double>(quantity)) * largest;
    const std::uint64_t* held = nullptr;
    const std::uint64_t* worst = nullptr;
    if (totals != nullptr)
    {
        if (!totals->sums.held.isUsable() || (withOrders && !totals->sums.worst.isUsable()))
        {
            return std::nullopt;
        }
        reach += totals->sums.held.reach + (withOrders ? totals->sums.worst.reach : 0.0);
        held = totals->sums.held.pnl.empty() ? nullptr : totals->sums.held.pnl.data();
        worst = !withOrders || totals->sums.worst.pnl.empty() ? nullptr : totals->sums.worst.pnl.data();
    }
    if (reach > LARGEST_SUM)
    {
        return std::nullopt;
    }
    const auto times = static_cast<std::uint64_t>(quantity);
    m_outcomes.resize(m_pricer->scenarioCount());
    for (std::size_t scenario = 0; scenario < m_outcomes.size(); ++scenario)
    {
        std::uint64_t sum = held != nullptr ? held[scenario] : 0;
        sum += worst != nullptr ? worst[scenario] : 0;
        sum += times != 0 ? times * m_units.all[scenario] : 0;
        m_outcomes[scenario] = static_cast<double>(static_cast<std::int64_t>(sum)) * UNIT;
    }
    return tailRisk(m_outcomes);
}

Holder ScenarioBook::holderOf(const RiskSubject& subject) const
{
    if (subject.isBook)
    {
        return { Holder::Kind::Book, 0 };
    }
    // Without anyone below it a limited account is its own group.
    return { m_groups.contains(subject.accountId) ? Holder::Kind::Group : Holder::Kind::Account, subject.accountId };
}

std::optional<CheckedTrade> ScenarioBook::check(const std::uint32_t accountId, const std::uint32_t instrumentId,
                                                const std::int64_t quantity)
{
    const auto found = m_instruments.find(instrumentId);
    if (found == m_instruments.end() || !found->second.listed)
    {
        return std::nullopt;
    }
    // One that nobody has is priced for this check alone.
    Priced alone;
    const bool isHeld = !found->second.amounts->empty();
    if (!isHeld)
    {
        alone.listed = found->second.listed;
        alone.futurePrice = found->second.futurePrice;
        alone.unit = priced(alone);
    }
    const Priced& traded = isHeld ? found->second : alone;
    if (traded.unit.values == nullptr)
    {
        return std::nullopt;
    }
    clear(m_units, m_pricer->scenarioCount(), false);
    add(m_units, traded.unit, 1);

    const Holder own{ Holder::Kind::Account, accountId };
    const auto before = tailOf(own);
    const auto after = tailWith(own, false, quantity, traded.unit.largest);
    if (!before || !after)
    {
        return std::nullopt;
    }
    Exposure trade;
    addTimes(trade, traded.unit.exposure, static_cast<double>(quantity));
    CheckedTrade checked{ { *before, *after, trade }, {} };
    if (!m_accounts.isDefined(accountId))
    {
        return checked; // it is under no limit, because it may not trade
    }
    for (const auto& [subject, limits] : m_accounts.limitsOver(accountId))
    {
        const Holder holder = holderOf(subject);
        const auto held = tailOf(holder);
        const auto totals = m_totals.find(holder);
        std::optional<TailRisk> withOrders = held;
        if (totals != m_totals.end())
        {
            auto& kept = totals->second.tailWithOrders;
            if (!kept)
            {
                kept = totals->second.sums.worst.pnl.empty() ? held : tailWith(holder, true, 0, 0.0);
            }
            withOrders = kept;
        }
        const auto withTrade = tailWith(holder, true, quantity, traded.unit.largest);
        if (!held || !withOrders || !withTrade)
        {
            return std::nullopt;
        }
        checked.levels.push_back({ subject, limits, *held, *withOrders, *withTrade });
    }
    return checked;
}

void ScenarioBook::follow(const RiskInputs& inputs, const Accounts& accounts, const OpenOrders::Quantities& open,
                          const std::int64_t seqNo)
{
    setAccounts(accounts);
    for (const auto& [id, listed] : inputs.instruments)
    {
        setInstrument(id, listed);
        if (listed.type == InstrumentType::Future)
        {
            const auto price = inputs.futurePrices.find(id);
            setFuturePrice(id, price != inputs.futurePrices.end() ? price->second : 0.0);
        }
    }
    for (const auto& [id, market] : inputs.market)
    {
        setMarket(id, market, seqNo);
    }
    for (const auto& [key, quantity] : inputs.positions)
    {
        setPosition(key.first, key.second, quantity);
    }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> closed;
    for (const auto& [accountId, instrumentIds] : m_instrumentsOf)
    {
        for (const std::uint32_t instrumentId : instrumentIds)
        {
            if (!open.contains({ accountId, instrumentId }))
            {
                closed.emplace_back(accountId, instrumentId);
            }
        }
    }
    for (const auto& [accountId, instrumentId] : closed)
    {
        setOpenOrders(accountId, instrumentId, {}); // which it may be already
    }
    for (const auto& [key, quantity] : open)
    {
        setOpenOrders(key.first, key.second, quantity);
    }
}

std::optional<AccountRisk> ScenarioBook::riskOf(const Holder& holder)
{
    const auto tail = tailOf(holder);
    if (!tail)
    {
        return std::nullopt;
    }
    AccountRisk risk{ *tail, {} };
    const auto addFrom = [&](const Priced& instrument) {
        if (const auto found = instrument.amounts->find(holder); found != instrument.amounts->end())
        {
            addTimes(risk.exposure, instrument.unit.exposure, static_cast<double>(found->second.held));
        }
    };
    if (holder.kind != Holder::Kind::Account)
    {
        for (const auto& [id, instrument] : m_instruments)
        {
            addFrom(instrument);
        }
    }
    else if (const auto instruments = m_instrumentsOf.find(holder.accountId); instruments != m_instrumentsOf.end())
    {
        for (const std::uint32_t id : instruments->second)
        {
            addFrom(m_instruments.at(id));
        }
    }
    return risk;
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

std::optional<std::vector<double>> ScenarioBook::pnlOf(const Holder& holder, Sum Sums::* const sum) const
{
    std::vector<double> pnl(m_pricer->scenarioCount(), 0.0);
    const auto found = m_totals.find(holder);
    if (found == m_totals.end())
    {
        return pnl;
    }
    const Sum& profits = found->second.sums.*sum;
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
    const auto& amounts = *instrument->second.amounts;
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
    if (instrument.amounts->empty())
    {
        instrument.unit = priced(instrument);
    }
    clear(m_units, m_pricer->scenarioCount(), by.bought != 0 || by.sold != 0);
    add(m_units, instrument.unit, 1);
    change(instrument, { Holder::Kind::Account, accountId }, by);
    for (const auto& holder : holdersOver(accountId))
    {
        change(instrument, holder, by);
    }

    auto& instruments = m_instrumentsOf[accountId];
    if (instrument.amounts->contains({ Holder::Kind::Account, accountId }))
    {
        instruments.insert(instrumentId);
        return;
    }
    instruments.erase(instrumentId);
    if (instruments.empty())
    {
        m_instrumentsOf.erase(accountId);
    }
    if (instrument.amounts->empty())
    {
        withdraw(instrument);
        instrument.unit = {};
    }
}

void ScenarioBook::change(Priced& instrument, const Holder& holder, const Amounts& by)
{
    auto& amountsOfAll = changeable(instrument);
    const auto [entry, isNew] = amountsOfAll.try_emplace(holder);
    auto& amounts = entry->second;
    auto& totals = m_totals[holder];
    totals.instruments += isNew ? 1 : 0;
    weigh(totals.sums, instrument.unit, amounts, false);
    amounts.held += by.held;
    amounts.bought += by.bought;
    amounts.sold += by.sold;
    weigh(totals.sums, instrument.unit, amounts, true);
    addPnl(totals.sums, m_units, by);
    if (by.held != 0 || totals.sums.held.unusable != 0)
    {
        totals.tail.reset();
    }
    totals.tailWithOrders.reset();
    if (amounts.isNothing())
    {
        amountsOfAll.erase(entry);
        if (--totals.instruments == 0)
        {
            m_totals.erase(holder);
        }
    }
}

// Prices anew, and moves everyone who has the instrument from the old profits to the new ones.
void ScenarioBook::reprice(Priced& instrument)
{
    if (instrument.amounts->empty())
    {
        return; // the first to have it has it priced
    }
    withdraw(instrument);
    const Unit before = std::exchange(instrument.unit, priced(instrument));
    clear(m_units, m_pricer->scenarioCount(), hasOrders(*instrument.amounts));
    add(m_units, before, std::uint64_t{ 0 } - 1);
    add(m_units, instrument.unit, 1);
    for (const auto& [holder, amounts] : *instrument.amounts)
    {
        auto& totals = m_totals.at(holder);
        weigh(totals.sums, before, amounts, false);
        weigh(totals.sums, instrument.unit, amounts, true);
        addPnl(totals.sums, m_units, amounts);
        totals.tail.reset();
        totals.tailWithOrders.reset();
    }
}

ScenarioBook::Unit ScenarioBook::priced(const Priced& instrument) const
{
    if (!instrument.listed)
    {
        return {};
    }
    const auto underlying = m_underlyings.find(instrument.listed->underlyingId);
    const auto market = m_market.find(instrument.listed->underlyingId);
    const bool lacksPrice = instrument.listed->type == InstrumentType::Future && instrument.futurePrice == 0.0;
    if (underlying == m_underlyings.end() || market == m_market.end() || lacksPrice)
    {
        return {};
    }
    const auto listed = instrumentOf(*instrument.listed, underlying->second, m_valuationTimeNs, instrument.futurePrice);
    auto unit = rescaled(instrument.unit, listed, market->second);
    return unit ? std::move(*unit) : unitOf(*m_pricer, listed, market->second);
}

// The returns of a stock or a future are those of the scenarios, whatever its price. Nothing if there is more to do.
std::optional<ScenarioBook::Unit> ScenarioBook::rescaled(const Unit& unit, const Instrument& instrument,
                                                         const UnderlyingMarket& market)
{
    if (unit.values == nullptr || !unit.isScalable)
    {
        return std::nullopt;
    }
    const double scale = ScenarioPricer::scaleOf(instrument, market);
    if (!(scale / UNIT * unit.largestValue <= LARGEST_SUM))
    {
        return std::nullopt;
    }
    Unit now = unit;
    now.scale = scale;
    now.market = market;
    now.futurePrice = instrument.price;
    now.exposure = exposureOf(instrument, market);
    now.largest = scale / UNIT * unit.largestValue + 1.0; // for the rounding
    return now;
}

ScenarioBook::Unit ScenarioBook::unitOf(const ScenarioPricer& pricer, const Instrument& instrument,
                                        const UnderlyingMarket& market)
{
    auto pnl = pricer.price(instrument, market);
    double largestValue = 0.0;
    bool isFinite = std::isfinite(pnl.scale);
    for (const float value : pnl.values)
    {
        largestValue = std::max(largestValue, std::abs(static_cast<double>(value)));
        isFinite = isFinite && std::isfinite(value);
    }
    if (!isFinite || !(pnl.scale / UNIT * largestValue <= LARGEST_SUM))
    {
        return {};
    }
    return { pnl.scale,
             std::make_shared<const std::vector<float>>(std::move(pnl.values)),
             market,
             instrument.price,
             !isOption(instrument.type),
             largestValue,
             pnl.scale / UNIT * largestValue + 1.0, // for the rounding
             exposureOf(instrument, market) };
}

void ScenarioBook::shift(std::map<Holder, Sums>& sums, Units& units, const std::size_t scenarioCount, const Unit& from,
                         const Unit& to, const AmountsOf& amounts)
{
    if (amounts.empty())
    {
        return;
    }
    clear(units, scenarioCount, hasOrders(amounts));
    add(units, from, std::uint64_t{ 0 } - 1);
    add(units, to, 1);
    for (const auto& [holder, had] : amounts)
    {
        auto& of = sums[holder];
        weigh(of, from, had, false);
        weigh(of, to, had, true);
        addPnl(of, units, had);
    }
}

void ScenarioBook::addSum(Sum& sum, const Sum& by)
{
    if (!by.pnl.empty())
    {
        addTimes(sum.pnl, by.pnl, 1);
    }
    sum.reach += by.reach;
    sum.unusable += by.unusable; // which wraps around if there are fewer
}

void ScenarioBook::clear(Units& units, const std::size_t scenarioCount, const bool withLosses)
{
    units.all.assign(scenarioCount, 0);
    units.hasLosses = withLosses;
    if (withLosses)
    {
        units.losses.assign(scenarioCount, 0);
    }
}

void ScenarioBook::add(Units& units, const Unit& unit, const std::uint64_t times)
{
    if (unit.values == nullptr)
    {
        return;
    }
    const double size = unit.scale / UNIT;
    const auto& values = *unit.values;
    const auto profitIn = [&](const std::size_t scenario) {
        return static_cast<std::int64_t>(std::llrint(size * static_cast<double>(values[scenario])));
    };
    std::uint64_t* const all = units.all.data();
    for (std::size_t scenario = 0; scenario < values.size(); ++scenario)
    {
        all[scenario] += times * static_cast<std::uint64_t>(profitIn(scenario));
    }
    if (units.hasLosses)
    {
        std::uint64_t* const losses = units.losses.data();
        for (std::size_t scenario = 0; scenario < values.size(); ++scenario)
        {
            losses[scenario] += times * static_cast<std::uint64_t>(std::min<std::int64_t>(profitIn(scenario), 0));
        }
    }
}

void ScenarioBook::addPnl(Sums& sums, const Units& units, const Amounts& amounts)
{
    if (amounts.held != 0)
    {
        addTimes(sums.held.pnl, units.all, static_cast<std::uint64_t>(amounts.held));
    }
    // What is bought loses with the losses, and what is sold with the gains, which are all less the losses.
    if (amounts.bought != 0 || amounts.sold != 0)
    {
        addTimes(sums.worst.pnl, units.losses, static_cast<std::uint64_t>(amounts.bought + amounts.sold));
        addTimes(sums.worst.pnl, units.all, static_cast<std::uint64_t>(-amounts.sold));
    }
}

void ScenarioBook::weigh(Sums& sums, const Unit& unit, const Amounts& amounts, const bool isAdded)
{
    const auto count = [&](Sum& sum, const Quantity quantity) {
        if (quantity == 0)
        {
            return;
        }
        const double reach = std::abs(static_cast<double>(quantity)) * unit.largest;
        if (unit.values == nullptr || reach > LARGEST_SUM)
        {
            sum.unusable += isAdded ? 1 : std::size_t{ 0 } - 1;
        }
        else
        {
            sum.reach += isAdded ? reach : -reach;
        }
    };
    count(sums.held, amounts.held);
    count(sums.worst, amounts.bought + amounts.sold);
}

} // namespace org::limitless::riskeron::server
