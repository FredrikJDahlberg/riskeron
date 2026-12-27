#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "org/limitless/riskeron/RiskLimits.hpp"
#include "org/limitless/riskeron/server/OpenOrders.hpp"

namespace org::limitless::riskeron::server {

/** Of all accounts together, or of one. */
struct RiskSubject
{
    bool isBook = false;
    std::uint32_t accountId = 0;

    auto operator<=>(const RiskSubject&) const = default;
};

enum class TradingStatus : std::uint8_t
{
    Active,
    ClosingOnly, // only trades that bring a position closer to zero
    Blocked
};

struct AccountDefinition
{
    std::optional<std::uint32_t> parentId;
    RiskLimits limits; // of the account and every one below it

    bool operator==(const AccountDefinition&) const = default;
};

/** Whether a trade may be made, and if not, whose limit or status forbids it. */
struct Decision
{
    enum class Verdict : std::uint8_t
    {
        Accepted,
        NoFigures,
        UnknownAccount,
        Blocked,
        ClosingOnly,
        ValueAtRiskLimit,
        ExpectedShortfallLimit,
        DuplicateOrder
    };

    Verdict verdict = Verdict::NoFigures;
    RiskSubject subject;
    std::optional<LimitBreach> breach;
};

/** What a trade does to an account together with every one below it, or to the book. */
struct LevelImpact
{
    RiskSubject subject;
    RiskLimits limits;
    TailRisk held;   // of the positions
    TailRisk before; // with the worst that the open orders can do
    TailRisk after;  // and with the trade
};

/**
 * The accounts as the log defines them: a tree, or several, under the book. What is not allowed is skipped, and the
 * method says so by returning false.
 *
 * A status is kept apart from the definition, so that no change of a limit can lift a block.
 */
class Accounts
{
  public:
    /** Limits must be finite and not negative, and the parent defined and not below the account. */
    bool define(std::uint32_t accountId, const AccountDefinition& definition);
    bool limitBook(const RiskLimits& limits);

    /** The account need not be defined yet. */
    void setStatus(const RiskSubject& subject, TradingStatus status);

    [[nodiscard]] bool isDefined(const std::uint32_t accountId) const
    {
        return m_definitions.contains(accountId);
    }

    /** Whether the account is the other one or below it. */
    [[nodiscard]] bool isWithin(std::uint32_t accountId, std::uint32_t otherId) const;

    /** The account, if it is defined, and every one below it. */
    [[nodiscard]] std::vector<std::uint32_t> membersOf(std::uint32_t accountId) const;

    /** The account, the ones above it and the book, in this order, but only those with a limit. */
    [[nodiscard]] std::vector<std::pair<RiskSubject, RiskLimits>> limitsOver(std::uint32_t accountId) const;

    /**
     * What the statuses of the account, of the ones above it and of the book say to a trade.
     *
     * @param held     the account's position in the instrument
     * @param open     what its open orders can still change
     * @param quantity the trade
     * @return nothing if they allow it
     */
    [[nodiscard]] std::optional<Decision> forbidden(std::uint32_t accountId, std::int64_t held,
                                                    const OpenQuantity& open, std::int64_t quantity) const;

    [[nodiscard]] const std::map<std::uint32_t, AccountDefinition>& definitions() const
    {
        return m_definitions;
    }

    /** Those that are not active. */
    [[nodiscard]] const std::map<RiskSubject, TradingStatus>& statuses() const
    {
        return m_statuses;
    }

    [[nodiscard]] const RiskLimits& bookLimits() const
    {
        return m_bookLimits;
    }

  private:
    [[nodiscard]] std::optional<std::uint32_t> parentOf(std::uint32_t accountId) const;

    std::map<std::uint32_t, AccountDefinition> m_definitions;
    std::map<RiskSubject, TradingStatus> m_statuses;
    RiskLimits m_bookLimits;
};

/** By the first limit that the trade breaks. */
[[nodiscard]] Decision decisionOf(std::uint32_t accountId, const std::vector<LevelImpact>& levels);

} // namespace org::limitless::riskeron::server
