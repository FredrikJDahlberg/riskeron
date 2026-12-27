#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/ScenarioPricer.hpp"
#include "org/limitless/riskeron/server/Accounts.hpp"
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

/**
 * The profit in every scenario of each account, of each limited group of accounts and of the book, kept up to date by
 * what changes: a price costs only the instruments it is of, and a fill only the accounts it is in.
 *
 * Profits are added up as whole numbers of UNIT. That makes taking something out as exact as adding it, so the sums are
 * those of a book made anew, however many changes there were and in whatever order.
 *
 * It is for one scenario set. Not thread-safe.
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
     */
    ScenarioBook(std::shared_ptr<const ScenarioPricer> pricer, const std::vector<std::uint32_t>& underlyingIds,
                 std::int64_t valuationTimeNs);

    // Changes. An instrument or a market may come after what refers to it.

    void setInstrument(std::uint32_t instrumentId, const ListedInstrument& listed);

    /** Prices the instruments of the underlying that are held or have orders. */
    void setMarket(std::uint32_t underlyingId, const UnderlyingMarket& market);

    /** Prices all options that are held or have orders. */
    void setValuationTime(std::int64_t valuationTimeNs);

    /** @param quantity the whole position, not the change */
    void setPosition(std::uint32_t accountId, std::uint32_t instrumentId, std::int64_t quantity);

    /** @param open what all open orders of the account can still trade */
    void setOpenOrders(std::uint32_t accountId, std::uint32_t instrumentId, const OpenQuantity& open);

    void setAccounts(const Accounts& accounts);

    // Figures. A holder that has nothing has no risk. Groups are kept for accounts that have a limit and others below
    // them; of the rest this says that they have nothing. There is no figure if an instrument that the holder has
    // cannot be priced, or if its amounts are too large to be added up, until that has passed.

    /** The profit of what it holds. */
    [[nodiscard]] std::optional<std::vector<double>> heldPnl(const Holder& holder) const;

    /** The profit of all its open orders that would lose by being filled, scenario by scenario. */
    [[nodiscard]] std::optional<std::vector<double>> worstOrderPnl(const Holder& holder) const;

    /** The risk of what it holds. */
    [[nodiscard]] std::optional<TailRisk> tailOf(const Holder& holder);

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

    struct Totals
    {
        Sum held;
        Sum worst;
        std::size_t instruments = 0;
        std::optional<TailRisk> tail; // of held; nothing until it is asked for
    };

    struct Priced
    {
        std::optional<ListedInstrument> listed;
        std::map<Holder, Amounts> amounts;
        UnitPnl unit;         // without values if it cannot be priced, or nobody has it
        double largest = 0.0; // profit or loss of one in any scenario, in units
    };

    // What one makes in each scenario, or by how much that changes, whole and by sign. Wraps around as a sum does.
    struct Units
    {
        std::vector<std::uint64_t> all;
        std::vector<std::uint64_t> losses;
        std::vector<std::uint64_t> gains;
    };

    void price(Priced& instrument) const;
    void reprice(Priced& instrument);

    // Adds what one makes, `times` 1 or -1, to m_units.
    void addUnits(const Priced& instrument, std::uint64_t times);
    void clearUnits();

    // Needs the instrument's units in m_units.
    void change(Priced& instrument, const Holder& holder, const Amounts& by);
    void changeAccount(std::uint32_t accountId, std::uint32_t instrumentId, const Amounts& by);
    static void weigh(Totals& totals, const Priced& instrument, const Amounts& amounts, bool isAdded);
    void addPnl(Totals& totals, const Amounts& amounts) const;
    [[nodiscard]] Amounts amountsOf(std::uint32_t accountId, std::uint32_t instrumentId) const;
    [[nodiscard]] std::vector<Holder> holdersOver(std::uint32_t accountId) const;
    [[nodiscard]] std::optional<std::vector<double>> pnlOf(const Holder& holder, Sum Totals::* sum) const;

    std::shared_ptr<const ScenarioPricer> m_pricer;
    std::int64_t m_valuationTimeNs;
    std::map<std::uint32_t, std::uint32_t> m_underlyings; // index in the scenarios, by id
    std::map<std::uint32_t, UnderlyingMarket> m_market;
    std::map<std::uint32_t, Priced> m_instruments;
    std::map<std::uint32_t, std::set<std::uint32_t>> m_listedOn;      // instruments by underlying
    std::map<std::uint32_t, std::set<std::uint32_t>> m_instrumentsOf; // those an account has something of
    std::map<Holder, Totals> m_totals;
    Accounts m_accounts;
    std::set<std::uint32_t> m_groups; // accounts with a limit and others below them
    Units m_units;                    // room to work in
};

} // namespace org::limitless::riskeron::server
