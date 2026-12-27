#include "org/limitless/riskeron/server/TradeChecker.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

#include "org/limitless/riskeron/FastCpuBackend.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"

namespace org::limitless::riskeron::server {
namespace {

constexpr std::uint32_t PARENT = 1;
constexpr std::uint32_t INSTRUMENTS = 8;

// Accounts 10 to 12 under account 1, all with limits, and the book's.
class TradeCheckerTest : public testing::Test
{
  protected:
    TradeCheckerTest()
    {
        const RiskLimits limits{ 1e6, 1e6 };
        EXPECT_TRUE(m_accounts.define(PARENT, { {}, limits }));
        for (std::uint32_t account = 10; account < 13; ++account)
        {
            EXPECT_TRUE(m_accounts.define(account, { PARENT, limits }));
        }
        EXPECT_TRUE(m_accounts.limitBook(limits));
        ScenarioParameters parameters;
        parameters.definition = { .id = 1, .seed = 5, .count = 3'000, .shocks = { { 0.02, 0.05 }, { 0.03, 0.05 } } };
        parameters.underlyingIds = { 1, 2 };
        m_inputs.market = { { 1, { 100.0, 0.2, 0.03, 0.0 } }, { 2, { 50.0, 0.3, 0.03, 0.01 } } };
        for (std::uint32_t id = 0; id < INSTRUMENTS; ++id)
        {
            const auto type = id < 2        ? InstrumentType::Underlying
                              : id % 2 == 0 ? InstrumentType::Call
                                            : InstrumentType::Put;
            const double strike = id < 2 ? 0.0 : (id % 2 == 0 ? 100.0 : 50.0) + id;
            m_inputs.instruments[id] = { type, 1 + id % 2, strike, 10.0, std::int64_t{ 10'000'000 } * 1'000'000'000 };
        }
        m_scenarios = std::make_shared<const ScenarioSet>(parameters.definition);
        m_pricer = std::make_shared<const ScenarioPricer>(*m_scenarios);
        m_inputs.scenarios = std::make_shared<const ScenarioParameters>(std::move(parameters));
        m_inputs.positions = { { { 10, 0 }, 40 }, { { 11, 2 }, -3 }, { { 12, 5 }, 6 } };
    }

    // Of the present inputs.
    std::unique_ptr<TradeChecker> checkerOf(const std::size_t unitBytes = TradeChecker::UNIT_BYTES)
    {
        const Cut cut{ 1, 0, std::make_shared<const RiskInputs>(m_inputs), false };
        auto model = modelOf(*cut.inputs, cut.valuationTimeNs);
        auto pnl = computePnl(m_backend, model.portfolio, model.market, *m_scenarios);
        return std::make_unique<TradeChecker>(cut, std::move(model), m_pricer, std::move(pnl), unitBytes);
    }

    CheckedTrade check(TradeChecker& checker, const std::uint32_t account, const std::uint32_t instrument,
                       const std::int64_t quantity)
    {
        const auto checked = checker.check(account, instrument, quantity, m_inputs, m_accounts, m_orders.quantities());
        EXPECT_TRUE(checked);
        return checked.value_or(CheckedTrade{});
    }

    // Up to a share of the largest figure.
    static void expectSame(const CheckedTrade& actual, const CheckedTrade& expected, const double tolerance)
    {
        ASSERT_EQ(actual.levels.size(), 3u);
        ASSERT_EQ(expected.levels.size(), 3u);
        double largest = 0.0;
        for (const auto& level : expected.levels)
        {
            largest =
                std::max({ largest, std::abs(level.held.expectedShortfall975),
                           std::abs(level.before.expectedShortfall975), std::abs(level.after.expectedShortfall975) });
        }
        const auto same = [&](const TailRisk& a, const TailRisk& b) {
            EXPECT_NEAR(a.valueAtRisk99, b.valueAtRisk99, tolerance * largest);
            EXPECT_NEAR(a.expectedShortfall975, b.expectedShortfall975, tolerance * largest);
        };
        same(actual.impact.before, expected.impact.before);
        same(actual.impact.after, expected.impact.after);
        for (std::size_t i = 0; i < 3; ++i)
        {
            EXPECT_EQ(actual.levels[i].subject, expected.levels[i].subject);
            same(actual.levels[i].held, expected.levels[i].held);
            same(actual.levels[i].before, expected.levels[i].before);
            same(actual.levels[i].after, expected.levels[i].after);
        }
    }

    FastCpuBackend m_backend{ 1 };
    RiskInputs m_inputs;
    Accounts m_accounts;
    OpenOrders m_orders;
    std::shared_ptr<const ScenarioSet> m_scenarios;
    std::shared_ptr<const ScenarioPricer> m_pricer;
};

// A limit reached exactly must not be broken by asking again.
TEST_F(TradeCheckerTest, TheSameQuestionGetsTheSameFigures)
{
    ASSERT_TRUE(m_orders.open(1, { 11, 3, 5 }));
    const auto checker = checkerOf();
    for (std::uint32_t instrument = 0; instrument < INSTRUMENTS; ++instrument)
    {
        const auto first = check(*checker, 10, instrument, 7);
        expectSame(check(*checker, 10, instrument, 7), first, 0.0);
        expectSame(check(*checkerOf(), 10, instrument, 7), first, 0.0);
        // Room for one price only, so that each instrument displaces the other.
        expectSame(check(*checkerOf(1), 10, instrument, 7), first, 0.0);
    }
}

// The one that lives adds only what changes; the other is made anew and adds up everything.
TEST_F(TradeCheckerTest, KeepsUpWithOrdersAndFills)
{
    const auto living = checkerOf();
    const auto forgetful = checkerOf(1);
    std::uint64_t random = 3;
    const auto next = [&](const std::uint32_t below) {
        random = random * 6'364'136'223'846'793'005 + 1'442'695'040'888'963'407;
        return static_cast<std::uint32_t>((random >> 33) % below);
    };
    std::size_t partial = 0;
    for (std::uint64_t id = 1; id <= 400; ++id)
    {
        const std::uint32_t account = 10 + next(3);
        const std::uint32_t instrument = next(INSTRUMENTS);
        const std::int64_t quantity = static_cast<std::int64_t>(1 + next(20)) * (next(2) == 0 ? 1 : -1);
        ASSERT_TRUE(m_orders.open(id, { account, instrument, quantity }));
        if (id > 6)
        {
            const std::uint64_t old = id - 1 - next(6);
            if (const auto found = m_orders.orders().find(old); found != m_orders.orders().end())
            {
                const auto order = found->second;
                if (next(2) == 0)
                {
                    const std::int64_t filled = order.quantity / 2 != 0 ? order.quantity / 2 : order.quantity;
                    partial += filled != order.quantity ? 1 : 0;
                    m_orders.fill(old, { order.accountId, order.instrumentId, filled });
                    m_inputs.positions[{ order.accountId, order.instrumentId }] += filled;
                    living->onFill(order.accountId);
                    forgetful->onFill(order.accountId);
                }
                else
                {
                    m_orders.close(old);
                }
            }
        }
        if (id % 100 == 0) // and none at all now and then
        {
            while (!m_orders.orders().empty())
            {
                m_orders.close(m_orders.orders().begin()->first);
            }
        }
        const auto expected = check(*checkerOf(), account, instrument, quantity);
        // What adding and subtracting some hundred numbers rounds, and a fill is added to what the cut summed.
        expectSame(check(*living, account, instrument, quantity), expected, 1e-11);
        expectSame(check(*forgetful, account, instrument, quantity), expected, 1e-11);
    }
    EXPECT_GT(partial, 20u);
}

TEST_F(TradeCheckerTest, PreparationChangesNoFigure)
{
    ASSERT_TRUE(m_orders.open(1, { 11, 3, 5 }));
    ASSERT_TRUE(m_orders.open(2, { 10, 4, -2 }));
    const CheckContext context{ std::make_shared<const Accounts>(m_accounts), m_orders.quantities() };
    // Room for no sum, for the book's alone, and for all.
    const std::size_t one = 2 * sizeof(double) * m_scenarios->count();
    for (const std::size_t bytes : { std::size_t{ 0 }, one, TradeChecker::PREPARED_BYTES })
    {
        for (std::uint32_t account = 10; account < 13; ++account)
        {
            const auto prepared = checkerOf();
            prepared->prepare(context, bytes);
            expectSame(check(*prepared, account, 3, 7), check(*checkerOf(), account, 3, 7), 0.0);
        }
    }
    const auto unprepared = checkerOf();
    unprepared->prepare({});
    expectSame(check(*unprepared, 10, 3, 7), check(*checkerOf(), 10, 3, 7), 0.0);
}

TEST_F(TradeCheckerTest, APreparedOneKeepsUp)
{
    ASSERT_TRUE(m_orders.open(1, { 11, 3, 5 }));
    ASSERT_TRUE(m_orders.open(2, { 10, 4, -2 }));
    ASSERT_TRUE(m_orders.open(3, { 12, 0, 30 }));
    const auto prepared = checkerOf();
    prepared->prepare({ std::make_shared<const Accounts>(m_accounts), m_orders.quantities() });
    m_orders.close(1);
    m_orders.fill(3, { 12, 0, 20 });
    ASSERT_TRUE(m_orders.open(4, { 11, 7, -4 }));
    m_inputs.positions[{ 12, 0 }] += 20;
    prepared->onFill(12);
    const auto expected = check(*checkerOf(), 10, 2, 3);
    expectSame(check(*prepared, 10, 2, 3), expected, 1e-11);

    // An order for what the cut does not have leaves the preparation incomplete, and the check without an answer.
    const auto other = checkerOf();
    m_inputs.instruments[50] = m_inputs.instruments[0];
    ASSERT_TRUE(m_orders.open(5, { 11, 50, 1 }));
    other->prepare({ std::make_shared<const Accounts>(m_accounts), m_orders.quantities() });
    EXPECT_FALSE(other->check(10, 2, 3, m_inputs, m_accounts, m_orders.quantities()));
    m_orders.close(5);
    expectSame(check(*other, 10, 2, 3), expected, 1e-11);
}

} // namespace
} // namespace org::limitless::riskeron::server
