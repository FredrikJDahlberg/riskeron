#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "org/limitless/riskeron/PreTradeRisk.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/ScenarioPricer.hpp"
#include "org/limitless/riskeron/server/Accounts.hpp"
#include "org/limitless/riskeron/server/Executor.hpp"
#include "org/limitless/riskeron/server/OpenOrders.hpp"
#include "org/limitless/riskeron/server/RiskState.hpp"

namespace org::limitless::riskeron::server {

/** Whose profits are added up. */
struct Holder
{
    enum class Kind : std::uint8_t
    {
        Account, // on its own, also if there are others below it
        Group,   // an account together with every one below it
        Book
    };

    Kind kind = Kind::Book;
    std::uint32_t accountId = 0; // 0 for the book

    auto operator<=>(const Holder&) const = default;
};

struct CheckedTrade
{
    TradeImpact impact;              // on what the account holds, without open orders
    std::vector<LevelImpact> levels; // wherever there is a limit, from the account up to the book
};

/**
 * The profit in every scenario of each account, of each limited group of accounts and of the book, kept up to date by
 * what changes: a price costs only the instruments it is of, and a fill only the accounts it is in.
 *
 * Profits are added up as whole numbers of UNIT. That makes taking something out as exact as adding it, so the sums are
 * those of a book made anew, however many changes there were and in whatever order.
 *
 * Small moves of the market can be left out. They are measured from the prices last used, so that they cannot add up
 * unseen. What an instrument is then off by is limited too, for an option because its delta lies between 0 and 1: in no
 * scenario is the profit of one wrong by more than about the limit times the price of the underlying, and that of a
 * stock by more than the limit times the profit itself. This holds however close an option is to its expiry.
 *
 * With an executor, new prices of the underlyings are worked out by its threads, and the book has the old ones until
 * takeIn(). All else is done at once, so a fill counts from the moment it is set, at the prices that the book has.
 *
 * It is for one scenario set. Not thread-safe: the executor's threads never touch the book itself.
 */
class ScenarioBook
{
  public:
    static constexpr double UNIT = 1e-6;

    /**
     * Without instruments, positions and accounts.
     *
     * @param pricer        of the scenarios, not null
     * @param underlyingIds in the order of the scenarios
     * @param priceLimit    the relative move of a price from which it counts, such as 0.0005; 0 for every one
     */
    ScenarioBook(std::shared_ptr<const ScenarioPricer> pricer, const std::vector<std::uint32_t>& underlyingIds,
                 std::int64_t valuationTimeNs, double priceLimit = 0.0);

    /** Gives up what the executor still has to do. */
    ~ScenarioBook();
    ScenarioBook(ScenarioBook&&) = default;
    ScenarioBook& operator=(ScenarioBook&&) = delete;

    /** From now on, prices are worked out there. It must outlive the book. */
    void priceOn(Executor& executor);

    // Changes. An instrument or a market may come after what refers to it.

    void setInstrument(std::uint32_t instrumentId, const ListedInstrument& listed);

    /**
     * Prices the instruments of the underlying that are held or have orders, if it has moved by more than the limit.
     * For options a change of volatility counts as the move of the price that can do as much, and one of the rate or
     * the dividend yield always counts.
     *
     * With an executor this only has it done, but for instruments that have no price yet. While that is under way, only
     * the newest of further prices counts.
     *
     * @param seqNo of this price, for oldestDue()
     */
    void setMarket(std::uint32_t underlyingId, const UnderlyingMarket& market, std::int64_t seqNo = 0);

    /**
     * Takes in the prices of one underlying that the executor is done with, if there are any. It costs an addition for
     * each account that has something on the underlying, however many options there are.
     *
     * @return whether there were any
     * @throws std::runtime_error if the executor could not do it; the book is then of no more use
     */
    bool takeIn();

    /** Of the prices that count but are not taken in yet, the first one's number; nothing if there are none. */
    [[nodiscard]] std::optional<std::int64_t> oldestDue() const;

    /** A future's own price, if it has moved by more than the limit. That of another underlying needs a new one. */
    void setFuturePrice(std::uint32_t instrumentId, double price);

    /** Prices everything with an expiry that is held or has orders. */
    void setValuationTime(std::int64_t valuationTimeNs);

    /** Takes in the moves that were left out. The book is then the one that it would be without a limit. */
    void refresh();

    /** @param quantity the whole position, not the change */
    void setPosition(std::uint32_t accountId, std::uint32_t instrumentId, std::int64_t quantity);

    /** @param open what all open orders of the account can still trade */
    void setOpenOrders(std::uint32_t accountId, std::uint32_t instrumentId, const OpenQuantity& open);

    void setAccounts(const Accounts& accounts);

    /**
     * Sets everything to what it is now, whatever was missed. What has not changed costs a lookup.
     *
     * @param open  of all open orders
     * @param seqNo that no price which is new to the book is older than
     */
    void follow(const RiskInputs& inputs, const Accounts& accounts, const OpenOrders::Quantities& open,
                std::int64_t seqNo = 0);

    /**
     * What a trade would do. The same question gets the same figures until something changes, or a limit that is
     * reached exactly would hold or not by chance.
     *
     * An open order counts in the scenarios in which it would lose by being filled, and not in the others, because it
     * may never be filled. No combination of fills does worse, in no scenario and so in no figure.
     *
     * @param quantity the change of the position
     * @return nothing if there is no figure for the trade, the account, or anything with a limit above it
     */
    [[nodiscard]] std::optional<CheckedTrade> check(std::uint32_t accountId, std::uint32_t instrumentId,
                                                    std::int64_t quantity);

    [[nodiscard]] std::int64_t valuationTimeNs() const
    {
        return m_valuationTimeNs;
    }

    // Figures. A holder that has nothing has no risk. Groups are kept for accounts that have a limit and others below
    // them; of the rest this says that they have nothing. There is no figure if an instrument that the holder has
    // cannot be priced, or if its amounts are too large to be added up, until that has passed.

    /** The profit of what it holds. */
    [[nodiscard]] std::optional<std::vector<double>> heldPnl(const Holder& holder) const;

    /** The profit of all its open orders that would lose by being filled, scenario by scenario. */
    [[nodiscard]] std::optional<std::vector<double>> worstOrderPnl(const Holder& holder) const;

    /** The risk of what it holds. */
    [[nodiscard]] std::optional<TailRisk> tailOf(const Holder& holder);

    /**
     * The same, with its value and Greeks, as a run has them. They are of the prices that the tail is of.
     *
     * @param holder an account or the book
     */
    [[nodiscard]] std::optional<AccountRisk> riskOf(const Holder& holder);

    /** Those that hold something or have orders. */
    [[nodiscard]] std::vector<Holder> holders() const;

  private:
    // Wide enough for the sum of any number of int64.
    __extension__ using Quantity = __int128;

    // Of one instrument, for one holder.
    struct Amounts
    {
        Quantity held = 0;
        Quantity bought = 0; // by open orders
        Quantity sold = 0;

        [[nodiscard]] bool isNothing() const
        {
            return held == 0 && bought == 0 && sold == 0;
        }

        bool operator==(const Amounts&) const = default;
    };

    // A sum of profits. It wraps around on overflow, which does no harm to what is taken out again; whether the true
    // sum fits is told by `reach`.
    struct Sum
    {
        std::vector<std::uint64_t> pnl; // empty until there is something
        double reach = 0.0;             // no scenario's sum is further from zero
        std::size_t unusable = 0;       // instruments that cannot be priced, or are too much on their own

        [[nodiscard]] bool isUsable() const;
    };

    struct Sums
    {
        Sum held;
        Sum worst; // of open orders
    };

    struct Totals
    {
        Sums sums;
        std::size_t instruments = 0;
        std::optional<TailRisk> tail; // of what is held; nothing until it is asked for
        std::optional<TailRisk> tailWithOrders;
    };

    // What one of an instrument makes, and the prices that this is of.
    struct Unit
    {
        double scale = 0.0;                               // times values
        std::shared_ptr<const std::vector<float>> values; // null if it cannot be priced, or nobody has it
        UnderlyingMarket market;
        double futurePrice = 0.0;
        bool isScalable = false;   // with another price it is only the scale that differs
        double largestValue = 0.0; // without its sign
        double largest = 0.0;      // profit or loss in any scenario, in units
        Exposure exposure;
    };

    using AmountsOf = std::map<Holder, Amounts>;
    struct Repricing; // of the instruments of an underlying, by the executor
    struct Mailbox;   // where those that are done are left

    struct Priced
    {
        std::optional<ListedInstrument> listed;
        std::shared_ptr<AmountsOf> amounts = std::make_shared<AmountsOf>();
        double futurePrice = 0.0; // 0 if it has none
        Unit unit;
        const Repricing* repricing = nullptr; // that will replace unit
        bool isShared = false;                // it reads amounts too, which must be copied before a change
    };

    // An underlying with prices that are not taken in.
    struct Due
    {
        std::shared_ptr<Repricing> repricing; // null while it waits for its turn
        std::int64_t since = 0;               // the first of the prices
        std::optional<std::int64_t> next;     // the first that came after repricing was given to the executor
    };

    // What one makes in each scenario, or by how much that changes. Wraps around as a sum does.
    struct Units
    {
        std::vector<std::uint64_t> all;
        std::vector<std::uint64_t> losses; // 0 where it gains; only if there are orders
        bool hasLosses = false;
    };

    // These depend on no book, and are what the executor's threads do.
    [[nodiscard]] static Unit unitOf(const ScenarioPricer& pricer, const Instrument& instrument,
                                     const UnderlyingMarket& market);
    [[nodiscard]] static std::optional<Unit> rescaled(const Unit& unit, const Instrument& instrument,
                                                      const UnderlyingMarket& market);
    static void clear(Units& units, std::size_t scenarioCount, bool withLosses);
    static void add(Units& units, const Unit& unit, std::uint64_t times); // 1 or -1
    static void weigh(Sums& sums, const Unit& unit, const Amounts& amounts, bool isAdded);
    static void addPnl(Sums& sums, const Units& units, const Amounts& amounts);
    static void addSum(Sum& sum, const Sum& by);
    // What another unit makes of the sums of those who have the amounts.
    static void shift(std::map<Holder, Sums>& sums, Units& units, std::size_t scenarioCount, const Unit& from,
                      const Unit& to, const AmountsOf& amounts);

    [[nodiscard]] Unit priced(const Priced& instrument) const;
    [[nodiscard]] bool hasMoved(const Priced& instrument, double limit) const;
    [[nodiscard]] static bool hasOrders(const AmountsOf& amounts);
    void reprice(Priced& instrument);

    // Before a change of amounts, and before unit is replaced by another way than by its repricing.
    static AmountsOf& changeable(Priced& instrument);
    static void withdraw(Priced& instrument);
    void startRepricing();

    // Needs the instrument's units in m_units.
    void change(Priced& instrument, const Holder& holder, const Amounts& by);
    void changeAccount(std::uint32_t accountId, std::uint32_t instrumentId, const Amounts& by);
    // Of what the holder has, with the worst of its orders or not, and with a trade of what is in m_units.
    [[nodiscard]] std::optional<TailRisk> tailWith(const Holder& holder, bool withOrders, std::int64_t quantity,
                                                   double largest);
    [[nodiscard]] Holder holderOf(const RiskSubject& subject) const;
    [[nodiscard]] Amounts amountsOf(std::uint32_t accountId, std::uint32_t instrumentId) const;
    [[nodiscard]] std::vector<Holder> holdersOver(std::uint32_t accountId) const;
    [[nodiscard]] std::optional<std::vector<double>> pnlOf(const Holder& holder, Sum Sums::* sum) const;

    // Each needs room for the sums of all who have something on the underlying.
    static constexpr std::size_t LARGEST_REPRICING_COUNT = 8;

    std::shared_ptr<const ScenarioPricer> m_pricer;
    Executor* m_executor = nullptr;
    std::shared_ptr<Mailbox> m_mailbox;
    std::map<std::uint32_t, Due> m_due; // by underlying
    std::deque<std::uint32_t> m_turns;  // of those that wait
    std::int64_t m_valuationTimeNs;
    double m_priceLimit;
    std::map<std::uint32_t, std::uint32_t> m_underlyings; // index in the scenarios, by id
    std::map<std::uint32_t, UnderlyingMarket> m_market;
    std::map<std::uint32_t, Priced> m_instruments;
    std::map<std::uint32_t, std::set<std::uint32_t>> m_listedOn;      // instruments by underlying
    std::map<std::uint32_t, std::set<std::uint32_t>> m_instrumentsOf; // those an account has something of
    std::map<Holder, Totals> m_totals;
    Accounts m_accounts;
    std::set<std::uint32_t> m_groups; // accounts with a limit and others below them
    Units m_units;                    // room to work in
    std::vector<double> m_outcomes;   // and more
};

} // namespace org::limitless::riskeron::server
