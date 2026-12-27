#include <limits>

#include <gtest/gtest.h>

#include "org/limitless/riskeron/server/OpenOrders.hpp"

namespace org::limitless::riskeron::server {
namespace {

TEST(OpenOrders, AddsUpBothDirectionsApart)
{
    OpenOrders orders;
    EXPECT_TRUE(orders.open(1, { 100, 2, 10 }));
    EXPECT_TRUE(orders.open(2, { 100, 2, 5 }));
    EXPECT_TRUE(orders.open(3, { 100, 2, -7 }));
    EXPECT_TRUE(orders.open(4, { 101, 2, 1 }));
    EXPECT_EQ(orders.quantityOf(100, 2), (OpenQuantity{ 15, 7 }));
    EXPECT_EQ(orders.quantityOf(100, 3), OpenQuantity{});

    EXPECT_FALSE(orders.open(1, { 100, 3, 10 })) << "the id is taken";
    EXPECT_FALSE(orders.open(9, { 100, 3, 0 }));
    EXPECT_EQ(orders.orders().size(), 4u);
}

TEST(OpenOrders, FillsAndClosesReleaseWhatTheyAreOf)
{
    OpenOrders orders;
    ASSERT_TRUE(orders.open(1, { 100, 2, 10 }));
    ASSERT_TRUE(orders.open(2, { 100, 2, -8 }));
    orders.fill(1, { 100, 2, 4 });
    orders.fill(2, { 100, 2, -3 });
    EXPECT_EQ(orders.quantityOf(100, 2), (OpenQuantity{ 6, 5 }));

    // Of another account, instrument or direction, or of no order that is open.
    orders.fill(1, { 101, 2, 1 });
    orders.fill(1, { 100, 3, 1 });
    orders.fill(1, { 100, 2, -1 });
    orders.fill(1, { 100, 2, 0 });
    orders.fill(7, { 100, 2, 1 });
    orders.close(7);
    EXPECT_EQ(orders.quantityOf(100, 2), (OpenQuantity{ 6, 5 }));

    orders.fill(1, { 100, 2, 9 }); // more than was left
    EXPECT_FALSE(orders.contains(1));
    orders.close(2);
    orders.close(2);
    EXPECT_TRUE(orders.orders().empty());
    EXPECT_TRUE(orders.quantities().empty());
    EXPECT_TRUE(orders.open(1, { 100, 2, 1 })) << "the id is free again";
}

TEST(OpenOrders, HasNoRoomForWhatCannotBeAddedUp)
{
    constexpr auto MIN = std::numeric_limits<std::int64_t>::min();
    constexpr auto MAX = std::numeric_limits<std::int64_t>::max();
    OpenOrders orders;
    EXPECT_FALSE(orders.open(1, { 1, 1, MIN }));
    EXPECT_TRUE(orders.open(1, { 1, 1, MAX }));
    EXPECT_FALSE(orders.open(2, { 1, 1, 1 }));
    EXPECT_TRUE(orders.open(2, { 1, 1, -MAX }));
    EXPECT_FALSE(orders.open(3, { 1, 1, -1 }));
    EXPECT_TRUE(orders.open(3, { 1, 2, 1 }));
    EXPECT_EQ(orders.quantityOf(1, 1), (OpenQuantity{ MAX, MAX }));
}

} // namespace
} // namespace org::limitless::riskeron::server
