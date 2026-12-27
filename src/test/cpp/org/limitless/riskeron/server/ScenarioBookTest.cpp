#include "org/limitless/riskeron/server/ScenarioBook.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <utility>

#include "org/limitless/riskeron/ReferenceBackend.hpp"

namespace org::limitless::riskeron::server {
namespace {

using Kind = Holder::Kind;
using Key = std::pair<std::uint32_t, std::uint32_t>; // of account and instrument

constexpr std::int64_t DAY = std::int64_t{ 24 * 3600 } * 1'000'000'000;
constexpr RiskLimits SOME_LIMIT{ 1e6, {} };
constexpr Holder BOOK{ Kind::Book, 0 };

class ScenarioBookTest : public testing::Test
{
  protected:
    // What a book is of. The test changes it alongside the book.
    struct Inputs
    {
        std::map<std::uint32_t, ListedInstrument> instruments;
        std::map<std::uint32_t, UnderlyingMarket> market;
        std::map<std::uint32_t, double> futurePrices;
        std::map<Key, std::int64_t> positions;
        std::map<Key, OpenQuantity> open;
        Accounts accounts;
        std::int64_t timeNs = 0;
    };

    ScenarioBook emptyBook(const std::int64_t timeNs = 0, const double priceLimit = 0.0) const
    {
        return { m_pricer, m_underlyingIds, timeNs, priceLimit };
    }

    // Everything once, and in another order than it came in.
    ScenarioBook bookOf(const Inputs& inputs) const
    {
        auto book = emptyBook(inputs.timeNs);
        book.setAccounts(inputs.accounts);
        for (const auto& [id, market] : inputs.market)
        {
            book.setMarket(id, market);
        }
        for (const auto& [id, listed] : inputs.instruments)
        {
            book.setInstrument(id, listed);
        }
        for (const auto& [id, price] : inputs.futurePrices)
        {
            book.setFuturePrice(id, price);
        }
        for (const auto& [key, open] : inputs.open)
        {
            book.setOpenOrders(key.first, key.second, open);
        }
        for (const auto& [key, quantity] : inputs.positions)
        {
            book.setPosition(key.first, key.second, quantity);
        }
        return book;
    }

    static void expectEqual(ScenarioBook& actual, ScenarioBook& expected)
    {
        ASSERT_EQ(actual.holders(), expected.holders());
        for (const auto& holder : expected.holders())
        {
            SCOPED_TRACE(std::to_string(static_cast<int>(holder.kind)) + " " + std::to_string(holder.accountId));
            ASSERT_EQ(actual.heldPnl(holder), expected.heldPnl(holder));
            ASSERT_EQ(actual.worstOrderPnl(holder), expected.worstOrderPnl(holder));
            const auto tail = actual.tailOf(holder);
            const auto expectedTail = expected.tailOf(holder);
            ASSERT_EQ(tail.has_value(), expectedTail.has_value());
            if (tail)
            {
                ASSERT_EQ(tail->valueAtRisk99, expectedTail->valueAtRisk99);
                ASSERT_EQ(tail->expectedShortfall975, expectedTail->expectedShortfall975);
            }
        }
    }

    // Stock 1 on underlying 5; stock 2, options 3 and 4 and future 5 on underlying 6.
    static Inputs someInputs()
    {
        Inputs inputs;
        inputs.instruments = { { 1, { InstrumentType::Underlying, 5, 0.0, 1.0, 0 } },
                               { 2, { InstrumentType::Underlying, 6, 0.0, 1.0, 0 } },
                               { 3, { InstrumentType::Call, 6, 52.0, 100.0, 60 * DAY } },
                               { 4, { InstrumentType::Put, 6, 48.0, 100.0, 90 * DAY } },
                               { 5, { InstrumentType::Future, 6, 0.0, 10.0, 30 * DAY } } };
        inputs.futurePrices = { { 5, 50.4 } };
        inputs.market = { { 5, { 100.0, 0.2, 0.03, 0.0 } }, { 6, { 50.0, 0.3, 0.03, 0.01 } } };
        return inputs;
    }

    std::vector<std::uint32_t> m_underlyingIds{ 6, 5, 7 };
    std::shared_ptr<const ScenarioSet> m_scenarios = std::make_shared<const ScenarioSet>(
        ScenarioDefinition{ .id = 1,
                            .seed = 8,
                            .count = 700,
                            .shocks = { { 0.02, 0.05 }, { 0.03, 0.05 }, { 0.01, 0.1 } } });
    std::shared_ptr<const ScenarioPricer> m_pricer = std::make_shared<const ScenarioPricer>(*m_scenarios);
};

// The heart of it: after any changes the book is to the last digit the one that is made of where they led.
TEST_F(ScenarioBookTest, EqualsABookMadeAnewAfterAnyChanges)
{
    std::uint64_t random = 5;
    const auto next = [&](const std::uint32_t below) {
        random = random * 6'364'136'223'846'793'005 + 1'442'695'040'888'963'407;
        return static_cast<std::uint32_t>((random >> 33) % below);
    };
    std::size_t withoutFigures = 0;
    std::size_t groups = 0;
    std::size_t compared = 0;
    for (int round = 0; round < 30; ++round)
    {
        SCOPED_TRACE(round);
        Inputs inputs;
        // Every other book leaves out small moves, and has to take them in when told to.
        auto book = emptyBook(0, round % 2 == 0 ? 0.0 : 0.2);
        for (int step = 1; step <= 300; ++step)
        {
            const Key key{ 1 + next(6), 1 + next(10) };
            switch (next(13))
            {
                case 0: {
                    // Underlying 8 has no shocks.
                    const auto type = static_cast<InstrumentType>(next(4));
                    const ListedInstrument listed{ type, 5 + next(10) / 3, 40.0 + next(70), 1.0 + next(3),
                                                   static_cast<std::int64_t>(next(100)) * DAY };
                    const auto before = inputs.instruments.find(key.second);
                    if (before != inputs.instruments.end() &&
                        (before->second.type != type || before->second.underlyingId != listed.underlyingId))
                    {
                        inputs.futurePrices.erase(key.second);
                    }
                    inputs.instruments[key.second] = listed;
                    book.setInstrument(key.second, listed);
                    break;
                }
                case 1:
                case 2:
                case 3: {
                    const std::uint32_t id = 5 + next(3);
                    const UnderlyingMarket market{ 50.0 + next(4) * 20.0, 0.1 + next(30) * 0.01, 0.01 * next(3),
                                                   0.01 * next(2) };
                    inputs.market[id] = market;
                    book.setMarket(id, market);
                    break;
                }
                case 4: {
                    AccountDefinition definition;
                    if (next(4) != 0)
                    {
                        definition.parentId = 1 + next(6);
                    }
                    if (next(3) != 0)
                    {
                        definition.limits = SOME_LIMIT;
                    }
                    inputs.accounts.define(key.first, definition);
                    book.setAccounts(inputs.accounts);
                    break;
                }
                case 5:
                    inputs.timeNs += DAY;
                    book.setValuationTime(inputs.timeNs);
                    break;
                case 6:
                case 7:
                case 8: {
                    const OpenQuantity open{ next(3) * 7, next(3) * 5 };
                    inputs.open[key] = open;
                    book.setOpenOrders(key.first, key.second, open);
                    break;
                }
                case 9: {
                    // It may come before the definition.
                    const double price = 50.0 + next(20) * 4.0;
                    inputs.futurePrices[key.second] = price;
                    book.setFuturePrice(key.second, price);
                    break;
                }
                default: {
                    const std::int64_t quantity = 10 * (static_cast<std::int64_t>(next(9)) - 4);
                    inputs.positions[key] = quantity;
                    book.setPosition(key.first, key.second, quantity);
                    break;
                }
            }
            if (step % 7 == 0)
            {
                static_cast<void>(book.tailOf(BOOK)); // so that a kept figure can be wrong
            }
            if (step % 20 == 0)
            {
                auto expected = bookOf(inputs);
                book.refresh();
                ASSERT_NO_FATAL_FAILURE(expectEqual(book, expected)) << "step " << step;
                for (const auto& holder : book.holders())
                {
                    ++compared;
                    withoutFigures += book.heldPnl(holder) ? 0 : 1;
                    groups += holder.kind == Kind::Group ? 1 : 0;
                }
            }
        }
        // And back to nothing.
        for (const auto& [key, quantity] : inputs.positions)
        {
            book.setPosition(key.first, key.second, 0);
        }
        for (const auto& [key, open] : inputs.open)
        {
            book.setOpenOrders(key.first, key.second, {});
        }
        ASSERT_TRUE(book.holders().empty());
    }
    EXPECT_GT(groups, 200u);
    EXPECT_GT(withoutFigures, 200u);
    EXPECT_GT(compared - withoutFigures, 500u);
}

TEST_F(ScenarioBookTest, AgreesWithTheReference)
{
    auto inputs = someInputs();
    // 1 holds something itself and has 2 and 3 below it.
    ASSERT_TRUE(inputs.accounts.define(1, { {}, SOME_LIMIT }));
    ASSERT_TRUE(inputs.accounts.define(2, { 1, SOME_LIMIT }));
    ASSERT_TRUE(inputs.accounts.define(3, { 1, {} }));
    inputs.positions = { { { 1, 1 }, 100 }, { { 2, 2 }, 500 }, { { 2, 4 }, 5 },
                         { { 3, 3 }, -7 },  { { 4, 1 }, -30 }, { { 4, 5 }, 12 } };
    auto book = bookOf(inputs);

    const auto expect = [&](const Holder& holder, const std::vector<std::uint32_t>& accounts) {
        RiskInputs reference;
        reference.instruments = inputs.instruments;
        reference.market = inputs.market;
        reference.futurePrices = inputs.futurePrices;
        reference.market[7] = { 10.0, 0.2, 0.0, 0.0 };
        ScenarioParameters parameters;
        parameters.underlyingIds = m_underlyingIds;
        reference.scenarios = std::make_shared<const ScenarioParameters>(parameters);
        for (const auto& [key, quantity] : inputs.positions)
        {
            if (std::ranges::count(accounts, key.first) != 0)
            {
                reference.positions[{ 1, key.second }] += quantity;
            }
        }
        const auto model = modelOf(reference, 0);
        ReferenceBackend backend;
        const auto tail = computeRisk(backend, model.portfolio, model.market, *m_scenarios).book.tail;
        const auto actual = book.tailOf(holder);
        ASSERT_TRUE(actual);
        EXPECT_NEAR(actual->valueAtRisk99, tail.valueAtRisk99, 1e-4 * tail.valueAtRisk99);
        EXPECT_NEAR(actual->expectedShortfall975, tail.expectedShortfall975, 1e-4 * tail.expectedShortfall975);
    };
    expect({ Kind::Account, 1 }, { 1 });
    expect({ Kind::Account, 2 }, { 2 });
    expect({ Kind::Group, 1 }, { 1, 2, 3 });
    expect(BOOK, { 1, 2, 3, 4 });
    // Account 2 has a limit but nobody below it, and 3 nothing of either.
    EXPECT_EQ(book.holders(), (std::vector<Holder>{ { Kind::Account, 1 },
                                                    { Kind::Account, 2 },
                                                    { Kind::Account, 3 },
                                                    { Kind::Account, 4 },
                                                    { Kind::Group, 1 },
                                                    BOOK }));
}

TEST_F(ScenarioBookTest, OrdersCountOnlyWhereTheyLose)
{
    const auto inputs = someInputs();
    auto stock = bookOf(inputs);
    auto call = bookOf(inputs);
    stock.setPosition(1, 2, 1);
    call.setPosition(1, 3, 1);
    auto book = bookOf(inputs);
    book.setOpenOrders(1, 2, { 30, 20 });
    book.setOpenOrders(2, 3, { 0, 4 });
    const auto ofStock = *stock.heldPnl(BOOK);
    const auto ofCall = *call.heldPnl(BOOK);
    const auto worst = *book.worstOrderPnl(BOOK);
    for (std::size_t i = 0; i < worst.size(); ++i)
    {
        const double expected =
            30 * std::min(ofStock[i], 0.0) - 20 * std::max(ofStock[i], 0.0) - 4 * std::max(ofCall[i], 0.0);
        // Each is a whole number of units, which a double does not hold exactly.
        ASSERT_NEAR(worst[i], expected, 0.1 * ScenarioBook::UNIT);
        ASSERT_LE(worst[i], 0.0);
    }
    EXPECT_EQ(book.tailOf(BOOK)->valueAtRisk99, 0.0) << "nothing is held";
}

// In every scenario, for options of all kinds down to an hour before their expiry.
TEST_F(ScenarioBookTest, LeavingOutSmallMovesIsWrongByNoMoreThanTheLimit)
{
    constexpr double LIMIT = 0.0005;
    constexpr std::int64_t HOUR = DAY / 24;
    auto inputs = someInputs();
    inputs.instruments.clear();
    std::uint32_t id = 0;
    for (const auto type :
         { InstrumentType::Underlying, InstrumentType::Call, InstrumentType::Put, InstrumentType::Future })
    {
        for (const double strike : { 40.0, 49.5, 50.0, 50.5, 60.0 })
        {
            for (const std::int64_t expiryNs : { -HOUR, HOUR, DAY, 30 * DAY, 700 * DAY })
            {
                inputs.instruments[++id] = { type, 6, strike, 10.0, expiryNs };
            }
        }
    }
    auto book = emptyBook(0, LIMIT);
    book.setMarket(6, inputs.market.at(6));
    for (const auto& [instrumentId, listed] : inputs.instruments)
    {
        book.setInstrument(instrumentId, listed);
        if (listed.type == InstrumentType::Future)
        {
            inputs.futurePrices[instrumentId] = 50.0;
            book.setFuturePrice(instrumentId, 50.0);
        }
        // An account for each, with an order the other way.
        inputs.positions[{ instrumentId, instrumentId }] = 1;
        inputs.open[{ instrumentId, instrumentId }] = { 0, 1 };
        book.setPosition(instrumentId, instrumentId, 1);
        book.setOpenOrders(instrumentId, instrumentId, { 0, 1 });
    }

    std::uint64_t random = 5;
    const auto next = [&] {
        random = random * 6'364'136'223'846'793'005 + 1'442'695'040'888'963'407;
        return static_cast<double>(random >> 33) / static_cast<double>(std::uint64_t{ 1 } << 31) - 0.5;
    };
    std::size_t leftOut = 0;
    auto& market = inputs.market.at(6);
    for (int step = 0; step < 60; ++step)
    {
        // For a while only the volatility moves, or the prices that the spot has made due would hide what it does.
        market.spot *= step < 30 ? 1.0 + 0.8 * LIMIT * next() : 1.0;
        market.volatility += 0.002 * next();
        book.setMarket(6, market);
        for (auto& [instrumentId, price] : inputs.futurePrices)
        {
            price *= 1.0 + 0.8 * LIMIT * next();
            book.setFuturePrice(instrumentId, price);
        }
        const auto expected = bookOf(inputs);
        for (const auto& [instrumentId, listed] : inputs.instruments)
        {
            const Holder holder{ Kind::Account, instrumentId };
            const auto held = *book.heldPnl(holder);
            const auto heldNow = *expected.heldPnl(holder);
            const auto worst = *book.worstOrderPnl(holder);
            const auto worstNow = *expected.worstOrderPnl(holder);
            leftOut += held != heldNow ? 1 : 0;
            for (std::size_t i = 0; i < held.size(); ++i)
            {
                const double shocked = std::exp(m_scenarios->spotLogReturn(0)[i]);
                const double factor = !isOption(listed.type)
                                          ? std::abs(shocked - 1.0)
                                          : std::max(1.0, shocked * std::max(1.0, m_scenarios->volatilityFactor(0)[i]));
                // The move is of the price before, and the kernel's rounding comes to 1e-6 of the price for each side.
                const double most = 10.0 * market.spot * (1.001 * LIMIT * factor + 2e-6);
                ASSERT_LE(std::abs(held[i] - heldNow[i]), most) << "instrument " << instrumentId << " step " << step;
                ASSERT_LE(std::abs(worst[i] - worstNow[i]), most) << "instrument " << instrumentId;
            }
        }
    }
    EXPECT_GT(leftOut, 1'000u);
}

// Many small moves are a large one.
TEST_F(ScenarioBookTest, SmallMovesCannotAddUpUnseen)
{
    auto inputs = someInputs();
    inputs.positions = { { { 1, 1 }, 10 } };
    auto book = emptyBook(0, 0.001);
    book.setMarket(5, inputs.market.at(5));
    book.setInstrument(1, inputs.instruments.at(1));
    book.setPosition(1, 1, 10);
    const double before = book.tailOf(BOOK)->valueAtRisk99;
    book.setMarket(5, { 100.09, 0.2, 0.03, 0.0 });
    EXPECT_EQ(book.tailOf(BOOK)->valueAtRisk99, before);
    book.setMarket(5, { 100.11, 0.2, 0.03, 0.0 });
    EXPECT_NEAR(book.tailOf(BOOK)->valueAtRisk99, 1.0011 * before, 1e-5 * before);
    // What is new to the book has the present price at once.
    book.setMarket(5, { 100.15, 0.2, 0.03, 0.0 });
    book.setInstrument(9, inputs.instruments.at(1));
    book.setPosition(2, 9, 10);
    EXPECT_NEAR(book.tailOf({ Kind::Account, 2 })->valueAtRisk99, 1.0015 * before, 1e-5 * before);
    EXPECT_NEAR(book.tailOf({ Kind::Account, 1 })->valueAtRisk99, 1.0011 * before, 1e-5 * before);
}

TEST_F(ScenarioBookTest, ARateOrAYieldAlwaysCountsForOptions)
{
    auto inputs = someInputs();
    for (const UnderlyingMarket& market : { UnderlyingMarket{ 50.0, 0.3, 0.0301, 0.01 }, { 50.0, 0.3, 0.03, 0.0101 } })
    {
        auto book = emptyBook(0, 0.5);
        book.setMarket(6, inputs.market.at(6));
        for (const std::uint32_t id : { 2u, 3u })
        {
            book.setInstrument(id, inputs.instruments.at(id));
            book.setPosition(id, id, 1);
        }
        const auto stock = book.heldPnl({ Kind::Account, 2 });
        const auto option = book.heldPnl({ Kind::Account, 3 });
        book.setMarket(6, market);
        EXPECT_EQ(book.heldPnl({ Kind::Account, 2 }), stock);
        EXPECT_NE(book.heldPnl({ Kind::Account, 3 }), option);
    }
}

TEST_F(ScenarioBookTest, HasNoFiguresOnlyForThoseWhoHaveWhatCannotBePriced)
{
    auto inputs = someInputs();
    inputs.market.erase(6);
    auto book = bookOf(inputs);
    book.setPosition(1, 1, 10);
    book.setPosition(2, 2, 10);
    book.setPosition(3, 99, 10); // not defined
    EXPECT_TRUE(book.tailOf({ Kind::Account, 1 }));
    EXPECT_FALSE(book.tailOf({ Kind::Account, 2 }));
    EXPECT_FALSE(book.tailOf({ Kind::Account, 3 }));
    EXPECT_FALSE(book.tailOf(BOOK));
    book.setMarket(6, { 50.0, 0.3, 0.03, 0.01 });
    EXPECT_TRUE(book.tailOf({ Kind::Account, 2 }));
    EXPECT_FALSE(book.tailOf(BOOK));
    book.setPosition(3, 99, 0);
    EXPECT_TRUE(book.tailOf(BOOK));
}

TEST_F(ScenarioBookTest, ComesBackFromAmountsThatAreTooLarge)
{
    constexpr auto MAX = std::numeric_limits<std::int64_t>::max();
    constexpr auto MIN = std::numeric_limits<std::int64_t>::min();
    auto inputs = someInputs();
    inputs.positions = { { { 1, 1 }, 10 }, { { 2, 3 }, -4 } };
    inputs.open = { { { 1, 3 }, { 2, 1 } } };
    auto book = bookOf(inputs);
    auto expected = bookOf(inputs);

    // Too much at once, too much together, and a price beyond counting.
    for (const std::int64_t quantity : { MAX, MIN, std::int64_t{ 300'000'000'000 } })
    {
        for (std::uint32_t account = 10; account < 16; ++account)
        {
            book.setPosition(account, 2, quantity);
            book.setOpenOrders(account, 1, { MAX, MAX });
        }
        EXPECT_FALSE(book.tailOf(BOOK));
        EXPECT_FALSE(book.worstOrderPnl(BOOK));
        EXPECT_TRUE(book.tailOf({ Kind::Account, 1 }));
        for (std::uint32_t account = 10; account < 16; ++account)
        {
            book.setPosition(account, 2, 0);
            book.setOpenOrders(account, 1, {});
        }
        ASSERT_NO_FATAL_FAILURE(expectEqual(book, expected));
    }
    for (const double spot : { 1e15, 1e300, std::numeric_limits<double>::max() })
    {
        book.setMarket(5, { spot, 0.2, 0.03, 0.0 });
        EXPECT_FALSE(book.tailOf({ Kind::Account, 1 }));
        EXPECT_TRUE(book.tailOf({ Kind::Account, 2 }));
    }
    book.setMarket(5, inputs.market.at(5));
    ASSERT_NO_FATAL_FAILURE(expectEqual(book, expected));
}

} // namespace
} // namespace org::limitless::riskeron::server
