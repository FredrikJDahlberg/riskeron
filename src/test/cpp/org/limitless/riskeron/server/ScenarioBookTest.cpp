#include "org/limitless/riskeron/server/ScenarioBook.hpp"

#include <functional>
#include <gtest/gtest.h>
#include <vector>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "ManualExecutor.hpp"
#include "org/limitless/riskeron/PreTradeRisk.hpp"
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

    // Takes in everything that is under way, and what follows from it.
    static void settle(ScenarioBook& book, ManualExecutor& executor)
    {
        do
        {
            executor.finish();
        } while (book.takeIn());
        ASSERT_FALSE(book.oldestDue());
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
                // Not to the last digit: a future's delta is made with the spot, which cancels out but for the
                // rounding.
                const auto near = [](const double a, const double b) { EXPECT_NEAR(a, b, 1e-12 * std::abs(b) + 1e-9); };
                const auto exposure = actual.riskOf(holder)->exposure;
                const auto expectedExposure = expected.riskOf(holder)->exposure;
                near(exposure.value, expectedExposure.value);
                near(exposure.delta, expectedExposure.delta);
                near(exposure.gamma, expectedExposure.gamma);
                near(exposure.vega, expectedExposure.vega);
                near(exposure.theta, expectedExposure.theta);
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
    std::size_t takenIn = 0;
    std::size_t refreshedMeanwhile = 0;
    for (int round = 0; round < 60; ++round)
    {
        SCOPED_TRACE(round);
        Inputs inputs;
        // Every other book leaves out small moves, and has to take them in when told to.
        const bool isExact = round % 2 == 0;
        ManualExecutor executor;
        auto book = emptyBook(0, isExact ? 0.0 : 0.2);
        // And half of them have prices worked out elsewhere, while other things change.
        const bool isShared = round >= 30;
        if (isShared)
        {
            book.priceOn(executor);
        }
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
                    const UnderlyingMarket market{ 50.0 + next(4) * 20.0, 0.1 + next(2) * 0.1, 0.01 * next(2),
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
            for (std::uint32_t i = next(4); i > 0 && executor.waiting() > 0; --i)
            {
                executor.doStep(next(static_cast<std::uint32_t>(executor.waiting())));
            }
            if (next(3) == 0)
            {
                takenIn += book.takeIn() ? 1 : 0;
            }
            if (step % 7 == 0)
            {
                static_cast<void>(book.tailOf(BOOK)); // so that a kept figure can be wrong
            }
            if (step % 20 == 0)
            {
                auto expected = bookOf(inputs);
                if (isShared && isExact && step % 40 == 0)
                {
                    ASSERT_NO_FATAL_FAILURE(settle(book, executor));
                }
                else
                {
                    refreshedMeanwhile += book.oldestDue() ? 1 : 0;
                    book.refresh(); // overtakes what is under way
                }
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
        ASSERT_NO_FATAL_FAILURE(settle(book, executor));
        ASSERT_TRUE(book.holders().empty());
    }
    EXPECT_GT(takenIn, 200u);
    EXPECT_GT(refreshedMeanwhile, 50u);
    EXPECT_GT(groups, 200u);
    EXPECT_GT(withoutFigures, 200u);
    EXPECT_GT(compared - withoutFigures, 500u);
}

// With many options, so that threads share them out, and all the time something else changes.
TEST_F(ScenarioBookTest, ThreadsGiveTheSameToTheLastDigit)
{
    auto inputs = someInputs();
    for (std::uint32_t id = 10; id < 90; ++id)
    {
        inputs.instruments[id] = { id % 2 == 0 ? InstrumentType::Call : InstrumentType::Put, 6, 20.0 + id, 100.0,
                                   (10 + id) * DAY };
        for (std::uint32_t account = 1; account <= 4; ++account)
        {
            inputs.positions[{ account, id }] = static_cast<std::int64_t>(id * account % 13) - 6;
            inputs.open[{ account, id }] = { id % 3, account % 2 };
        }
    }
    inputs.positions[{ 1, 2 }] = 100;
    ThreadPool pool(4);
    auto book = bookOf(inputs);
    book.priceOn(pool);
    const auto wait = [&] {
        while (book.oldestDue())
        {
            if (!book.takeIn())
            {
                std::this_thread::yield();
            }
        }
    };
    for (std::uint32_t step = 0; step < 300; ++step)
    {
        auto& market = inputs.market[5 + step % 2];
        market.spot *= step % 3 == 0 ? 1.01 : 0.995;
        book.setMarket(5 + step % 2, market);
        const Key key{ 1 + step % 4, 10 + step * 7 % 80 };
        inputs.positions[key] += 3;
        book.setPosition(key.first, key.second, inputs.positions[key]);
        inputs.open[key] = { step % 5, 1 };
        book.setOpenOrders(key.first, key.second, inputs.open[key]);
        book.takeIn();
        if (step % 50 == 49)
        {
            wait();
            auto expected = bookOf(inputs);
            ASSERT_NO_FATAL_FAILURE(expectEqual(book, expected)) << step;
        }
    }
    inputs.market[6].spot *= 1.1;
    book.setMarket(6, inputs.market[6]); // and ends with this under way
}

TEST_F(ScenarioBookTest, KeepsTheOldPricesUntilNewOnesAreTakenIn)
{
    auto inputs = someInputs();
    inputs.positions = { { { 1, 1 }, 10 }, { { 1, 3 }, 10 }, { { 2, 4 }, 5 } };
    auto book = bookOf(inputs);
    ManualExecutor executor;
    book.priceOn(executor);
    const auto before = book.heldPnl(BOOK);
    EXPECT_FALSE(book.oldestDue());

    auto& market = inputs.market[6];
    market.spot = 55.0;
    book.setMarket(6, market, 101);
    market.spot = 60.0;
    book.setMarket(6, market, 102); // the first is under way already
    market.spot = 61.0;
    book.setMarket(6, market, 103);
    EXPECT_EQ(book.heldPnl(BOOK), before);
    EXPECT_FALSE(book.takeIn());
    EXPECT_EQ(book.oldestDue(), 101);

    executor.finish();
    EXPECT_EQ(book.heldPnl(BOOK), before);
    EXPECT_TRUE(book.takeIn());
    EXPECT_EQ(book.oldestDue(), 102);
    auto expected = bookOf([&] {
        auto then = inputs;
        then.market[6].spot = 55.0;
        return then;
    }());
    expectEqual(book, expected);

    executor.finish();
    EXPECT_TRUE(book.takeIn());
    EXPECT_FALSE(book.oldestDue()) << "102 was replaced by 103 before its turn";
    auto last = bookOf(inputs);
    expectEqual(book, last);
}

// It is where the book still is, but not where it will be when what is under way is taken in.
TEST_F(ScenarioBookTest, APriceThatGoesBackMeanwhileCounts)
{
    auto inputs = someInputs();
    inputs.positions = { { { 1, 2 }, 10 }, { { 1, 3 }, 10 } };
    const auto market = inputs.market[6];
    auto book = bookOf(inputs);
    ManualExecutor executor;
    book.priceOn(executor);
    auto other = market;
    other.spot *= 1.1;
    book.setMarket(6, other, 101);
    book.setMarket(6, market, 102);
    executor.finish();
    EXPECT_TRUE(book.takeIn());
    EXPECT_EQ(book.oldestDue(), 102);
    settle(book, executor);
    auto expected = bookOf(inputs);
    expectEqual(book, expected);
}

// Those who have what has no price lack figures, so that is not put off.
TEST_F(ScenarioBookTest, AFirstPriceIsTakenInAtOnce)
{
    auto inputs = someInputs();
    inputs.positions = { { { 1, 3 }, 10 } };
    const auto market = inputs.market[6];
    inputs.market.erase(6);
    auto book = bookOf(inputs);
    ManualExecutor executor;
    book.priceOn(executor);
    EXPECT_FALSE(book.tailOf(BOOK));
    book.setMarket(6, market);
    EXPECT_TRUE(book.tailOf(BOOK));
    EXPECT_FALSE(book.oldestDue());
}

TEST_F(ScenarioBookTest, AnOptionCanLoseItsPriceAndGetItBack)
{
    auto inputs = someInputs();
    inputs.positions = { { { 1, 3 }, 10 }, { { 2, 1 }, 10 } };
    auto book = bookOf(inputs);
    ManualExecutor executor;
    book.priceOn(executor);
    auto& market = inputs.market[6];
    const double spot = std::exchange(market.spot, 1e30); // too much to be added up
    book.setMarket(6, market);
    EXPECT_TRUE(book.tailOf(BOOK));
    settle(book, executor);
    EXPECT_FALSE(book.tailOf(BOOK));
    EXPECT_FALSE(book.tailOf({ Kind::Account, 1 }));
    EXPECT_TRUE(book.tailOf({ Kind::Account, 2 }));
    market.spot = spot;
    book.setMarket(6, market);
    settle(book, executor);
    auto expected = bookOf(inputs);
    expectEqual(book, expected);
}

// A book can be given up before, while and after its prices are worked out.
TEST_F(ScenarioBookTest, LeavesNothingBehind)
{
    auto inputs = someInputs();
    inputs.positions = { { { 1, 3 }, 10 }, { { 1, 4 }, 10 }, { { 2, 1 }, 10 } };
    const auto users = m_pricer.use_count();
    for (const std::size_t steps : { 0, 1, 2, 3 })
    {
        SCOPED_TRACE(steps);
        ManualExecutor executor;
        {
            auto book = bookOf(inputs);
            book.priceOn(executor);
            for (const std::uint32_t id : { 5, 6 })
            {
                auto market = inputs.market[id];
                market.spot *= 1.1;
                book.setMarket(id, market);
            }
            for (std::size_t i = 0; i < steps && executor.waiting() > 0; ++i)
            {
                executor.doStep(0);
            }
        }
        executor.finish();
        EXPECT_EQ(m_pricer.use_count(), users);
    }
}

// More underlyings than are worked on at a time take turns, and those that wait take the newest price.
TEST_F(ScenarioBookTest, ManyUnderlyingsTakeTurns)
{
    std::vector<std::uint32_t> ids;
    for (std::uint32_t id = 1; id <= 20; ++id)
    {
        ids.push_back(id);
    }
    const ScenarioSet scenarios({ .id = 1, .seed = 8, .count = 100, .shocks = { 20, { 0.02, 0.05 } } });
    const auto pricer = std::make_shared<const ScenarioPricer>(scenarios);
    ScenarioBook book(pricer, ids, 0);
    ScenarioBook expected(pricer, ids, 0);
    ManualExecutor executor;
    book.priceOn(executor);
    for (auto* const one : { &book, &expected })
    {
        for (const std::uint32_t id : ids)
        {
            one->setInstrument(id, { InstrumentType::Call, id, 50.0, 1.0, 50 * DAY });
            one->setMarket(id, { 50.0, 0.2, 0.01, 0.0 });
            one->setPosition(1, id, id);
        }
    }
    for (const double spot : { 51.0, 52.0 })
    {
        for (const std::uint32_t id : ids)
        {
            book.setMarket(id, { spot, 0.2, 0.01, 0.0 }, 100 * static_cast<std::int64_t>(spot) + id);
            expected.setMarket(id, { spot, 0.2, 0.01, 0.0 });
        }
    }
    EXPECT_EQ(executor.waiting(), 8u);
    EXPECT_EQ(book.oldestDue(), 5'101);
    settle(book, executor);
    expectEqual(book, expected);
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
        const auto [tail, exposure] = computeRisk(backend, model.portfolio, model.market, *m_scenarios).book;
        const auto actual = book.tailOf(holder);
        ASSERT_TRUE(actual);
        EXPECT_NEAR(actual->valueAtRisk99, tail.valueAtRisk99, 1e-4 * tail.valueAtRisk99);
        EXPECT_NEAR(actual->expectedShortfall975, tail.expectedShortfall975, 1e-4 * tail.expectedShortfall975);
        // Both in double precision, but added up in another order.
        const auto live = book.riskOf(holder)->exposure;
        EXPECT_NEAR(live.value, exposure.value, 1e-9 * std::abs(exposure.value));
        EXPECT_NEAR(live.delta, exposure.delta, 1e-9 * std::abs(exposure.delta));
        EXPECT_NEAR(live.gamma, exposure.gamma, 1e-9 * std::abs(exposure.gamma));
        EXPECT_NEAR(live.vega, exposure.vega, 1e-9 * std::abs(exposure.vega));
        EXPECT_NEAR(live.theta, exposure.theta, 1e-9 * std::abs(exposure.theta));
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

// What a check has to say, computed in the plainest way: every position and order revalued in double precision.
class PlainCheck
{
  public:
    PlainCheck(const RiskInputs& inputs, const Accounts& accounts, const OpenOrders::Quantities& open,
               const ScenarioSet& scenarios) :
      m_inputs(inputs),
      m_accounts(accounts),
      m_open(open),
      m_scenarios(scenarios)
    {}

    [[nodiscard]] CheckedTrade operator()(const std::uint32_t accountId, const std::uint32_t instrumentId,
                                          const std::int64_t quantity) const
    {
        const auto isOwn = [&](const std::uint32_t id) { return id == accountId; };
        const auto trade = pnlOf(instrumentId, static_cast<double>(quantity));
        CheckedTrade checked;
        checked.impact.before = tailRisk(held(isOwn));
        checked.impact.after = tailRisk(sum(held(isOwn), trade));
        if (!m_accounts.isDefined(accountId))
        {
            return checked;
        }
        for (const auto& [subject, limits] : m_accounts.limitsOver(accountId))
        {
            const auto isUnder = [&, limited = subject](const std::uint32_t id) {
                return limited.isBook || m_accounts.isWithin(id, limited.accountId);
            };
            const auto positions = held(isUnder);
            const auto withOrders = sum(positions, worst(isUnder));
            checked.levels.push_back(
                { subject, limits, tailRisk(positions), tailRisk(withOrders), tailRisk(sum(withOrders, trade)) });
        }
        return checked;
    }

  private:
    using Pnl = std::vector<double>;

    static Pnl sum(Pnl a, const Pnl& b)
    {
        std::ranges::transform(a, b, a.begin(), std::plus<>());
        return a;
    }

    [[nodiscard]] Pnl pnlOf(const std::uint32_t instrumentId, const double quantity) const
    {
        Pnl pnl(m_scenarios.count(), 0.0);
        const auto& ids = m_inputs.scenarios->underlyingIds;
        const auto underlyingId = m_inputs.instruments.at(instrumentId).underlyingId;
        const auto index = static_cast<std::uint32_t>(std::ranges::find(ids, underlyingId) - ids.begin());
        Market market(ids.size());
        market[index] = m_inputs.market.at(underlyingId);
        addPnl(pnl, instrumentOf(m_inputs, instrumentId, index, 0), quantity, market, m_scenarios);
        return pnl;
    }

    template<typename Counts>
    [[nodiscard]] Pnl held(const Counts& counts) const
    {
        Pnl pnl(m_scenarios.count(), 0.0);
        for (const auto& [key, quantity] : m_inputs.positions)
        {
            if (counts(key.first))
            {
                pnl = sum(pnl, pnlOf(key.second, static_cast<double>(quantity)));
            }
        }
        return pnl;
    }

    template<typename Counts>
    [[nodiscard]] Pnl worst(const Counts& counts) const
    {
        Pnl pnl(m_scenarios.count(), 0.0);
        for (const auto& [key, open] : m_open)
        {
            if (counts(key.first))
            {
                for (const double quantity : { static_cast<double>(open.bought), -static_cast<double>(open.sold) })
                {
                    auto losses = pnlOf(key.second, quantity);
                    std::ranges::transform(losses, losses.begin(), [](const double x) { return std::min(x, 0.0); });
                    pnl = sum(pnl, losses);
                }
            }
        }
        return pnl;
    }

    const RiskInputs& m_inputs;
    const Accounts& m_accounts;
    const OpenOrders::Quantities& m_open;
    const ScenarioSet& m_scenarios;
};

class ScenarioBookCheckTest : public ScenarioBookTest
{
  protected:
    // Accounts 2 and 3 under 1, and 4 under 3, with limits on 1, 2 and the book. 5 may not trade.
    ScenarioBookCheckTest()
    {
        const auto some = someInputs();
        m_inputs.instruments = some.instruments;
        m_inputs.instruments[6] = { InstrumentType::Call, 5, 100.0, 10.0, 20 * DAY };
        m_inputs.futurePrices = some.futurePrices;
        m_inputs.market = some.market;
        ScenarioParameters parameters;
        parameters.underlyingIds = m_underlyingIds;
        m_inputs.scenarios = std::make_shared<const ScenarioParameters>(parameters);
        EXPECT_TRUE(m_accounts.define(1, { {}, SOME_LIMIT }));
        EXPECT_TRUE(m_accounts.define(2, { 1, SOME_LIMIT }));
        EXPECT_TRUE(m_accounts.define(3, { 1, {} }));
        EXPECT_TRUE(m_accounts.define(4, { 3, {} }));
        EXPECT_TRUE(m_accounts.limitBook(SOME_LIMIT));
    }

    std::uint32_t next(const std::uint32_t below)
    {
        m_random = m_random * 6'364'136'223'846'793'005 + 1'442'695'040'888'963'407;
        return static_cast<std::uint32_t>((m_random >> 33) % below);
    }

    void changeSomething()
    {
        const Key key{ 1 + next(5), 1 + next(6) };
        switch (next(4))
        {
            case 0:
                m_inputs.positions[key] = static_cast<std::int64_t>(next(41)) - 20;
                break;
            case 1:
                m_inputs.market[5 + next(2)].spot = 45.0 + next(80);
                break;
            case 2:
                m_inputs.futurePrices[5] = 45.0 + next(80);
                break;
            default:
                if (const OpenQuantity open{ next(3) * 7, next(3) * 5 }; open != OpenQuantity{})
                {
                    m_open[key] = open;
                }
                else
                {
                    m_open.erase(key);
                }
                break;
        }
    }

    static double largestDifference(const CheckedTrade& a, const CheckedTrade& b)
    {
        EXPECT_EQ(a.levels.size(), b.levels.size());
        double largest = 0.0;
        double difference = 0.0;
        const auto compare = [&](const TailRisk& x, const TailRisk& y) {
            for (const auto figure : { &TailRisk::valueAtRisk99, &TailRisk::expectedShortfall975 })
            {
                largest = std::max({ largest, std::abs(x.*figure), std::abs(y.*figure) });
                difference = std::max(difference, std::abs(x.*figure - y.*figure));
            }
        };
        compare(a.impact.before, b.impact.before);
        compare(a.impact.after, b.impact.after);
        for (std::size_t i = 0; i < std::min(a.levels.size(), b.levels.size()); ++i)
        {
            EXPECT_EQ(a.levels[i].subject, b.levels[i].subject);
            compare(a.levels[i].held, b.levels[i].held);
            compare(a.levels[i].before, b.levels[i].before);
            compare(a.levels[i].after, b.levels[i].after);
        }
        return difference / std::max(largest, 1.0); // less than a unit of the currency is nothing
    }

    RiskInputs m_inputs;
    Accounts m_accounts;
    OpenOrders::Quantities m_open;
    std::uint64_t m_random = 17;
};

TEST_F(ScenarioBookCheckTest, AgreesWithTheReferenceWhateverChanged)
{
    auto book = emptyBook();
    std::size_t levels = 0;
    for (int step = 0; step < 400; ++step)
    {
        SCOPED_TRACE(step);
        changeSomething();
        book.follow(m_inputs, m_accounts, m_open);
        const std::uint32_t account = 1 + next(5);
        const std::uint32_t instrument = 1 + next(6);
        const std::int64_t quantity = static_cast<std::int64_t>(next(41)) - 20;
        const auto actual = book.check(account, instrument, quantity);
        ASSERT_TRUE(actual);
        // The design's tolerance between single and double precision.
        const PlainCheck plain(m_inputs, m_accounts, m_open, *m_scenarios);
        ASSERT_LE(largestDifference(*actual, plain(account, instrument, quantity)), 1e-4);
        levels += actual->levels.size();
        // Asked again, and of a book made anew.
        const auto again = book.check(account, instrument, quantity);
        auto fresh = emptyBook();
        fresh.follow(m_inputs, m_accounts, m_open);
        const auto anew = fresh.check(account, instrument, quantity);
        ASSERT_TRUE(again && anew);
        ASSERT_EQ(largestDifference(*actual, *again), 0.0);
        ASSERT_EQ(largestDifference(*actual, *anew), 0.0);
    }
    EXPECT_GT(levels, 600u);
}

TEST_F(ScenarioBookCheckTest, SaysNothingOnlyOfThoseWithoutFigures)
{
    m_inputs.instruments[7] = { InstrumentType::Future, 5, 0.0, 10.0, 30 * DAY }; // without a price
    m_inputs.positions[{ 2, 7 }] = 1;
    ASSERT_TRUE(m_accounts.define(6, { {}, SOME_LIMIT }));
    ASSERT_TRUE(m_accounts.limitBook({}));
    auto book = emptyBook();
    book.follow(m_inputs, m_accounts, m_open);
    EXPECT_FALSE(book.check(2, 1, 1)) << "holds it";
    EXPECT_FALSE(book.check(4, 1, 1)) << "is under a limit with who holds it";
    EXPECT_TRUE(book.check(6, 1, 1));
    EXPECT_FALSE(book.check(6, 7, 1));
    EXPECT_FALSE(book.check(6, 99, 1)) << "not defined";
    EXPECT_FALSE(book.check(6, 1, std::numeric_limits<std::int64_t>::max())) << "too much to add up";
    m_inputs.futurePrices[7] = 100.0;
    book.follow(m_inputs, m_accounts, m_open);
    EXPECT_TRUE(book.check(4, 7, 1));
    // One that is lost, as by a definition that was undone, is no price either.
    m_inputs.futurePrices.erase(7);
    book.follow(m_inputs, m_accounts, m_open);
    EXPECT_FALSE(book.check(4, 1, 1));
}

} // namespace
} // namespace org::limitless::riskeron::server
