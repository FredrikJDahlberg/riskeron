#include "org/limitless/riskeron/server/OpenOrders.hpp"

#include <limits>

namespace org::limitless::riskeron::server {

bool OpenQuantity::hasRoomFor(const std::int64_t quantity) const
{
    using Limits = std::numeric_limits<std::int64_t>;
    // The smallest int64 has no positive counterpart, so it never fits.
    return quantity >= 0 ? bought <= Limits::max() - quantity
                         : quantity != Limits::min() && sold <= Limits::max() + quantity;
}

bool OpenOrders::open(const std::uint64_t orderId, const OpenOrder& order)
{
    if (order.quantity == 0 || contains(orderId) ||
        !quantityOf(order.accountId, order.instrumentId).hasRoomFor(order.quantity))
    {
        return false;
    }
    m_orders.emplace(orderId, order);
    auto& open = m_quantities[{ order.accountId, order.instrumentId }];
    if (order.quantity > 0)
    {
        open.bought += order.quantity;
    }
    else
    {
        open.sold -= order.quantity;
    }
    return true;
}

void OpenOrders::fill(const std::uint64_t orderId, const OpenOrder& filled)
{
    const auto found = m_orders.find(orderId);
    if (found == m_orders.end())
    {
        return;
    }
    auto& order = found->second;
    if (order.accountId != filled.accountId || order.instrumentId != filled.instrumentId || filled.quantity == 0 ||
        (order.quantity > 0) != (filled.quantity > 0))
    {
        return;
    }
    const bool isLast = order.quantity > 0 ? filled.quantity >= order.quantity : filled.quantity <= order.quantity;
    if (isLast)
    {
        close(orderId);
        return;
    }
    release(filled);
    order.quantity -= filled.quantity;
}

void OpenOrders::close(const std::uint64_t orderId)
{
    if (const auto found = m_orders.find(orderId); found != m_orders.end())
    {
        release(found->second);
        m_orders.erase(found);
    }
}

OpenQuantity OpenOrders::quantityOf(const std::uint32_t accountId, const std::uint32_t instrumentId) const
{
    const auto found = m_quantities.find({ accountId, instrumentId });
    return found != m_quantities.end() ? found->second : OpenQuantity{};
}

void OpenOrders::release(const OpenOrder& order)
{
    const auto found = m_quantities.find({ order.accountId, order.instrumentId });
    auto& open = found->second;
    if (order.quantity > 0)
    {
        open.bought -= order.quantity;
    }
    else
    {
        open.sold += order.quantity;
    }
    if (open == OpenQuantity{})
    {
        m_quantities.erase(found);
    }
}

} // namespace org::limitless::riskeron::server
