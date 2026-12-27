#include "org/limitless/riskeron/server/Accounts.hpp"

#include <cmath>

namespace org::limitless::riskeron::server {

namespace {

bool isUsable(const std::optional<double>& limit)
{
    return !limit || (std::isfinite(*limit) && *limit >= 0.0);
}

bool isUsable(const RiskLimits& limits)
{
    return isUsable(limits.valueAtRisk99) && isUsable(limits.expectedShortfall975);
}

// Whether the trade brings the position closer to zero and not past it, even if all open orders in its direction are
// filled before it. What is added always has opposite signs, so no sum can overflow.
bool isClosing(const std::int64_t held, const OpenQuantity& open, const std::int64_t quantity)
{
    if (quantity < 0)
    {
        const std::int64_t left = held > 0 ? held - open.sold : 0;
        return left > 0 && left + quantity >= 0;
    }
    if (quantity > 0)
    {
        const std::int64_t left = held < 0 ? held + open.bought : 0;
        return left < 0 && left + quantity <= 0;
    }
    return true;
}

} // namespace

bool Accounts::define(const std::uint32_t accountId, const AccountDefinition& definition)
{
    if (!isUsable(definition.limits) ||
        (definition.parentId && (!isDefined(*definition.parentId) || isWithin(*definition.parentId, accountId))))
    {
        return false;
    }
    m_definitions.insert_or_assign(accountId, definition);
    return true;
}

bool Accounts::limitBook(const RiskLimits& limits)
{
    if (!isUsable(limits))
    {
        return false;
    }
    m_bookLimits = limits;
    return true;
}

void Accounts::setStatus(const RiskSubject& subject, const TradingStatus status)
{
    if (status == TradingStatus::Active)
    {
        m_statuses.erase(subject);
    }
    else
    {
        m_statuses.insert_or_assign(subject, status);
    }
}

std::optional<std::uint32_t> Accounts::parentOf(const std::uint32_t accountId) const
{
    const auto found = m_definitions.find(accountId);
    return found != m_definitions.end() ? found->second.parentId : std::nullopt;
}

bool Accounts::isWithin(const std::uint32_t accountId, const std::uint32_t otherId) const
{
    for (std::optional<std::uint32_t> id = accountId; id; id = parentOf(*id))
    {
        if (*id == otherId)
        {
            return true;
        }
    }
    return false;
}

std::vector<std::uint32_t> Accounts::membersOf(const std::uint32_t accountId) const
{
    std::vector<std::uint32_t> members;
    for (const auto& [id, definition] : m_definitions)
    {
        if (isWithin(id, accountId))
        {
            members.push_back(id);
        }
    }
    return members;
}

std::vector<std::pair<RiskSubject, RiskLimits>> Accounts::limitsOver(const std::uint32_t accountId) const
{
    std::vector<std::pair<RiskSubject, RiskLimits>> limits;
    for (std::optional<std::uint32_t> id = accountId; id; id = parentOf(*id))
    {
        const auto found = m_definitions.find(*id);
        if (found != m_definitions.end() && found->second.limits.isLimited())
        {
            limits.emplace_back(RiskSubject{ false, *id }, found->second.limits);
        }
    }
    if (m_bookLimits.isLimited())
    {
        limits.emplace_back(RiskSubject{ true, 0 }, m_bookLimits);
    }
    return limits;
}

std::optional<Decision> Accounts::forbidden(const std::uint32_t accountId, const std::int64_t held,
                                            const OpenQuantity& open, const std::int64_t quantity) const
{
    std::optional<Decision> decision;
    // The strictest status counts, wherever it is; of two alike the one closest to the account.
    const auto consider = [&](const RiskSubject& subject) {
        const auto found = m_statuses.find(subject);
        if (found == m_statuses.end())
        {
            return;
        }
        if (found->second == TradingStatus::Blocked)
        {
            if (!decision || decision->verdict != Decision::Verdict::Blocked)
            {
                decision = Decision{ Decision::Verdict::Blocked, subject, {} };
            }
        }
        else if (!decision && !isClosing(held, open, quantity))
        {
            decision = Decision{ Decision::Verdict::ClosingOnly, subject, {} };
        }
    };
    for (std::optional<std::uint32_t> id = accountId; id; id = parentOf(*id))
    {
        consider({ false, *id });
    }
    consider({ true, 0 });
    return decision;
}

Decision decisionOf(const std::uint32_t accountId, const std::vector<LevelImpact>& levels)
{
    for (const auto& level : levels)
    {
        if (const auto breach = breachOf(level.limits, level.held, level.before, level.after))
        {
            const auto verdict = breach->figure == LimitBreach::Figure::ValueAtRisk99
                                     ? Decision::Verdict::ValueAtRiskLimit
                                     : Decision::Verdict::ExpectedShortfallLimit;
            return { verdict, level.subject, breach };
        }
    }
    return { Decision::Verdict::Accepted, { false, accountId }, {} };
}

} // namespace org::limitless::riskeron::server
