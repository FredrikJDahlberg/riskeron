#pragma once

#include <cstdint>
#include <map>
#include <utility>

namespace org::limitless::riskeron::server {

struct OpenOrder
{
    std::uint32_t accountId = 0;
    std::uint32_t instrumentId = 0;
    std::int64_t quantity = 0; // what is left of it, negative for a sale

    bool operator==(const OpenOrder&) const = default;
};

/** What an account can still buy and sell of an instrument by its open orders. Neither is negative. */
struct OpenQuantity
{
    std::int64_t bought = 0;
    std::int64_t sold = 0;

    /** Whether an order of this size can be added. */
    [[nodiscard]] bool hasRoomFor(std::int64_t quantity) const;

    /** With the other's; both must have been found to have room for each other. */
    [[nodiscard]] OpenQuantity operator+(const OpenQuantity& other) const
    {
        return { bought + other.bought, sold + other.sold };
    }

    bool operator==(const OpenQuantity&) const = default;
};

/** Orders that were accepted and are neither filled nor closed, by orderId. */
class OpenOrders
{
  public:
    using Quantities = std::map<std::pair<std::uint32_t, std::uint32_t>, OpenQuantity>; // of account and instrument

    /** @return false, and nothing changes, if the id is open already, the quantity 0, or there is no room */
    bool open(std::uint64_t orderId, const OpenOrder& order);

    /** Takes a fill off its order. One that does not fit the order leaves it as it is. */
    void fill(std::uint64_t orderId, const OpenOrder& filled);

    /** Does nothing if the order is not open: its last fill may have been on its way. */
    void close(std::uint64_t orderId);

    [[nodiscard]] bool contains(const std::uint64_t orderId) const
    {
        return m_orders.contains(orderId);
    }

    [[nodiscard]] OpenQuantity quantityOf(std::uint32_t accountId, std::uint32_t instrumentId) const;

    [[nodiscard]] const std::map<std::uint64_t, OpenOrder>& orders() const
    {
        return m_orders;
    }

    /** Only those of open orders. */
    [[nodiscard]] const Quantities& quantities() const
    {
        return m_quantities;
    }

  private:
    void release(const OpenOrder& order);

    std::map<std::uint64_t, OpenOrder> m_orders;
    Quantities m_quantities; // follows from the orders
};

} // namespace org::limitless::riskeron::server
