#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "org/limitless/riskeron/PreTradeRisk.hpp"
#include "org/limitless/riskeron/ScenarioPricer.hpp"
#include "org/limitless/riskeron/server/RiskState.hpp"

namespace org::limitless::riskeron::server {

struct CheckedTrade
{
    TradeImpact impact;              // on what the account holds, without open orders
    std::vector<LevelImpact> levels; // wherever there is a limit, from the account up to the book
};

/** What a checker can be prepared for: the accounts and orders when its cut was given to the worker. */
struct CheckContext
{
    std::shared_ptr<const Accounts> accounts; // null for no preparation
    OpenOrders::Quantities open;
};

/**
 * Answers trade checks with the prices and scenarios of a cut, and the positions of the moment: what an account has
 * traded since the cut is added when it is asked for. Not thread-safe.
 */
class TradeChecker
{
  public:
    /** What the prices of instruments may take. They are a few hundred bytes to a few megabytes each. */
    static constexpr std::size_t UNIT_BYTES = std::size_t{ 256 } << 20;

    /**
     * @param pricer    of the scenarios
     * @param pnl       of the model's accounts, in the scenarios
     * @param unitBytes at least one instrument is kept, whatever this is
     */
    TradeChecker(const Cut& cut, RiskModel model, std::shared_ptr<const ScenarioPricer> pricer, PnlMatrix pnl,
                 std::size_t unitBytes = UNIT_BYTES);

    /** What the sums made by prepare() may take. */
    static constexpr std::size_t PREPARED_BYTES = std::size_t{ 256 } << 20;

    /**
     * Does ahead what the first checks would have to do: adds up the accounts under each limit, and prices what has
     * open orders. For the worker, so that no check waits for it. It changes no figure. Before anything else is asked.
     *
     * Whoever answers checks has to follow it with what the context and the cut have missed since: forgetGroups() if an
     * account or an instrument was defined, and onFill() for every fill after the cut.
     *
     * @param bytes the book's sum is made first and then the largest; what does not fit is left to the checks
     */
    void prepare(const CheckContext& context, std::size_t bytes = PREPARED_BYTES);

    /**
     * @param inputs   the present ones, of which the positions count
     * @param accounts the present ones
     * @param open     what open orders can still trade, without this trade
     * @return nothing if the instrument, or one that the account or another under the same limit has traded or has an
     *         order for, is not in the cut as it is defined now
     */
    [[nodiscard]] std::optional<CheckedTrade> check(std::uint32_t accountId, std::uint32_t instrumentId,
                                                    std::int64_t quantity, const RiskInputs& inputs,
                                                    const Accounts& accounts, const OpenOrders::Quantities& open);

    /** Has to be told of every fill, so as not to look through all positions for each check. */
    void onFill(std::uint32_t accountId);

    /** Has to be called when an account or an instrument is defined. */
    void forgetGroups();

    [[nodiscard]] std::int64_t cut() const
    {
        return m_cut.seqNo;
    }

    [[nodiscard]] std::int64_t valuationTimeNs() const
    {
        return m_cut.valuationTimeNs;
    }

  private:
    struct Account
    {
        std::span<double> pnl;                           // in every scenario
        std::vector<double> ownPnl;                      // behind it, if the cut does not have the account
        std::map<std::uint32_t, std::int64_t> positions; // that pnl is of
        std::optional<TailRisk> tail;                    // of pnl; nothing until it is asked for
    };

    // The accounts under one limit. Their profits are added up, not their risks, because one may hedge another.
    struct Group
    {
        bool isOneAccount = false; // and then the rest is not needed
        std::vector<double> pnl;
        std::optional<TailRisk> tail;
    };

    // What the open orders under a limit could lose.
    struct Worst
    {
        std::map<std::uint32_t, std::pair<double, double>> totals; // bought and sold by instrument, that pnl is of
        std::vector<double> pnl;                                   // empty without orders
    };

    // Of the accounts under a limit. In every scenario it is the loss of all orders that would lose by being filled: no
    // combination of fills does worse, in no scenario and so in no figure. An order that would gain is not counted,
    // because it may never be filled. Null if an instrument is not in the cut.
    const Worst* worstOf(const RiskSubject& subject, const OpenOrders::Quantities& open, const RiskInputs& inputs,
                         const Accounts& accounts);

    Account& account(std::uint32_t accountId);

    // Adds what the account has traded to it and to its groups. Null if an instrument is not in the cut.
    Account* updated(std::uint32_t accountId, const RiskInputs& inputs, const Accounts& accounts);
    Group* updatedGroup(const RiskSubject& subject, const RiskInputs& inputs, const Accounts& accounts);
    // Priced once, and then scaled for every quantity: the same trade has to get the same figures every time. The
    // instrument has to be what instrument() gives now.
    std::shared_ptr<const UnitPnl> unitOf(std::uint32_t instrumentId, const Instrument& listed);
    [[nodiscard]] std::optional<Instrument> instrument(std::uint32_t instrumentId, const RiskInputs& inputs) const;

    Cut m_cut;
    RiskModel m_model;
    std::shared_ptr<const ScenarioPricer> m_pricer;
    std::size_t m_unitCapacity;
    PnlMatrix m_pnl;
    std::map<std::uint32_t, std::uint32_t> m_underlyings;            // index in the market, by id
    std::map<std::uint32_t, Account> m_accounts;                     // those asked for, and those in the groups
    std::map<RiskSubject, Group> m_groups;                           // those asked for
    std::map<RiskSubject, Worst> m_worst;                            // those asked for
    std::map<std::uint32_t, std::shared_ptr<const UnitPnl>> m_units; // those asked for, until there are too many
    std::vector<double> m_after;                                     // room for a trade's outcomes
    std::set<std::uint32_t> m_filled;                                // since the groups were last updated
};

} // namespace org::limitless::riskeron::server
