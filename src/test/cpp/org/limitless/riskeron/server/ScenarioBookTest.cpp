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
        std::map<Key, std::int64_t> positions;
        std::map<Key, OpenQuantity> open;
        Accounts accounts;
        std::int64_t timeNs = 0;
    };

    ScenarioBook emptyBook(const std::int64_t timeNs = 0) const
    {
        return { m_pricer, m_underlyingIds, timeNs };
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

    // Stock 1 on underlying 5, stock 2 and options 3 and 4 on underlying 6.
    static Inputs someInputs()
    {
        Inputs inputs;
        inputs.instruments = { { 1, { InstrumentType::Underlying, 5, 0.0, 1.0, 0 } },
                               { 2, { InstrumentType::Underlying, 6, 0.0, 1.0, 0 } },
                               { 3, { InstrumentType::Call, 6, 52.0, 100.0, 60 * DAY } },
                               { 4, { InstrumentType::Put, 6, 48.0, 100.0, 90 * DAY } } };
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
        auto book = emptyBook();
        for (int step = 1; step <= 300; ++step)
        {
            const Key key{ 1 + next(6), 1 + next(10) };
            switch (next(12))
            {
                case 0: {
                    // Underlying 8 has no shocks.
                    const auto type = static_cast<InstrumentType>(next(3));
                    const ListedInstrument listed{ type, 5 + next(10) / 3, 40.0 + next(70), 1.0 + next(3),
                                                   static_cast<std::int64_t>(next(100)) * DAY };
                    inputs.instruments[key.second] = listed;
                    book.setInstrument(key.second, listed);
                    break;
                }
                case 1:
                case 2:
                case 3: {
                    const std::uint32_t id = 5 + next(3);
                    const UnderlyingMarket market{ 50.0 + next(1'000) * 0.1, 0.1 + next(30) * 0.01, 0.03, 0.01 };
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
    inputs.positions = { { { 1, 1 }, 100 }, { { 2, 2 }, 500 }, { { 2, 4 }, 5 }, { { 3, 3 }, -7 }, { { 4, 1 }, -30 } };
    auto book = bookOf(inputs);

    const auto expect = [&](const Holder& holder, const std::vector<std::uint32_t>& accounts) {
        RiskInputs reference;
        reference.instruments = inputs.instruments;
        reference.market = inputs.market;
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
