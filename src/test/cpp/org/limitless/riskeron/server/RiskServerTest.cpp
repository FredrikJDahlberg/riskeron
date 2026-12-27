#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>

#include <gtest/gtest.h>

#include "ManualExecutor.hpp"
#include "org/limitless/riskeron/FastCpuBackend.hpp"
#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/server/Codec.hpp"
#include "org/limitless/riskeron/server/RiskServer.hpp"
#include "org/limitless/riskeron/server/SyntheticFeed.hpp"

namespace org::limitless::riskeron::server {
namespace {

constexpr std::int32_t SERVER = 20;
constexpr std::int32_t FEED = 21;
constexpr std::int64_t SECOND = 1'000'000'000;
constexpr std::int64_t START = 1'800'000'000 * SECOND;

// Computes when told to, on the calling thread.
class ManualWorker final : public Worker
{
  public:
    explicit ManualWorker(const BackendFactory& createBackend) : m_calculator(createBackend)
    {}

    void submit(const Cut& cut, const CheckContext& context, const std::uint64_t term) override
    {
        m_waiting = { cut, context, term };
        m_hasWaiting = true;
    }

    std::optional<RunOutput> poll() override
    {
        return std::exchange(m_finished, std::nullopt);
    }

    void compute()
    {
        if (std::exchange(m_hasWaiting, false))
        {
            m_finished = std::apply([&](const auto&... job) { return m_calculator.compute(job...); }, m_waiting);
        }
    }

  private:
    CutCalculator m_calculator;
    std::tuple<Cut, CheckContext, std::uint64_t> m_waiting;
    bool m_hasWaiting = false;
    std::optional<RunOutput> m_finished;
};

struct Sequenced
{
    std::int64_t seqNo = 0;
    std::int32_t sourceId = 0;
    std::int32_t connectionId = 0;
    std::vector<char> bytes; // empty for a heartbeat
    std::int64_t timeNs = 0;
};

// What the cluster does to its applications: one order for all, and at a failover the loss of what was on its way.
class FakeCluster
{
  public:
    struct Replica final : LogPublisher
    {
        Replica(FakeCluster& cluster, const BackendFactory& createBackend) :
          m_cluster(cluster),
          worker(createBackend),
          server(SERVER, worker, pricing, *this)
        {}

        bool publish(const std::span<const char> message) override
        {
            return m_cluster.offer({ 0, SERVER, -1, { message.begin(), message.end() } });
        }

        bool reply(const Requester& requester, const std::span<const char> message) override
        {
            return m_cluster.offer(
                { 0, requester.sourceId, requester.connectionId, { message.begin(), message.end() } });
        }

        FakeCluster& m_cluster;
        ManualWorker worker;
        ManualExecutor pricing;
        RiskServer server;
    };

    explicit FakeCluster(const std::vector<BackendFactory>& backends)
    {
        for (const auto& backend : backends)
        {
            replicas.push_back(std::make_unique<Replica>(*this, backend));
        }
        leader().onLeadershipChanged(true);
    }

    RiskServer& leader()
    {
        return replicas[m_leader]->server;
    }

    bool offer(Sequenced message)
    {
        if (inFlight.size() >= window)
        {
            return false;
        }
        inFlight.push_back(std::move(message));
        return true;
    }

    void sequence(Sequenced message)
    {
        message.seqNo = static_cast<std::int64_t>(log.size()) + 1;
        message.timeNs = timeNs;
        log.push_back(std::move(message));
        for (const auto& replica : replicas)
        {
            deliver(log.back(), replica->server);
        }
    }

    static void deliver(const Sequenced& message, RiskServer& server)
    {
        if (message.bytes.empty())
        {
            server.onTime(message.timeNs);
        }
        else
        {
            server.onMessage(
                { message.seqNo, message.sourceId, message.connectionId, 1, message.bytes, message.timeNs });
        }
    }

    void heartbeat()
    {
        timeNs += SECOND;
        sequence({});
    }

    void sequenceInFlight(std::size_t count)
    {
        for (; count > 0 && !inFlight.empty(); --count)
        {
            auto message = std::move(inFlight.front());
            inFlight.pop_front();
            sequence(std::move(message));
        }
    }

    void failOver()
    {
        leader().onLeadershipChanged(false);
        inFlight.clear();
        m_leader = (m_leader + 1) % replicas.size();
        leader().onLeadershipChanged(true);
    }

    // Lets the leader work until there is nothing left to do.
    void settle()
    {
        std::size_t idle = 0;
        while (idle < 2)
        {
            const int work = leader().doWork();
            replicas[m_leader]->worker.compute();
            replicas[m_leader]->pricing.finish();
            idle = work == 0 && inFlight.empty() ? idle + 1 : 0;
            sequenceInFlight(inFlight.size());
        }
    }

    // From now on every replica keeps the live figures.
    void catchUp()
    {
        for (const auto& replica : replicas)
        {
            replica->server.onCaughtUp();
        }
    }

    // Lets the others get ready to lead.
    void letFollowersWork()
    {
        for (std::size_t i = 0; i < replicas.size(); ++i)
        {
            for (int round = 0; i != m_leader && round < 10; ++round)
            {
                replicas[i]->server.doWork();
                replicas[i]->worker.compute();
                replicas[i]->pricing.finish();
            }
        }
    }

    // Has the leader take in every price that there is.
    void takeInPrices()
    {
        for (int i = 0; i < 10; ++i)
        {
            replicas[m_leader]->pricing.finish();
            leader().doWork();
        }
    }

    void expectEqualStates()
    {
        const auto expected = replicas.front()->server.state().serialize();
        for (const auto& replica : replicas)
        {
            EXPECT_TRUE(replica->server.state().serialize() == expected);
        }
    }

    // Decoded messages of one type, with their place in the log.
    template<typename Message, typename Visit>
    void forEach(Visit&& visit) const
    {
        for (const auto& entry : log)
        {
            if (!entry.bytes.empty() && Decoder(entry.bytes).templateId() == Message::sbeTemplateId())
            {
                visit(entry, Decoder(entry.bytes).decode<Message>());
            }
        }
    }

    [[nodiscard]] std::map<std::int64_t, int> completedRuns() const
    {
        std::map<std::int64_t, int> runs;
        forEach<sbe::RiskRunCompleted>([&](const auto&, const auto& message) { ++runs[message.cut()]; });
        return runs;
    }

    std::vector<std::unique_ptr<Replica>> replicas;
    std::vector<Sequenced> log;
    std::deque<Sequenced> inFlight;
    std::size_t window = 1'000;
    std::int64_t timeNs = START;

  private:
    std::size_t m_leader = 0;
};

std::unique_ptr<Backend> fastCpu()
{
    return std::make_unique<FastCpuBackend>(1);
}

std::unique_ptr<Backend> reference()
{
    return std::make_unique<ReferenceBackend>();
}

constexpr SyntheticSize SMALL{ .underlyings = 3,
                               .instruments = 20,
                               .accounts = 4,
                               .positionsPerAccount = 6,
                               .scenarios = 500,
                               .futures = 3 };
constexpr std::size_t RUN_LENGTH = 7; // started, four accounts, the book, completed

class RiskServerTest : public testing::Test
{
  protected:
    void feed(FakeCluster& cluster, const std::uint64_t count)
    {
        for (std::uint64_t i = 0; i < count; ++i)
        {
            cluster.sequence({ 0, FEED, -1, m_feed.message(m_next++, START) });
        }
    }

    static void query(FakeCluster& cluster, const std::uint64_t correlationId, const std::uint32_t accountId,
                      const sbe::Scope::Value scope = sbe::Scope::ACCOUNT)
    {
        cluster.sequence({ 0, FEED, 9, encoded<sbe::RiskQuery>([&](sbe::RiskQuery& message) {
                               message.correlationId(correlationId).accountId(accountId).scope(scope);
                           }) });
    }

    struct Queried
    {
        sbe::QueryStatus::Value status;
        std::int64_t cut;
        std::int64_t valuationTimeNs;
        AccountRisk risk;
        sbe::MarketState::Value market;
        std::int64_t marketHeardNs;
    };

    // By correlationId. Fails if a query has two.
    static std::map<std::uint64_t, Queried> queryReplies(const FakeCluster& cluster)
    {
        std::map<std::uint64_t, Queried> replies;
        cluster.forEach<sbe::RiskQueryReply>([&](const Sequenced&, const sbe::RiskQueryReply& reply) {
            const Queried queried{ reply.status(),
                                   reply.cut(),
                                   reply.valuationTimeNs(),
                                   { { reply.valueAtRisk99(), reply.expectedShortfall975() },
                                     { reply.value(), reply.delta(), reply.gamma(), reply.vega(), reply.theta() } },
                                   reply.marketState(),
                                   reply.marketHeardNs() };
            EXPECT_TRUE(replies.emplace(reply.correlationId(), queried).second);
        });
        return replies;
    }

    static void expectNear(const AccountRisk& actual, const AccountRisk& expected, const double tolerance)
    {
        const auto near = [&](const double a, const double b) { EXPECT_NEAR(a, b, tolerance * std::abs(b)); };
        near(actual.tail.valueAtRisk99, expected.tail.valueAtRisk99);
        near(actual.tail.expectedShortfall975, expected.tail.expectedShortfall975);
        near(actual.exposure.value, expected.exposure.value);
        near(actual.exposure.delta, expected.exposure.delta);
        near(actual.exposure.gamma, expected.exposure.gamma);
        near(actual.exposure.vega, expected.exposure.vega);
        near(actual.exposure.theta, expected.exposure.theta);
    }

    static void check(FakeCluster& cluster, const std::uint64_t correlationId, const std::uint32_t accountId,
                      const std::uint32_t instrumentId, const std::int64_t quantity,
                      const std::uint64_t orderId = sbe::TradeCheck::orderIdNullValue())
    {
        cluster.sequence({ 0, FEED, 9, encoded<sbe::TradeCheck>([&](sbe::TradeCheck& message) {
                               message.correlationId(correlationId)
                                   .accountId(accountId)
                                   .instrumentId(instrumentId)
                                   .quantity(quantity)
                                   .orderId(orderId);
                           }) });
    }

    struct Checked
    {
        sbe::CheckStatus::Value status;
        std::int64_t cut;
        std::int64_t valuationTimeNs;
        double before;
        double after;
        double shortfallAfter;
        double delta;
        sbe::CheckDecision::Value decision;
        RiskSubject decider;
        double risk;
        double limit;
        sbe::MarketState::Value market;
        std::int64_t marketSinceNs;
        std::int64_t marketHeardNs;
    };

    // By correlationId. Fails if a check has two.
    static std::map<std::uint64_t, Checked> checkReplies(const FakeCluster& cluster)
    {
        std::map<std::uint64_t, Checked> replies;
        cluster.forEach<sbe::TradeCheckReply>([&](const Sequenced& entry, const sbe::TradeCheckReply& reply) {
            EXPECT_EQ(entry.sourceId, FEED);
            EXPECT_EQ(entry.connectionId, 9);
            const Checked checked{ reply.status(),
                                   reply.cut(),
                                   reply.valuationTimeNs(),
                                   reply.valueAtRisk99Before(),
                                   reply.valueAtRisk99After(),
                                   reply.expectedShortfall975After(),
                                   reply.delta(),
                                   reply.decision(),
                                   { reply.decidingScope() == sbe::Scope::BOOK, reply.decidingAccountId() },
                                   reply.decidingRisk(),
                                   reply.decidingLimit(),
                                   reply.marketState(),
                                   reply.marketStateSinceNs(),
                                   reply.marketHeardNs() };
            EXPECT_TRUE(replies.emplace(reply.correlationId(), checked).second);
        });
        return replies;
    }

    static void fill(FakeCluster& cluster, const std::uint32_t accountId, const std::uint32_t instrumentId,
                     const std::int64_t quantity, const std::uint64_t orderId = sbe::Fill::orderIdNullValue())
    {
        cluster.sequence({ 0, FEED, -1, encoded<sbe::Fill>([&](sbe::Fill& message) {
                               message.fillId(0)
                                   .quantity(quantity)
                                   .price(1.0)
                                   .accountId(accountId)
                                   .instrumentId(instrumentId)
                                   .orderId(orderId);
                           }) });
    }

    static void define(FakeCluster& cluster, const std::uint32_t accountId, const std::optional<std::uint32_t> parentId,
                       const RiskLimits& limits, const sbe::Scope::Value scope = sbe::Scope::ACCOUNT)
    {
        using Message = sbe::AccountDefinition;
        cluster.sequence(
            { 0, FEED, -1, encoded<Message>([&](Message& message) {
                  message.accountId(accountId)
                      .parentId(parentId.value_or(Message::parentIdNullValue()))
                      .valueAtRisk99Limit(limits.valueAtRisk99.value_or(Message::valueAtRisk99LimitNullValue()))
                      .expectedShortfall975Limit(
                          limits.expectedShortfall975.value_or(Message::expectedShortfall975LimitNullValue()))
                      .scope(scope);
              }) });
    }

    static void setStatus(FakeCluster& cluster, const RiskSubject& subject, const sbe::AccountStatus::Value status)
    {
        cluster.sequence({ 0, FEED, -1, encoded<sbe::AccountStatusChange>([&](sbe::AccountStatusChange& message) {
                               message.accountId(subject.accountId)
                                   .scope(subject.isBook ? sbe::Scope::BOOK : sbe::Scope::ACCOUNT)
                                   .status(status);
                           }) });
    }

    // Checks a trade and waits for the answer.
    static Checked checked(FakeCluster& cluster, const std::uint32_t accountId, const std::uint32_t instrumentId,
                           const std::int64_t quantity)
    {
        const std::uint64_t id = checkReplies(cluster).size() + 1;
        check(cluster, id, accountId, instrumentId, quantity);
        cluster.settle();
        return checkReplies(cluster).at(id);
    }

    static void close(FakeCluster& cluster, const std::uint64_t orderId)
    {
        cluster.sequence(
            { 0, FEED, -1, encoded<sbe::OrderClosed>([&](sbe::OrderClosed& message) { message.orderId(orderId); }) });
    }

    // Asks to open an order and waits for the answer.
    static Checked ordered(FakeCluster& cluster, const std::uint64_t orderId, const std::uint32_t accountId,
                           const std::uint32_t instrumentId, const std::int64_t quantity)
    {
        const std::uint64_t id = checkReplies(cluster).size() + 1;
        check(cluster, id, accountId, instrumentId, quantity, orderId);
        cluster.settle();
        return checkReplies(cluster).at(id);
    }

    // What the reference gives for accounts together once one of them has made a trade.
    static double valueAtRiskOf(const RiskState& state, const std::vector<std::uint32_t>& accountIds,
                                const std::uint32_t instrumentId, const std::int64_t quantity)
    {
        return tailOf(state, accountIds, { { instrumentId, quantity } }).valueAtRisk99;
    }

    // The same for any trades of theirs.
    static TailRisk tailOf(const RiskState& state, const std::vector<std::uint32_t>& accountIds,
                           const std::vector<std::pair<std::uint32_t, std::int64_t>>& trades)
    {
        const Cut now = state.cutForChecks(START + SECOND);
        auto inputs = *now.inputs;
        inputs.positions.clear();
        for (const auto& [key, held] : now.inputs->positions)
        {
            if (std::ranges::count(accountIds, key.first) != 0)
            {
                inputs.positions[{ 1, key.second }] += held;
            }
        }
        for (const auto& [instrumentId, quantity] : trades)
        {
            inputs.positions[{ 1, instrumentId }] += quantity;
        }
        const auto output = CutCalculator(reference).compute(
            { now.seqNo, now.valuationTimeNs, std::make_shared<const RiskInputs>(inputs), false }, {}, 1);
        EXPECT_TRUE(output.failure.empty());
        return output.report.book.tail;
    }

    // A set for the three underlyings in which every correlation is the same.
    static void sendScenarios(FakeCluster& cluster, const double correlation)
    {
        cluster.sequence({ 0, FEED, -1, encoded<sbe::ScenarioSet>([](sbe::ScenarioSet& message) {
                               message.setId(2).seed(1).scenarioCount(100).runIntervalMs(1'000).correlationCount(15);
                               auto& shocks = message.shocksCount(3);
                               for (std::uint32_t id = 1; id <= 3; ++id)
                               {
                                   shocks.next().underlyingId(id).spot(0.02).volatility(0.05);
                               }
                           }) });
        cluster.sequence({ 0, FEED, -1, encoded<sbe::ScenarioCorrelation>([&](sbe::ScenarioCorrelation& message) {
                               message.setId(2).firstIndex(0);
                               auto& values = message.valuesCount(15);
                               for (int i = 0; i < 15; ++i)
                               {
                                   values.next().correlation(correlation);
                               }
                           }) });
    }

    static void setSpot(FakeCluster& cluster, const std::uint32_t underlyingId, const double spot)
    {
        cluster.sequence({ 0, FEED, -1, encoded<sbe::MarketData>([&](sbe::MarketData& message) {
                               message.underlyingId(underlyingId)
                                   .spot(spot)
                                   .volatility(0.2)
                                   .rate(0.0)
                                   .dividendYield(0.0)
                                   .marketId(sbe::MarketData::marketIdNullValue());
                           }) });
    }

    static void setMarketState(FakeCluster& cluster, const std::uint32_t marketId, const sbe::MarketState::Value state,
                               const std::int64_t eventTimeNs,
                               const std::uint32_t underlyingId = sbe::MarketStateChange::underlyingIdNullValue())
    {
        cluster.sequence(
            { 0, FEED, -1, encoded<sbe::MarketStateChange>([&](sbe::MarketStateChange& message) {
                  message.marketId(marketId).state(state).eventTimeNs(eventTimeNs).underlyingId(underlyingId);
              }) });
    }

    // Defines instrument 900, a stock.
    static void listStock(FakeCluster& cluster, const std::uint32_t underlyingId, const std::uint32_t marketId)
    {
        cluster.sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([&](sbe::InstrumentDefinition& message) {
                               message.instrumentId(900)
                                   .underlyingId(underlyingId)
                                   .strike(0.0)
                                   .multiplier(1.0)
                                   .expiryNs(0)
                                   .kind(sbe::InstrumentKind::UNDERLYING)
                                   .marketId(marketId);
                           }) });
    }

    // What a run of these inputs with another position would give the account.
    static AccountRisk recomputed(const Cut& cut, const std::uint32_t accountId, const std::uint32_t instrumentId,
                                  const std::int64_t quantity)
    {
        auto inputs = *cut.inputs;
        inputs.positions[{ accountId, instrumentId }] += quantity;
        const auto output = CutCalculator(reference).compute(
            { cut.seqNo, cut.valuationTimeNs, std::make_shared<const RiskInputs>(inputs), false }, {}, 1);
        EXPECT_TRUE(output.failure.empty());
        const auto found = std::ranges::find(output.accountIds, accountId);
        return output.report.accounts.at(static_cast<std::size_t>(found - output.accountIds.begin()));
    }

    // A cluster of replicas with different backends that has everything but its first cut.
    std::unique_ptr<FakeCluster> readyCluster()
    {
        m_next = 0;
        auto cluster = std::make_unique<FakeCluster>(std::vector<BackendFactory>{ fastCpu, reference, fastCpu });
        feed(*cluster, m_feed.setupCount());
        return cluster;
    }

    SyntheticFeed m_feed{ SMALL, 3, 1'000 };
    std::uint64_t m_next = 0;
};

TEST_F(RiskServerTest, TheLogGivesTheFiguresOfTheLibrary)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    const Cut cut = *cluster->leader().state().pendingCut();
    cluster->settle();

    const auto model = modelOf(*cut.inputs, cut.valuationTimeNs);
    FastCpuBackend backend;
    const auto expected =
        computeRisk(backend, model.portfolio, model.market, ScenarioSet(cut.inputs->scenarios->definition));
    const RiskRun* const run = cluster->replicas[2]->server.state().lastRun();
    ASSERT_NE(run, nullptr);
    EXPECT_EQ(run->cut, cut.seqNo);
    EXPECT_EQ(run->backend, backend.name());
    ASSERT_EQ(run->accounts.size(), 4u);
    EXPECT_EQ(run->accounts.at(m_feed.accountId(2)).tail.valueAtRisk99, expected.accounts[2].tail.valueAtRisk99);
    EXPECT_EQ(run->accounts.at(m_feed.accountId(2)).exposure.theta, expected.accounts[2].exposure.theta);
    EXPECT_EQ(run->book->tail.expectedShortfall975, expected.book.tail.expectedShortfall975);
    EXPECT_GT(run->book->tail.valueAtRisk99, 0.0);

    // What was synthesized is what arrived.
    const auto inputs = syntheticInputs(SMALL, 3);
    EXPECT_EQ(cut.inputs->scenarios->definition.correlation, inputs.scenarios.correlation);
    EXPECT_EQ(cluster->leader().skipped(), 0u);
}

// The leader is lost after every possible number of its messages, before, during and after the run.
TEST_F(RiskServerTest, AFailoverLeavesOneCompletedRunPerCut)
{
    for (std::size_t sequenced = 0; sequenced <= RUN_LENGTH; ++sequenced)
    {
        SCOPED_TRACE(sequenced);
        auto cluster = readyCluster();
        cluster->heartbeat();
        cluster->leader().doWork();
        cluster->replicas[0]->worker.compute();
        cluster->leader().doWork();
        ASSERT_EQ(cluster->inFlight.size(), RUN_LENGTH);
        cluster->sequenceInFlight(sequenced);
        cluster->failOver();
        cluster->settle();
        const auto runs = cluster->completedRuns();
        ASSERT_EQ(runs.size(), 1u);
        EXPECT_EQ(runs.begin()->second, 1);
        cluster->expectEqualStates();
        // The next leader has another backend, so this tells whose run it is.
        const bool isFirstLeaders = sequenced == RUN_LENGTH;
        EXPECT_EQ(cluster->leader().state().lastRun()->backend,
                  isFirstLeaders ? FastCpuBackend().name() : ReferenceBackend().name());
    }
}

TEST_F(RiskServerTest, WhatWasComputedBeforeAFailoverIsNotPublished)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->leader().doWork();
    cluster->replicas[0]->worker.compute();
    // Finished but not polled when the lead goes round and comes back.
    cluster->failOver();
    cluster->failOver();
    cluster->failOver();
    cluster->settle();
    const auto runs = cluster->completedRuns();
    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs.begin()->second, 1);
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, EveryQueryIsAnsweredOnce)
{
    for (std::size_t sequenced = 0; sequenced <= 4; ++sequenced)
    {
        SCOPED_TRACE(sequenced);
        auto cluster = readyCluster();
        query(*cluster, 1, m_feed.accountId(1));
        cluster->heartbeat();
        cluster->settle();
        const RiskRun first = *cluster->leader().state().lastRun();
        query(*cluster, 2, m_feed.accountId(1));
        query(*cluster, 3, 77);
        query(*cluster, 4, m_feed.accountId(3));
        // Another run completes before the replies do, and the leader is lost with some of them on their way.
        feed(*cluster, 10);
        cluster->heartbeat();
        cluster->leader().doWork();
        cluster->sequenceInFlight(sequenced);
        cluster->failOver();
        cluster->settle();
        ASSERT_GT(cluster->leader().state().lastRun()->cut, first.cut);

        std::map<std::uint64_t, int> replies;
        cluster->forEach<sbe::RiskQueryReply>([&](const Sequenced& entry, const sbe::RiskQueryReply& reply) {
            const std::uint64_t id = reply.correlationId();
            ++replies[id];
            EXPECT_EQ(entry.sourceId, FEED);
            EXPECT_EQ(entry.connectionId, 9);
            if (id == 1)
            {
                EXPECT_EQ(reply.status(), sbe::QueryStatus::NO_RESULT);
            }
            else if (id == 3)
            {
                EXPECT_EQ(reply.status(), sbe::QueryStatus::UNKNOWN_ACCOUNT);
            }
            else
            {
                EXPECT_EQ(reply.status(), sbe::QueryStatus::OK);
                EXPECT_GE(reply.cut(), first.cut);
                EXPECT_LT(reply.cut(), entry.seqNo);
            }
        });
        EXPECT_EQ(replies, (std::map<std::uint64_t, int>{ { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 } }));
        EXPECT_TRUE(cluster->leader().state().openQueries().empty());
        cluster->expectEqualStates();
    }
}

TEST_F(RiskServerTest, AQueryIsAnsweredFromTheLiveFigures)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto run = *cluster->leader().state().lastRun();
    const auto account = m_feed.accountId(1);
    fill(*cluster, account, 2, 50);
    fill(*cluster, account, 19, -20);
    setSpot(*cluster, 1, 1.1 * cluster->leader().state().inputs().market.at(1).spot);
    const auto cut = cluster->leader().state().lastInputSeqNo();
    cluster->takeInPrices();
    query(*cluster, 1, account);
    query(*cluster, 2, 0, sbe::Scope::BOOK);
    query(*cluster, 3, 5'000);
    cluster->settle();
    ASSERT_EQ(cluster->completedRuns().size(), 1u) << "no run has these yet";

    auto now = cluster->leader().state().cutForChecks(run.valuationTimeNs);
    now.isForChecks = false;
    const auto expected = CutCalculator(fastCpu).compute(now, {}, 1);
    const auto found = std::ranges::find(expected.accountIds, account) - expected.accountIds.begin();
    const auto replies = queryReplies(*cluster);
    for (const std::uint64_t id : { 1, 2 })
    {
        EXPECT_EQ(replies.at(id).status, sbe::QueryStatus::OK);
        EXPECT_EQ(replies.at(id).cut, cut);
        EXPECT_EQ(replies.at(id).valuationTimeNs, run.valuationTimeNs);
    }
    // Whole millionths against single precision.
    expectNear(replies.at(1).risk, expected.report.accounts.at(static_cast<std::size_t>(found)), 1e-6);
    expectNear(replies.at(2).risk, expected.report.book, 1e-6);
    EXPECT_EQ(replies.at(3).status, sbe::QueryStatus::UNKNOWN_ACCOUNT);
}

// Better old figures, which say how old they are, than none.
TEST_F(RiskServerTest, AQueryGetsTheLastRunIfThereAreNoLiveFigures)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto run = *cluster->leader().state().lastRun();
    cluster->sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([](sbe::InstrumentDefinition& message) {
                            message.instrumentId(90).underlyingId(1).strike(0.0).multiplier(1.0).expiryNs(0).kind(
                                sbe::InstrumentKind::FUTURE);
                        }) });
    const auto account = m_feed.accountId(1);
    fill(*cluster, account, 90, 1); // it has no price
    const auto last = cluster->leader().state().lastInputSeqNo();
    query(*cluster, 1, account);
    query(*cluster, 2, m_feed.accountId(2));
    cluster->settle();
    const auto replies = queryReplies(*cluster);
    EXPECT_EQ(replies.at(1).cut, run.cut);
    EXPECT_EQ(replies.at(1).risk.tail.valueAtRisk99, run.accounts.at(account).tail.valueAtRisk99);
    EXPECT_EQ(replies.at(2).cut, last);
}

TEST_F(RiskServerTest, ANewLeaderHasTheLiveFigures)
{
    auto cluster = readyCluster();
    cluster->catchUp();
    cluster->heartbeat();
    cluster->settle();
    cluster->letFollowersWork();
    const auto account = m_feed.accountId(1);
    fill(*cluster, account, 2, 50);
    setSpot(*cluster, 1, 150.0);
    query(*cluster, 48, account);
    check(*cluster, 49, account, 2, 10);
    cluster->letFollowersWork();
    EXPECT_TRUE(cluster->inFlight.empty()) << "a follower says nothing";
    cluster->settle();
    cluster->takeInPrices();
    const auto before = checked(*cluster, account, 2, 10);

    cluster->failOver();
    check(*cluster, 50, account, 2, 10);
    query(*cluster, 51, account);
    cluster->leader().doWork(); // the worker does nothing
    cluster->sequenceInFlight(2);
    const auto after = checkReplies(*cluster).at(50);
    EXPECT_EQ(after.before, before.before);
    EXPECT_EQ(after.after, before.after);
    EXPECT_EQ(after.cut, before.cut);
    EXPECT_EQ(queryReplies(*cluster).at(51).risk.tail.valueAtRisk99, before.before);
}

TEST_F(RiskServerTest, AFollowerRenewsItsFiguresAndWaitsAfterAFailure)
{
    auto cluster = readyCluster();
    auto& follower = *cluster->replicas[1];
    cluster->heartbeat();
    EXPECT_EQ(follower.server.doWork(), 0) << "it has to catch up first";
    cluster->catchUp();
    const auto works = [&] {
        int work = 0;
        for (int i = 0; i < 5; ++i)
        {
            work += follower.server.doWork();
            follower.worker.compute();
            follower.pricing.finish();
        }
        return work;
    };
    EXPECT_GT(works(), 0);
    EXPECT_EQ(works(), 0);
    for (int i = 0; i < 9; ++i)
    {
        cluster->heartbeat();
        EXPECT_EQ(works(), 0);
    }
    cluster->heartbeat();
    EXPECT_GT(works(), 0) << "options age";
    EXPECT_EQ(works(), 0);

    sendScenarios(*cluster, -0.9); // which cannot be
    EXPECT_GT(works(), 0);
    cluster->heartbeat();
    EXPECT_EQ(works(), 0) << "not over and over";
    sendScenarios(*cluster, 0.1);
    for (int i = 0; i < 10; ++i)
    {
        cluster->heartbeat();
    }
    EXPECT_GT(works(), 0);
    EXPECT_TRUE(cluster->inFlight.empty());
}

// What it accepted before it lost the lead is open again, and must not count twice when it leads once more.
TEST_F(RiskServerTest, ALeaderThatComesBackForgetsWhatItAccepted)
{
    auto cluster = readyCluster();
    cluster->catchUp();
    cluster->heartbeat();
    cluster->settle();
    define(*cluster, 100, {}, {});
    const double limit = checked(*cluster, 100, 2, 1'000).after;
    define(*cluster, 100, {}, { 1.5 * limit, {} });
    cluster->letFollowersWork();
    check(*cluster, 50, 100, 2, 1'000, 501);
    cluster->leader().doWork();
    ASSERT_EQ(cluster->inFlight.size(), 1u);
    for (std::size_t i = 0; i < cluster->replicas.size(); ++i)
    {
        cluster->failOver();
    }
    cluster->settle();
    EXPECT_EQ(checkReplies(*cluster).at(50).decision, sbe::CheckDecision::ACCEPTED);
    EXPECT_EQ(checked(*cluster, 100, 2, 1'000).decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT);
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, ALeaderThatComesBackSendsWhatWasLost)
{
    auto cluster = readyCluster();
    query(*cluster, 1, 1);
    cluster->heartbeat();
    cluster->leader().doWork();
    cluster->replicas[0]->worker.compute();
    cluster->leader().doWork();
    ASSERT_EQ(cluster->inFlight.size(), RUN_LENGTH + 1);
    // All of it is lost, and nobody else gets to do anything before the lead is back.
    for (std::size_t i = 0; i < cluster->replicas.size(); ++i)
    {
        cluster->failOver();
    }
    cluster->settle();
    EXPECT_TRUE(cluster->leader().state().openQueries().empty());
    EXPECT_EQ(cluster->completedRuns().size(), 1u);
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, OffersAgainWhatWasDeclined)
{
    auto cluster = readyCluster();
    cluster->window = 2;
    query(*cluster, 1, 1);
    cluster->heartbeat();
    cluster->settle();
    EXPECT_EQ(cluster->completedRuns().size(), 1u);
    EXPECT_TRUE(cluster->leader().state().openQueries().empty());
}

TEST_F(RiskServerTest, SkipsCutsThatPassWhileOneIsComputed)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->leader().doWork();
    cluster->replicas[0]->worker.compute();
    for (int i = 0; i < 3; ++i)
    {
        feed(*cluster, 1);
        cluster->heartbeat();
        cluster->leader().doWork();
    }
    cluster->settle();
    EXPECT_EQ(cluster->completedRuns().size(), 2u) << "the first and the newest";
    EXPECT_EQ(cluster->leader().state().pendingCut(), nullptr);
}

TEST_F(RiskServerTest, ScenariosThatCannotBeComputedFailOnce)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto lastCut = cluster->leader().state().lastRun()->cut;
    // Each correlation is possible, but not all of them together.
    cluster->sequence({ 0, FEED, -1, encoded<sbe::ScenarioSet>([](sbe::ScenarioSet& message) {
                            message.setId(2).seed(1).scenarioCount(100).runIntervalMs(1'000).correlationCount(15);
                            auto& shocks = message.shocksCount(3);
                            for (std::uint32_t id = 1; id <= 3; ++id)
                            {
                                shocks.next().underlyingId(id).spot(0.02).volatility(0.05);
                            }
                        }) });
    cluster->sequence({ 0, FEED, -1, encoded<sbe::ScenarioCorrelation>([](sbe::ScenarioCorrelation& message) {
                            message.setId(2).firstIndex(0);
                            auto& values = message.valuesCount(15);
                            for (int i = 0; i < 15; ++i)
                            {
                                values.next().correlation(-0.9);
                            }
                        }) });
    cluster->heartbeat();
    cluster->settle();
    int failed = 0;
    cluster->forEach<sbe::RiskRunCompleted>(
        [&](const auto&, const auto& message) { failed += message.status() == sbe::RunStatus::FAILED ? 1 : 0; });
    EXPECT_EQ(failed, 1);
    EXPECT_EQ(cluster->leader().state().pendingCut(), nullptr);
    EXPECT_EQ(cluster->leader().state().lastRun()->cut, lastCut);
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, ASnapshotAndTheRestOfTheLogGiveTheSameState)
{
    auto cluster = readyCluster();
    const auto play = [&](const int rounds) {
        for (int i = 0; i < rounds; ++i)
        {
            feed(*cluster, 7);
            query(*cluster, i, m_feed.accountId(i % 4));
            check(*cluster, i, m_feed.accountId(i % 4), 5, 3, static_cast<std::uint64_t>(cluster->log.size()));
            cluster->heartbeat();
            cluster->settle();
        }
    };
    play(3);
    // A small record length, so that there are many.
    std::vector<std::vector<std::uint8_t>> records;
    std::vector<std::uint8_t> buffer(100);
    while (const auto length =
               cluster->replicas[1]->server.onSnapshot(buffer, static_cast<std::int32_t>(records.size())))
    {
        records.emplace_back(buffer.begin(), buffer.begin() + length);
    }
    const std::size_t cutAt = cluster->log.size();
    play(3);

    ManualWorker worker(fastCpu);
    ManualExecutor pricing;
    FakeCluster::Replica& publisher = *cluster->replicas[0];
    RiskServer restored(SERVER, worker, pricing, publisher);
    RiskServer replayed(SERVER, worker, pricing, publisher);
    // A restore that starts over begins at record 0 again.
    restored.onRestore(records[0], 0);
    for (std::size_t i = 0; i < records.size(); ++i)
    {
        restored.onRestore(records[i], static_cast<std::int32_t>(i));
    }
    for (std::size_t i = 0; i < cluster->log.size(); ++i)
    {
        if (i >= cutAt)
        {
            FakeCluster::deliver(cluster->log[i], restored);
        }
        FakeCluster::deliver(cluster->log[i], replayed);
    }
    const auto expected = cluster->leader().state().serialize();
    EXPECT_TRUE(restored.state().serialize() == expected);
    EXPECT_TRUE(replayed.state().serialize() == expected);
}

TEST_F(RiskServerTest, SkipsMalformedMessages)
{
    auto cluster = readyCluster();
    const auto before = cluster->leader().state().serialize();
    std::uint64_t sent = 0;
    // Every message of the setup's kinds, cut short at every length.
    for (const std::uint64_t index :
         { std::uint64_t{ 0 }, std::uint64_t{ 20 }, std::uint64_t{ 21 }, std::uint64_t{ 22 }, m_feed.setupCount() - 1 })
    {
        const auto whole = m_feed.message(index, START);
        for (std::size_t length = 1; length < whole.size(); ++length)
        {
            cluster->sequence({ 0, FEED, -1, { whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(length) } });
            ++sent;
        }
    }
    EXPECT_EQ(cluster->leader().skipped(), sent);
    EXPECT_TRUE(cluster->leader().state().serialize() == before);
}

TEST_F(RiskServerTest, SkipsRunsOfOthers)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto run = cluster->leader().state().lastRun()->cut;
    for (const auto& entry : std::vector(cluster->log))
    {
        if (entry.sourceId == SERVER)
        {
            cluster->sequence({ 0, FEED, -1, entry.bytes });
        }
    }
    EXPECT_EQ(cluster->leader().skipped(), RUN_LENGTH);
    EXPECT_EQ(cluster->leader().state().lastRun()->cut, run);
}

class BrokenBackend final : public Backend
{
  public:
    [[nodiscard]] std::string_view name() const noexcept override
    {
        return "broken";
    }

    [[nodiscard]] PnlMatrix computePnl(const Portfolio&, const Market&, const ScenarioSet&) override
    {
        throw std::runtime_error("lost the device");
    }
};

TEST_F(RiskServerTest, TheCpuTakesOverFromABackendThatFails)
{
    const std::vector<BackendFactory> factories{
        [] { return std::make_unique<BrokenBackend>(); },
        []() -> std::unique_ptr<Backend> { throw std::runtime_error("no device"); },
    };
    for (const auto& factory : factories)
    {
        m_next = 0;
        FakeCluster cluster({ factory });
        feed(cluster, m_feed.setupCount());
        cluster.heartbeat();
        cluster.settle();
        ASSERT_NE(cluster.leader().state().lastRun(), nullptr);
        EXPECT_EQ(cluster.leader().state().lastRun()->backend, FastCpuBackend().name());
    }
}

TEST_F(RiskServerTest, WhateverStopsAComputationFailsTheRunOnly)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    const Cut cut = *cluster->leader().state().pendingCut();
    auto inputs = *cut.inputs;
    inputs.instruments.clear(); // so that a lookup throws out_of_range
    CutCalculator calculator(fastCpu);
    const auto failed = calculator.compute(
        { cut.seqNo, cut.valuationTimeNs, std::make_shared<const RiskInputs>(inputs), false }, {}, 1);
    EXPECT_FALSE(failed.failure.empty());
    EXPECT_EQ(failed.cut, cut.seqNo);
    EXPECT_TRUE(calculator.compute(cut, {}, 1).failure.empty());
}

TEST_F(RiskServerTest, ThreadedWorkerComputesWhileInputsArrive)
{
    m_next = 0;
    FakeCluster cluster({ fastCpu });
    feed(cluster, m_feed.setupCount());
    auto worker = std::make_unique<ThreadedWorker>(fastCpu);
    std::map<std::int64_t, Cut> cuts;
    std::vector<RunOutput> outputs;
    const auto collect = [&] {
        if (auto output = worker->poll())
        {
            outputs.push_back(std::move(*output));
        }
    };
    for (int i = 0; i < 200; ++i)
    {
        cluster.heartbeat();
        const Cut cut = *cluster.leader().state().pendingCut();
        cuts.emplace(cut.seqNo, cut);
        worker->submit(cut, {}, 1);
        feed(cluster, 10); // changes the inputs while the worker reads the cut's
        collect();
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while ((outputs.empty() || outputs.back().cut != cuts.rbegin()->first) &&
           std::chrono::steady_clock::now() < deadline)
    {
        collect();
        std::this_thread::yield();
    }
    ASSERT_FALSE(outputs.empty());
    EXPECT_EQ(outputs.back().cut, cuts.rbegin()->first);
    CutCalculator calculator(fastCpu);
    for (const auto& output : outputs)
    {
        const auto expected = calculator.compute(cuts.at(output.cut), {}, 1);
        EXPECT_EQ(output.report.book.tail.valueAtRisk99, expected.report.book.tail.valueAtRisk99);
        EXPECT_EQ(output.report.book.exposure.value, expected.report.book.exposure.value);
    }
    worker->submit(cuts.begin()->second, {}, 2);
    worker.reset(); // busy, or about to be
}

TEST_F(RiskServerTest, ThreadedWorkerComputesTheNewestCut)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    Cut cut = *cluster->leader().state().pendingCut();
    ThreadedWorker worker(fastCpu);
    constexpr std::int64_t LAST = 50;
    for (cut.seqNo = 1; cut.seqNo < LAST; ++cut.seqNo)
    {
        worker.submit(cut, {}, 1);
    }
    worker.submit(cut, {}, 1);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    std::int64_t newest = 0;
    while (newest < LAST && std::chrono::steady_clock::now() < deadline)
    {
        if (const auto output = worker.poll())
        {
            EXPECT_GT(output->cut, newest);
            newest = output->cut;
        }
        std::this_thread::yield();
    }
    EXPECT_EQ(newest, LAST);
}

// Instruments 1 to 3 are the underlyings, the rest options.
TEST_F(RiskServerTest, ATradeCheckGivesTheRiskOfTheTradeMade)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    const Cut cut = *cluster->leader().state().pendingCut();
    cluster->settle();
    const auto account = m_feed.accountId(1);
    std::uint64_t id = 0;
    for (const auto& [instrument, quantity] :
         { std::pair{ 2u, std::int64_t{ 5'000 } }, std::pair{ 2u, std::int64_t{ -5'000 } },
           std::pair{ 12u, std::int64_t{ 50 } } })
    {
        SCOPED_TRACE(instrument);
        check(*cluster, ++id, account, instrument, quantity);
        cluster->settle();
        const auto reply = checkReplies(*cluster).at(id);
        const auto expected = recomputed(cut, account, instrument, quantity);
        EXPECT_EQ(reply.status, sbe::CheckStatus::OK);
        EXPECT_EQ(reply.cut, cut.seqNo);
        // The run adds up in double precision, the book for checks in whole millionths.
        const double inRun = cluster->leader().state().lastRun()->accounts.at(account).tail.valueAtRisk99;
        EXPECT_NEAR(reply.before, inRun, 1e-6 * inRun);
        // The design's tolerance between backends.
        EXPECT_NEAR(reply.after, expected.tail.valueAtRisk99, 1e-4 * std::abs(expected.tail.valueAtRisk99));
        EXPECT_NEAR(reply.shortfallAfter, expected.tail.expectedShortfall975,
                    1e-4 * std::abs(expected.tail.expectedShortfall975));
    }
    EXPECT_EQ(cluster->completedRuns().size(), 1u);
    EXPECT_TRUE(cluster->leader().state().openChecks().empty());
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, ATradeCheckCountsTheFillsSinceTheCut)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    const Cut cut = *cluster->leader().state().pendingCut();
    cluster->settle();
    const auto account = m_feed.accountId(1);
    std::int64_t filled = 0;
    // More than once, because what was added for one check must not be added again for the next.
    for (std::uint64_t id = 1; id <= 3; ++id)
    {
        fill(*cluster, account, 2, 1'000);
        filled += 1'000;
        check(*cluster, id, account, 2, 500);
        cluster->settle();
        const auto reply = checkReplies(*cluster).at(id);
        const double before = recomputed(cut, account, 2, filled).tail.valueAtRisk99;
        const double after = recomputed(cut, account, 2, filled + 500).tail.valueAtRisk99;
        EXPECT_EQ(reply.cut, cluster->leader().state().lastInputSeqNo());
        EXPECT_NEAR(reply.before, before, 1e-4 * std::abs(before));
        EXPECT_NEAR(reply.after, after, 1e-4 * std::abs(after));
    }
}

TEST_F(RiskServerTest, EveryTradeCheckIsAnsweredOnceWhateverTheFailover)
{
    for (std::size_t sequenced = 0; sequenced <= 3; ++sequenced)
    {
        SCOPED_TRACE(sequenced);
        auto cluster = readyCluster();
        cluster->heartbeat();
        cluster->settle();
        for (std::uint64_t id = 1; id <= 3; ++id)
        {
            check(*cluster, id, m_feed.accountId(static_cast<std::uint32_t>(id)), 5, 10);
        }
        for (int i = 0; i < 3; ++i)
        {
            cluster->leader().doWork();
        }
        ASSERT_EQ(cluster->inFlight.size(), 3u);
        cluster->sequenceInFlight(sequenced);
        // The next leader has computed nothing, and no cut waits for a run: it has to compute one for the checks.
        cluster->failOver();
        ASSERT_EQ(cluster->leader().state().pendingCut(), nullptr);
        cluster->settle();
        const auto replies = checkReplies(*cluster);
        EXPECT_EQ(replies.size(), 3u);
        for (const auto& [id, reply] : replies)
        {
            EXPECT_EQ(reply.status, sbe::CheckStatus::OK);
        }
        EXPECT_EQ(cluster->completedRuns().size(), 1u) << "what is computed for checks is not published";
        EXPECT_TRUE(cluster->leader().state().openChecks().empty());
        cluster->expectEqualStates();
    }
}

TEST_F(RiskServerTest, ATradeCheckMayBeOfWhatTheLastRunDidNotHave)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    cluster->sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([](sbe::InstrumentDefinition& message) {
                            message.instrumentId(90).underlyingId(1).strike(0.0).multiplier(2.0).expiryNs(0).kind(
                                sbe::InstrumentKind::UNDERLYING);
                        }) });
    check(*cluster, 1, 5'000, 90, 10); // an account nobody has heard of
    check(*cluster, 2, 5'000, 1, 20);  // the same money in the underlying itself
    cluster->settle();
    const auto replies = checkReplies(*cluster);
    ASSERT_EQ(replies.size(), 2u);
    EXPECT_EQ(replies.at(1).status, sbe::CheckStatus::OK);
    EXPECT_EQ(replies.at(1).before, 0.0);
    EXPECT_GT(replies.at(1).after, 0.0);
    EXPECT_DOUBLE_EQ(replies.at(1).after, replies.at(2).after);
    EXPECT_DOUBLE_EQ(replies.at(1).delta, replies.at(2).delta);
    EXPECT_EQ(cluster->completedRuns().size(), 1u);

    // Redefined with another multiplier: a held position must not keep its old size.
    fill(*cluster, 5'000, 90, 10);
    cluster->sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([](sbe::InstrumentDefinition& message) {
                            message.instrumentId(90).underlyingId(1).strike(0.0).multiplier(4.0).expiryNs(0).kind(
                                sbe::InstrumentKind::UNDERLYING);
                        }) });
    check(*cluster, 3, 5'000, 90, 0);
    cluster->settle();
    // The held position is priced by the backend in single precision, the trade in double: the design's tolerance.
    const double expected = 2 * replies.at(1).after;
    EXPECT_NEAR(checkReplies(*cluster).at(3).before, expected, 1e-4 * expected);
}

TEST_F(RiskServerTest, AFutureIsCheckedAtItsOwnPrice)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto define = [&](const std::uint32_t id, const sbe::InstrumentKind::Value kind) {
        cluster->sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([&](sbe::InstrumentDefinition& message) {
                                message.instrumentId(id)
                                    .underlyingId(1)
                                    .strike(0.0)
                                    .multiplier(2.0)
                                    .expiryNs(std::numeric_limits<std::int64_t>::max())
                                    .kind(kind);
                            }) });
    };
    const auto priceAt = [&](const double price) {
        cluster->sequence({ 0, FEED, -1, encoded<sbe::FuturePrice>([&](sbe::FuturePrice& message) {
                                message.instrumentId(90).price(price);
                            }) });
    };
    define(90, sbe::InstrumentKind::FUTURE);
    define(91, sbe::InstrumentKind::UNDERLYING);
    check(*cluster, 1, 5'000, 90, 10);
    cluster->settle();
    EXPECT_EQ(checkReplies(*cluster).at(1).status, sbe::CheckStatus::NO_PRICE);

    // At twice the spot, one future moves as much as two stocks.
    priceAt(2.0 * cluster->leader().state().inputs().market.at(1).spot);
    check(*cluster, 2, 5'000, 90, 10);
    check(*cluster, 3, 5'000, 91, 20);
    cluster->settle();
    auto replies = checkReplies(*cluster);
    ASSERT_EQ(replies.at(2).status, sbe::CheckStatus::OK);
    EXPECT_GT(replies.at(2).after, 0.0);
    EXPECT_DOUBLE_EQ(replies.at(2).after, replies.at(3).after);
    EXPECT_DOUBLE_EQ(replies.at(2).delta, replies.at(3).delta);

    // Held, it is in the runs.
    fill(*cluster, 5'000, 90, 10);
    cluster->heartbeat();
    cluster->settle();
    const auto* const run = cluster->leader().state().lastRun();
    ASSERT_NE(run, nullptr);
    ASSERT_TRUE(run->accounts.contains(5'000));
    const auto& risk = run->accounts.at(5'000);
    EXPECT_NEAR(risk.tail.valueAtRisk99, replies.at(2).after, 1e-4 * replies.at(2).after);
    EXPECT_EQ(risk.exposure.value, 0.0);
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, ATradeCheckNeedsNoPositions)
{
    m_next = 0;
    FakeCluster cluster({ fastCpu, reference });
    feed(cluster, m_feed.setupCount() - 24); // everything but the 24 positions
    check(cluster, 1, 1, 2, 100);
    cluster.settle();
    EXPECT_TRUE(checkReplies(cluster).empty()) << "without the time there are no expiries";
    cluster.heartbeat();
    ASSERT_EQ(cluster.leader().state().pendingCut(), nullptr);
    cluster.settle();
    const auto reply = checkReplies(cluster).at(1);
    EXPECT_EQ(reply.status, sbe::CheckStatus::OK);
    EXPECT_EQ(reply.before, 0.0);
    EXPECT_GT(reply.after, 0.0);
    EXPECT_TRUE(cluster.completedRuns().empty());
}

TEST_F(RiskServerTest, ATradeCheckSaysWhyThereIsNoResult)
{
    m_next = 0;
    FakeCluster cluster({ fastCpu });
    cluster.heartbeat();
    feed(cluster, 1);
    check(cluster, 1, 1, 1, 1); // no scenarios yet
    cluster.settle();
    feed(cluster, m_feed.setupCount() - 1);
    cluster.heartbeat();
    cluster.sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([](sbe::InstrumentDefinition& message) {
                           message.instrumentId(91).underlyingId(77).strike(0.0).multiplier(1.0).expiryNs(0).kind(
                               sbe::InstrumentKind::UNDERLYING);
                       }) });
    check(cluster, 2, 1, 1'000, 1);
    check(cluster, 3, 1, 91, 1);
    cluster.settle();
    const auto replies = checkReplies(cluster);
    ASSERT_EQ(replies.size(), 3u);
    EXPECT_EQ(replies.at(1).status, sbe::CheckStatus::NO_RESULT);
    EXPECT_EQ(replies.at(2).status, sbe::CheckStatus::UNKNOWN_INSTRUMENT);
    EXPECT_EQ(replies.at(3).status, sbe::CheckStatus::NO_SHOCK);
}

TEST_F(RiskServerTest, ATradeCheckDoesNotWaitForInputsThatCannotBeComputed)
{
    auto cluster = readyCluster();
    sendScenarios(*cluster, -0.9); // not positive definite
    cluster->heartbeat();
    check(*cluster, 1, 1, 1, 1);
    check(*cluster, 2, 1, 1, 1);
    cluster->settle();
    EXPECT_EQ(checkReplies(*cluster).at(1).status, sbe::CheckStatus::NO_RESULT);
    EXPECT_EQ(checkReplies(*cluster).at(2).status, sbe::CheckStatus::NO_RESULT);
    sendScenarios(*cluster, 0.1);
    check(*cluster, 3, 1, 1, 1); // before the next cut
    cluster->settle();
    EXPECT_EQ(checkReplies(*cluster).at(3).status, sbe::CheckStatus::OK);
}

TEST_F(RiskServerTest, TradeChecksFollowTheMarketWithoutPositions)
{
    m_next = 0;
    FakeCluster cluster({ fastCpu });
    feed(cluster, m_feed.setupCount() - 24); // everything but the 24 positions
    setSpot(cluster, 2, 100.0);
    cluster.heartbeat();
    check(cluster, 1, 1, 2, 100);
    cluster.settle();
    setSpot(cluster, 2, 200.0);
    check(cluster, 2, 1, 2, 100); // at once, without another heartbeat or computation
    cluster.leader().doWork();
    cluster.sequenceInFlight(1);
    const auto replies = checkReplies(cluster);
    ASSERT_EQ(replies.size(), 2u);
    EXPECT_GT(replies.at(2).cut, replies.at(1).cut);
    EXPECT_EQ(replies.at(2).delta, 2 * replies.at(1).delta);
    // What 100 pieces round, each to a millionth.
    EXPECT_NEAR(replies.at(2).after, 2 * replies.at(1).after, 2e-4);
}

TEST_F(RiskServerTest, ATradeCheckIsAnsweredThoughTheMarketNeverRests)
{
    m_next = 0;
    FakeCluster cluster({ fastCpu });
    feed(cluster, m_feed.setupCount() - 24);
    cluster.heartbeat();
    check(cluster, 1, 1, 2, 100);
    cluster.settle();
    check(cluster, 2, 1, 2, 100);
    // An interval passes and a price moves during every computation.
    for (int i = 0; i < 5; ++i)
    {
        setSpot(cluster, 2, 100.0 + i);
        cluster.heartbeat();
        cluster.leader().doWork();
        cluster.replicas[0]->worker.compute();
    }
    cluster.settle();
    const auto replies = checkReplies(cluster);
    ASSERT_EQ(replies.size(), 2u);
    EXPECT_LT(replies.at(2).cut, cluster.leader().state().lastInputSeqNo());
}

TEST_F(RiskServerTest, TradeChecksHaveNoResultOnceTheInputsCannotBeComputed)
{
    for (const bool isFailover : { false, true })
    {
        SCOPED_TRACE(isFailover);
        auto cluster = readyCluster();
        cluster->heartbeat();
        cluster->settle();
        check(*cluster, 1, 1, 1, 1);
        cluster->settle();
        sendScenarios(*cluster, -0.9);
        cluster->heartbeat();
        cluster->settle(); // the run fails
        if (isFailover)
        {
            cluster->failOver();
        }
        check(*cluster, 2, 1, 1, 1);
        cluster->settle();
        EXPECT_EQ(checkReplies(*cluster).at(1).status, sbe::CheckStatus::OK);
        EXPECT_EQ(checkReplies(*cluster).at(2).status, sbe::CheckStatus::NO_RESULT);
    }
}

TEST_F(RiskServerTest, ATradeCheckOfAnExpiredOptionIsOfItsIntrinsicValue)
{
    auto cluster = readyCluster();
    setSpot(*cluster, 1, 100.0);
    cluster->sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([](sbe::InstrumentDefinition& message) {
                            message.instrumentId(92).underlyingId(1).strike(1.0).multiplier(1.0).expiryNs(1).kind(
                                sbe::InstrumentKind::CALL);
                        }) });
    cluster->heartbeat();
    cluster->settle();
    check(*cluster, 1, 5'000, 92, 10);
    check(*cluster, 2, 5'000, 1, 10);
    cluster->settle();
    const auto replies = checkReplies(*cluster);
    EXPECT_EQ(replies.at(1).status, sbe::CheckStatus::OK);
    EXPECT_GT(replies.at(1).after, 0.0);
    // Far in the money it moves as the underlying does. Trades are priced in single precision, which rounds each of the
    // 10 prices of about 100 by up to 6e-8 of it.
    EXPECT_NEAR(replies.at(1).after, replies.at(2).after, 6e-8 * 10 * 100.0);
}

// Accounts from 100 have only what a test gives them.
TEST_F(RiskServerTest, ALimitDecidesATradeCheck)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    define(*cluster, 100, {}, {});
    const auto free = checked(*cluster, 100, 2, 1'000);
    EXPECT_EQ(free.decision, sbe::CheckDecision::ACCEPTED);
    EXPECT_TRUE(std::isnan(free.limit));

    define(*cluster, 100, {}, { free.after, {} });
    EXPECT_EQ(checked(*cluster, 100, 2, 1'000).decision, sbe::CheckDecision::ACCEPTED);
    const auto over = checked(*cluster, 100, 2, 1'001);
    EXPECT_EQ(over.status, sbe::CheckStatus::OK);
    EXPECT_EQ(over.decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT);
    EXPECT_EQ(over.decider, (RiskSubject{ false, 100 }));
    EXPECT_EQ(over.risk, over.after);
    EXPECT_EQ(over.limit, free.after);

    define(*cluster, 100, {}, { {}, free.shortfallAfter });
    EXPECT_EQ(checked(*cluster, 100, 2, 1'001).decision, sbe::CheckDecision::EXPECTED_SHORTFALL_LIMIT);

    // Over its limit, whatever the check said, it may only trade back.
    fill(*cluster, 100, 2, 2'000);
    EXPECT_EQ(checked(*cluster, 100, 2, 1).decision, sbe::CheckDecision::EXPECTED_SHORTFALL_LIMIT);
    EXPECT_EQ(checked(*cluster, 100, 2, -500).decision, sbe::CheckDecision::ACCEPTED);
    EXPECT_EQ(cluster->completedRuns().size(), 1u);
    EXPECT_EQ(cluster->leader().skipped(), 0u);
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, ALimitAboveCountsEverythingBelow)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, {});
    define(*cluster, 101, 100, {});
    define(*cluster, 102, 101, {});
    define(*cluster, 103, 100, {});
    fill(*cluster, 102, 2, 1'000);
    fill(*cluster, 103, 12, 40);
    cluster->heartbeat();
    cluster->settle();
    define(*cluster, 100, {}, { 0.0, {} });
    const std::vector<std::uint32_t> group{ 100, 101, 102, 103 };
    const auto expectGroup = [&](const std::uint32_t account, const std::uint32_t instrument,
                                 const std::int64_t quantity) {
        const double expected = valueAtRiskOf(cluster->leader().state(), group, instrument, quantity);
        const auto reply = checked(*cluster, account, instrument, quantity);
        EXPECT_EQ(reply.decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT);
        EXPECT_EQ(reply.decider, (RiskSubject{ false, 100 }));
        EXPECT_NEAR(reply.risk, expected, 1e-4 * expected);
    };
    expectGroup(102, 2, 500);
    // Fills since the cut: of another account, of one that had none, and of one outside, which does not count.
    fill(*cluster, 103, 2, 700);
    expectGroup(102, 2, 500);
    fill(*cluster, 101, 14, 30);
    fill(*cluster, 1'001, 2, 100'000);
    expectGroup(103, 2, 500);
    expectGroup(100, 2, 10);

    // A hedge of what others hold lowers the risk of all together, though not that of its own account, which has
    // nothing.
    const auto hedge = checked(*cluster, 100, 2, -1'000);
    EXPECT_EQ(hedge.decision, sbe::CheckDecision::ACCEPTED);
    EXPECT_GT(hedge.after, hedge.before);

    // 103 leaves, and with it what it holds.
    define(*cluster, 103, {}, {});
    EXPECT_EQ(checked(*cluster, 103, 2, 500).decision, sbe::CheckDecision::ACCEPTED);
    const double without = valueAtRiskOf(cluster->leader().state(), { 100, 101, 102 }, 2, 500);
    EXPECT_NEAR(checked(*cluster, 102, 2, 500).risk, without, 1e-4 * without);
    EXPECT_EQ(cluster->completedRuns().size(), 1u);
}

TEST_F(RiskServerTest, TheBookHasALimitToo)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, {});
    cluster->heartbeat();
    cluster->settle();
    define(*cluster, 0, {}, { 0.0, {} }, sbe::Scope::BOOK);
    const std::vector<std::uint32_t> all{ 100, 200, 1'001, 1'002, 1'003, 1'004 };
    // One of the two directions adds to the risk of the book.
    const auto bought = checked(*cluster, 100, 2, 100'000);
    const auto sold = checked(*cluster, 100, 2, -100'000);
    const std::int64_t quantity = bought.decision == sbe::CheckDecision::ACCEPTED ? -100'000 : 100'000;
    EXPECT_EQ((quantity > 0 ? bought : sold).decider, (RiskSubject{ true, 0 }));
    // An account that is not defined counts in the book as well.
    fill(*cluster, 200, 2, quantity);
    const double expected = valueAtRiskOf(cluster->leader().state(), all, 2, quantity);
    const auto reply = checked(*cluster, 100, 2, quantity);
    EXPECT_EQ(reply.decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT);
    EXPECT_NEAR(reply.risk, expected, 1e-4 * expected);
}

TEST_F(RiskServerTest, ALimitAboveSurvivesInstrumentsThatChange)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, { 0.0, {} });
    define(*cluster, 101, 100, {});
    define(*cluster, 102, 100, {});
    const auto list = [&](const double multiplier) {
        cluster->sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([&](sbe::InstrumentDefinition& message) {
                                message.instrumentId(90)
                                    .underlyingId(1)
                                    .strike(0.0)
                                    .multiplier(multiplier)
                                    .expiryNs(0)
                                    .kind(sbe::InstrumentKind::UNDERLYING);
                            }) });
    };
    list(2.0);
    fill(*cluster, 102, 90, 10);
    cluster->heartbeat();
    cluster->settle();
    const auto before = checked(*cluster, 101, 1, 1);
    // The group's figures are of the old size until a new cut has the new one.
    list(400.0);
    const auto after = checked(*cluster, 101, 1, 1);
    EXPECT_GT(after.cut, before.cut);
    EXPECT_GT(after.risk, 100 * before.risk);
}

TEST_F(RiskServerTest, AnAccountThatIsNotDefinedMayNotTrade)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto reply = checked(*cluster, 5'000, 2, 10);
    EXPECT_EQ(reply.status, sbe::CheckStatus::OK);
    EXPECT_GT(reply.after, 0.0);
    EXPECT_EQ(reply.decision, sbe::CheckDecision::UNKNOWN_ACCOUNT);
    EXPECT_EQ(checked(*cluster, 5'000, 1'000, 10).decision, sbe::CheckDecision::UNKNOWN_ACCOUNT);
    EXPECT_EQ(checked(*cluster, 1'001, 1'000, 10).decision, sbe::CheckDecision::NO_FIGURES);
}

TEST_F(RiskServerTest, ABlockNeedsNoFigures)
{
    FakeCluster cluster({ fastCpu, reference });
    setStatus(cluster, { true, 0 }, sbe::AccountStatus::BLOCKED);
    const auto reply = checked(cluster, 1, 1, 1); // nothing is defined, nor is there a time
    EXPECT_EQ(reply.status, sbe::CheckStatus::NO_RESULT);
    EXPECT_EQ(reply.decision, sbe::CheckDecision::ACCOUNT_BLOCKED);
    EXPECT_EQ(reply.decider, (RiskSubject{ true, 0 }));
    cluster.expectEqualStates();
}

TEST_F(RiskServerTest, AStatusHoldsUntilTheNext)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, {});
    define(*cluster, 101, 100, {});
    fill(*cluster, 101, 2, 50);
    cluster->heartbeat();
    cluster->settle();
    setStatus(*cluster, { false, 100 }, sbe::AccountStatus::CLOSING_ONLY);
    EXPECT_EQ(checked(*cluster, 101, 2, -50).decision, sbe::CheckDecision::ACCEPTED);
    EXPECT_EQ(checked(*cluster, 101, 2, -51).decision, sbe::CheckDecision::ACCOUNT_CLOSING_ONLY);
    fill(*cluster, 101, 2, -50);
    EXPECT_EQ(checked(*cluster, 101, 2, -50).decision, sbe::CheckDecision::ACCOUNT_CLOSING_ONLY) << "closed by now";

    setStatus(*cluster, { false, 100 }, sbe::AccountStatus::BLOCKED);
    define(*cluster, 100, {}, { 1e12, {} });
    EXPECT_EQ(checked(*cluster, 101, 2, 1).decider, (RiskSubject{ false, 100 }));
    // Whoever leads next knows of it.
    cluster->failOver();
    EXPECT_EQ(checked(*cluster, 101, 2, 1).decision, sbe::CheckDecision::ACCOUNT_BLOCKED);
    setStatus(*cluster, { false, 100 }, sbe::AccountStatus::ACTIVE);
    EXPECT_EQ(checked(*cluster, 101, 2, 1).decision, sbe::CheckDecision::ACCEPTED);
    cluster->expectEqualStates();
}

// The log may have replies from before they had a decision. They answer their checks all the same.
TEST_F(RiskServerTest, ReadsRepliesOfTheVersionBefore)
{
    constexpr std::size_t OLD_LENGTH = 121;
    auto cluster = readyCluster();
    check(*cluster, 1, 1'001, 2, 10);
    const auto checkSeqNo = cluster->leader().state().openChecks().begin()->first;
    const auto reply = [&](const std::uint16_t version, const std::size_t blockLength) {
        auto bytes = encoded<sbe::TradeCheckReply>(
            [&](sbe::TradeCheckReply& message) { message.checkSeqNo(checkSeqNo).status(sbe::CheckStatus::OK); });
        sbe::MessageHeader(bytes.data(), bytes.size())
            .version(version)
            .blockLength(static_cast<std::uint16_t>(blockLength));
        bytes.resize(sbe::MessageHeader::encodedLength() + blockLength);
        return bytes;
    };
    cluster->sequence({ 0, FEED, 9, reply(2, OLD_LENGTH - 1) });
    cluster->sequence({ 0, FEED, 9, reply(3, OLD_LENGTH) });
    EXPECT_EQ(cluster->leader().skipped(), 2u) << "too short for their versions";
    EXPECT_EQ(cluster->leader().state().openChecks().size(), 1u);

    const auto old = reply(2, OLD_LENGTH);
    EXPECT_EQ(Decoder(old).decode<sbe::TradeCheckReply>().decision(), sbe::CheckDecision::NULL_VALUE);
    cluster->sequence({ 0, FEED, 9, old });
    EXPECT_EQ(cluster->leader().skipped(), 2u);
    EXPECT_TRUE(cluster->leader().state().openChecks().empty());
}

// The feed's stocks are on market 1, its options and futures on market 2.
TEST_F(RiskServerTest, AReplySaysWhatIsKnownOfTheMarket)
{
    constexpr auto NEVER = sbe::TradeCheckReply::marketHeardNsNullValue();
    auto cluster = readyCluster();
    cluster->heartbeat();
    define(*cluster, 700, {}, {});
    auto reply = checked(*cluster, 700, 1, 10);
    EXPECT_EQ(reply.market, sbe::MarketState::OPEN);
    EXPECT_EQ(reply.marketSinceNs, START);
    EXPECT_EQ(reply.marketHeardNs, START);

    cluster->heartbeat();
    setMarketState(*cluster, 1, sbe::MarketState::HALTED, 77, 1);
    reply = checked(*cluster, 700, 1, 10);
    EXPECT_EQ(reply.market, sbe::MarketState::HALTED);
    EXPECT_EQ(reply.marketSinceNs, 77);
    EXPECT_EQ(reply.marketHeardNs, START + 2 * SECOND);
    EXPECT_EQ(reply.decision, sbe::CheckDecision::ACCEPTED) << "that is for the client system to decide";
    EXPECT_EQ(checked(*cluster, 700, 2, 10).market, sbe::MarketState::OPEN);

    setMarketState(*cluster, 1, sbe::MarketState::DISCONNECTED, 88);
    EXPECT_EQ(checked(*cluster, 700, 2, 10).market, sbe::MarketState::DISCONNECTED);
    EXPECT_EQ(checked(*cluster, 700, 20, 1).market, sbe::MarketState::OPEN) << "a future";

    listStock(*cluster, 1, 3);
    reply = checked(*cluster, 700, 900, 10);
    EXPECT_EQ(reply.market, sbe::MarketState::UNKNOWN);
    EXPECT_EQ(reply.marketSinceNs, NEVER);
    EXPECT_EQ(reply.marketHeardNs, NEVER);
    reply = checked(*cluster, 700, 12'345, 10);
    EXPECT_EQ(reply.status, sbe::CheckStatus::UNKNOWN_INSTRUMENT);
    EXPECT_EQ(reply.market, sbe::MarketState::UNKNOWN);
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, APriceShowsThatItsMarketIsHeard)
{
    auto cluster = readyCluster();
    define(*cluster, 700, {}, {});
    cluster->heartbeat();
    cluster->sequence({ 0, FEED, -1, encoded<sbe::MarketData>([](sbe::MarketData& message) {
                            message.underlyingId(2).spot(100.0).volatility(0.2).rate(0.0).dividendYield(0.0).marketId(
                                1);
                        }) });
    EXPECT_EQ(checked(*cluster, 700, 1, 10).marketHeardNs, START + SECOND) << "whichever price";
    EXPECT_EQ(checked(*cluster, 700, 20, 1).marketHeardNs, START) << "not the other market";
    cluster->heartbeat();
    setSpot(*cluster, 2, 101.0); // from no market
    cluster->sequence({ 0, FEED, -1, encoded<sbe::FuturePrice>([](sbe::FuturePrice& message) {
                            message.price(100.0).instrumentId(20);
                        }) });
    EXPECT_EQ(checked(*cluster, 700, 1, 10).marketHeardNs, START + SECOND);
    EXPECT_EQ(checked(*cluster, 700, 20, 1).marketHeardNs, START + 2 * SECOND);
}

TEST_F(RiskServerTest, AQueryGetsTheLeastOpenMarketOfWhatIsHeld)
{
    constexpr auto NEVER = sbe::RiskQueryReply::marketHeardNsNullValue();
    auto cluster = readyCluster();
    std::uint64_t id = 0;
    const auto asked = [&](const std::uint32_t accountId, const sbe::Scope::Value scope = sbe::Scope::ACCOUNT) {
        query(*cluster, ++id, accountId, scope);
        cluster->settle();
        return queryReplies(*cluster).at(id);
    };
    EXPECT_EQ(asked(700).market, sbe::MarketState::UNKNOWN) << "holds nothing";
    EXPECT_EQ(asked(700).marketHeardNs, NEVER);
    fill(*cluster, 700, 1, 10);
    fill(*cluster, 700, 20, 1);
    EXPECT_EQ(asked(700).market, sbe::MarketState::OPEN);

    cluster->heartbeat();
    setMarketState(*cluster, 2, sbe::MarketState::CLOSED, 5);
    auto reply = asked(700);
    EXPECT_EQ(reply.market, sbe::MarketState::CLOSED);
    EXPECT_EQ(reply.marketHeardNs, START) << "market 1 was not heard since";
    EXPECT_EQ(asked(0, sbe::Scope::BOOK).market, sbe::MarketState::CLOSED);
    fill(*cluster, 700, 20, -1);
    EXPECT_EQ(asked(700).market, sbe::MarketState::OPEN) << "no longer held";

    listStock(*cluster, 1, 3); // of which nothing is known
    fill(*cluster, 701, 900, 1);
    fill(*cluster, 701, 1, 1);
    reply = asked(701);
    EXPECT_EQ(reply.market, sbe::MarketState::UNKNOWN);
    EXPECT_EQ(reply.marketHeardNs, NEVER);
    reply = asked(0, sbe::Scope::BOOK);
    EXPECT_EQ(reply.market, sbe::MarketState::CLOSED);
    EXPECT_EQ(reply.marketHeardNs, NEVER);
}

TEST_F(RiskServerTest, AMarketStateMakesNoRunDueAndSurvivesAFailover)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto runs = cluster->completedRuns().size();
    setMarketState(*cluster, 1, sbe::MarketState::CLOSED, 5);
    cluster->heartbeat();
    cluster->failOver();
    cluster->settle();
    EXPECT_EQ(cluster->completedRuns().size(), runs);
    EXPECT_EQ(checked(*cluster, 1'002, 1, 10).market, sbe::MarketState::CLOSED);
}

TEST_F(RiskServerTest, SkipsMalformedMarketStates)
{
    auto cluster = readyCluster();
    const auto before = cluster->leader().state().serialize();
    setMarketState(*cluster, 1, sbe::MarketState::UNKNOWN, 5);
    setMarketState(*cluster, 1, sbe::MarketState::NULL_VALUE, 5);
    const auto whole = encoded<sbe::MarketStateChange>([](sbe::MarketStateChange& message) {
        message.marketId(1).state(sbe::MarketState::CLOSED).eventTimeNs(5).underlyingId(1);
    });
    for (std::size_t length = 1; length < whole.size(); ++length)
    {
        cluster->sequence({ 0, FEED, -1, { whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(length) } });
    }
    EXPECT_EQ(cluster->leader().skipped(), 2 + whole.size() - 1);
    EXPECT_TRUE(cluster->leader().state().serialize() == before);
}

TEST_F(RiskServerTest, ReadsDefinitionsPricesAndRepliesFromBeforeMarkets)
{
    auto cluster = readyCluster();
    const auto old = [](std::vector<char> bytes, const std::size_t blockLength) {
        sbe::MessageHeader(bytes.data(), bytes.size()).version(4).blockLength(static_cast<std::uint16_t>(blockLength));
        bytes.resize(sbe::MessageHeader::encodedLength() + blockLength);
        return bytes;
    };
    const auto defined = encoded<sbe::InstrumentDefinition>([](sbe::InstrumentDefinition& message) {
        message.instrumentId(1).underlyingId(1).strike(0.0).multiplier(1.0).expiryNs(0).kind(
            sbe::InstrumentKind::UNDERLYING);
    });
    const auto priced = encoded<sbe::MarketData>([](sbe::MarketData& message) {
        message.underlyingId(1).spot(123.0).volatility(0.2).rate(0.0).dividendYield(0.0);
    });
    query(*cluster, 1, 1'001);
    check(*cluster, 1, 1'001, 1, 1);
    const auto& state = cluster->leader().state();
    const auto answered = encoded<sbe::RiskQueryReply>(
        [&](sbe::RiskQueryReply& message) { message.querySeqNo(state.openQueries().begin()->first); });
    const auto decided = encoded<sbe::TradeCheckReply>([&](sbe::TradeCheckReply& message) {
        message.checkSeqNo(state.openChecks().begin()->first).status(sbe::CheckStatus::OK);
    });
    const std::vector<std::pair<std::vector<char>, std::size_t>> messages{
        { defined, 33 }, { priced, 36 }, { answered, 94 }, { decided, 143 }
    };
    for (const auto& [bytes, length] : messages)
    {
        cluster->sequence({ 0, FEED, 9, old(bytes, length - 1) });
    }
    EXPECT_EQ(cluster->leader().skipped(), 4u);
    for (const auto& [bytes, length] : messages)
    {
        cluster->sequence({ 0, FEED, 9, old(bytes, length) });
    }
    EXPECT_EQ(cluster->leader().skipped(), 4u);
    EXPECT_EQ(state.markets().marketOf(1), std::nullopt);
    EXPECT_FALSE(state.markets().markets().contains(0)) << "a price from no market";
    EXPECT_EQ(state.inputs().market.at(1).spot, 123.0);
    EXPECT_TRUE(state.openQueries().empty());
    EXPECT_TRUE(state.openChecks().empty());
    EXPECT_EQ(Decoder(old(decided, 143)).decode<sbe::TradeCheckReply>().marketState(), sbe::MarketState::NULL_VALUE);
}

TEST_F(RiskServerTest, SkipsMalformedAccounts)
{
    auto cluster = readyCluster();
    const auto before = cluster->leader().state().serialize();
    define(*cluster, 100, 99, {}); // no such parent
    define(*cluster, 100, {}, { -1.0, {} });
    define(*cluster, 0, {}, { -1.0, {} }, sbe::Scope::BOOK);
    define(*cluster, 100, {}, {}, sbe::Scope::NULL_VALUE);
    setStatus(*cluster, { false, 100 }, sbe::AccountStatus::NULL_VALUE);
    std::uint64_t sent = 5;
    const auto cutShort = [&](const std::vector<char>& whole) {
        for (std::size_t length = 1; length < whole.size(); ++length)
        {
            cluster->sequence({ 0, FEED, -1, { whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(length) } });
            ++sent;
        }
    };
    cutShort(encoded<sbe::AccountDefinition>([](sbe::AccountDefinition& message) {
        message.accountId(100).parentId(1'000).valueAtRisk99Limit(1.0).expectedShortfall975Limit(1.0).scope(
            sbe::Scope::ACCOUNT);
    }));
    cutShort(encoded<sbe::AccountStatusChange>([](sbe::AccountStatusChange& message) {
        message.accountId(100).scope(sbe::Scope::ACCOUNT).status(sbe::AccountStatus::BLOCKED);
    }));
    EXPECT_EQ(cluster->leader().skipped(), sent);
    EXPECT_TRUE(cluster->leader().state().serialize() == before);
}

// Both are on the log before the leader looks at the first, and each fits on its own.
TEST_F(RiskServerTest, TwoOrdersAtOnceDoNotFindTheSameRoom)
{
    for (std::size_t sequenced = 0; sequenced <= 2; ++sequenced)
    {
        for (const bool isFailover : { false, true })
        {
            SCOPED_TRACE(sequenced * 2 + (isFailover ? 1 : 0));
            auto cluster = readyCluster();
            define(*cluster, 100, {}, {});
            cluster->heartbeat();
            cluster->settle();
            define(*cluster, 100, {}, { 1.5 * checked(*cluster, 100, 2, 1'000).after, {} });
            check(*cluster, 11, 100, 2, 1'000, 501);
            check(*cluster, 12, 100, 2, 1'000, 502);
            cluster->leader().doWork();
            cluster->leader().doWork();
            ASSERT_EQ(cluster->inFlight.size(), 2u) << "the second does not wait for the first reply";
            cluster->sequenceInFlight(sequenced);
            if (isFailover)
            {
                cluster->failOver();
            }
            cluster->settle();
            const auto replies = checkReplies(*cluster);
            EXPECT_EQ(replies.at(11).decision, sbe::CheckDecision::ACCEPTED);
            EXPECT_EQ(replies.at(12).decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT);
            EXPECT_EQ(cluster->leader().state().orders().orders().size(), 1u);
            EXPECT_TRUE(cluster->leader().state().orders().contains(501));
            cluster->expectEqualStates();
        }
    }
}

TEST_F(RiskServerTest, AQuestionTakesNoRoom)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, {});
    cluster->heartbeat();
    cluster->settle();
    const auto first = checked(*cluster, 100, 2, 1'000);
    define(*cluster, 100, {}, { first.after, {} });
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_EQ(checked(*cluster, 100, 2, 1'000).decision, sbe::CheckDecision::ACCEPTED);
    }
    EXPECT_EQ(ordered(*cluster, 501, 100, 2, 1'000).decision, sbe::CheckDecision::ACCEPTED);
    const auto after = checked(*cluster, 100, 2, 1);
    EXPECT_EQ(after.decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT) << "but it counts the orders";
    EXPECT_EQ(after.before, 0.0) << "the account's figures are of what it holds";
}

TEST_F(RiskServerTest, FillsAndClosesGiveRoomBack)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, {});
    cluster->heartbeat();
    cluster->settle();
    const double limit = checked(*cluster, 100, 2, 1'000).after;
    define(*cluster, 100, {}, { limit * (1 + 1e-9), {} }); // reached in more than one way
    using Decision = sbe::CheckDecision;
    EXPECT_EQ(ordered(*cluster, 501, 100, 2, 600).decision, Decision::ACCEPTED);
    EXPECT_EQ(ordered(*cluster, 502, 100, 2, 401).decision, Decision::VALUE_AT_RISK_LIMIT);
    EXPECT_EQ(ordered(*cluster, 502, 100, 2, 400).decision, Decision::ACCEPTED);
    EXPECT_EQ(ordered(*cluster, 502, 100, 2, 1).decision, Decision::DUPLICATE_ORDER);
    // A fill moves its part from the order to the position, which together stay the same.
    fill(*cluster, 100, 2, 200, 501);
    EXPECT_EQ(checked(*cluster, 100, 2, 1).decision, Decision::VALUE_AT_RISK_LIMIT);
    EXPECT_EQ(checked(*cluster, 100, 2, 0).decision, Decision::ACCEPTED);
    // The rest of the first is canceled.
    close(*cluster, 501);
    EXPECT_EQ(checked(*cluster, 100, 2, 400).decision, Decision::ACCEPTED);
    EXPECT_EQ(checked(*cluster, 100, 2, 401).decision, Decision::VALUE_AT_RISK_LIMIT);
    fill(*cluster, 100, 2, 400, 502);
    EXPECT_TRUE(cluster->leader().state().orders().orders().empty());
    EXPECT_EQ(checked(*cluster, 100, 2, 401).decision, Decision::VALUE_AT_RISK_LIMIT);
    cluster->expectEqualStates();
}

TEST_F(RiskServerTest, AnOrderThatHedgesGivesNoRoom)
{
    auto cluster = readyCluster();
    define(*cluster, 1, {}, {});
    define(*cluster, 100, 1, {});
    define(*cluster, 101, 1, {});
    cluster->heartbeat();
    cluster->settle();
    // Neither account holds anything, so all there is are orders, and the parent has those of both.
    const auto one = checked(*cluster, 100, 2, 1'000);
    const auto other = checked(*cluster, 101, 2, -1'000);
    define(*cluster, 1, {}, { std::max(one.after, other.after), {} });
    EXPECT_EQ(ordered(*cluster, 501, 100, 2, 1'000).decision, sbe::CheckDecision::ACCEPTED);
    const auto more = checked(*cluster, 101, 2, 1'000);
    EXPECT_EQ(more.decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT);
    EXPECT_EQ(more.decider, (RiskSubject{ false, 1 }));
    EXPECT_NEAR(more.risk, 2 * one.after, 1e-9 * one.after);
    // The sale fits, because it hedges the order if that is filled and stands alone if it is not. After it there is no
    // more room to buy: the sale may never be filled.
    EXPECT_EQ(ordered(*cluster, 502, 101, 2, -900).decision, sbe::CheckDecision::ACCEPTED);
    EXPECT_EQ(checked(*cluster, 100, 2, 500).decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT);
}

// The promise of it all: whichever of the accepted orders are filled, the limit holds.
TEST_F(RiskServerTest, EveryCombinationOfFillsKeepsTheLimits)
{
    auto cluster = readyCluster();
    define(*cluster, 1, {}, {});
    define(*cluster, 100, 1, {});
    define(*cluster, 101, 1, {});
    fill(*cluster, 100, 1, 300);
    fill(*cluster, 101, 12, -5);
    cluster->heartbeat();
    cluster->settle();
    const auto& state = cluster->leader().state();
    const std::vector<std::uint32_t> group{ 1, 100, 101 };
    const auto start = tailOf(state, group, {});
    const RiskLimits limits{ 1.3 * start.valueAtRisk99, 1.3 * start.expectedShortfall975 };
    define(*cluster, 1, {}, limits);

    std::vector<std::pair<std::uint32_t, std::int64_t>> accepted;
    std::size_t rejected = 0;
    std::uint64_t random = 12'345;
    const auto next = [&](const std::uint64_t below) {
        random = random * 6'364'136'223'846'793'005 + 1'442'695'040'888'963'407;
        return (random >> 33) % below;
    };
    for (std::uint64_t id = 1; id <= 60 && accepted.size() < 8; ++id)
    {
        const auto instrument = static_cast<std::uint32_t>(1 + next(20));
        const std::int64_t size =
            instrument <= 3 ? 40 + static_cast<std::int64_t>(next(200)) : 1 + static_cast<std::int64_t>(next(4));
        const std::int64_t quantity = next(2) == 0 ? size : -size;
        const auto reply = ordered(*cluster, id, 100 + static_cast<std::uint32_t>(next(2)), instrument, quantity);
        if (reply.decision == sbe::CheckDecision::ACCEPTED)
        {
            accepted.emplace_back(instrument, quantity);
        }
        else
        {
            ++rejected;
        }
    }
    ASSERT_GE(accepted.size(), 5u);
    EXPECT_GT(rejected, 0u) << "the limit was never felt";

    double largest = 0.0;
    for (std::size_t subset = 0; subset < std::size_t{ 1 } << accepted.size(); ++subset)
    {
        std::vector<std::pair<std::uint32_t, std::int64_t>> filled;
        std::vector<std::pair<std::uint32_t, std::int64_t>> partly;
        for (std::size_t i = 0; i < accepted.size(); ++i)
        {
            const auto [instrument, quantity] = accepted[i];
            if ((subset >> i & 1) != 0)
            {
                filled.emplace_back(instrument, quantity);
            }
            partly.emplace_back(instrument, quantity * static_cast<std::int64_t>(next(5)) / 4);
        }
        const auto risk = tailOf(state, group, filled);
        // The tolerance between backends: what is held was priced in single precision.
        EXPECT_LE(risk.valueAtRisk99, *limits.valueAtRisk99 * (1 + 1e-4));
        EXPECT_LE(risk.expectedShortfall975, *limits.expectedShortfall975 * (1 + 1e-4));
        largest = std::max(largest, risk.expectedShortfall975);
        // The expected shortfall is convex, so it holds for parts of orders as well.
        EXPECT_LE(tailOf(state, group, partly).expectedShortfall975, *limits.expectedShortfall975 * (1 + 1e-4));
    }
    EXPECT_GT(largest, start.expectedShortfall975);
}

TEST_F(RiskServerTest, TwoOrdersCannotCloseAPositionTwice)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, {});
    fill(*cluster, 100, 2, 10);
    cluster->heartbeat();
    cluster->settle();
    setStatus(*cluster, { false, 100 }, sbe::AccountStatus::CLOSING_ONLY);
    check(*cluster, 1, 100, 2, -10, 501);
    check(*cluster, 2, 100, 2, -10, 502);
    cluster->settle();
    const auto replies = checkReplies(*cluster);
    EXPECT_EQ(replies.at(1).decision, sbe::CheckDecision::ACCEPTED);
    EXPECT_EQ(replies.at(2).decision, sbe::CheckDecision::ACCOUNT_CLOSING_ONLY);
}

TEST_F(RiskServerTest, AnOrderClosedBeforeItsReplyTakesNoRoom)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, {});
    cluster->heartbeat();
    cluster->settle();
    define(*cluster, 100, {}, { checked(*cluster, 100, 2, 1'000).after, {} });
    check(*cluster, 11, 100, 2, 1'000, 501);
    cluster->leader().doWork();
    ASSERT_EQ(cluster->inFlight.size(), 1u);
    close(*cluster, 501);
    check(*cluster, 12, 100, 2, 1'000, 502);
    cluster->leader().doWork();
    cluster->settle();
    EXPECT_EQ(checkReplies(*cluster).at(12).decision, sbe::CheckDecision::ACCEPTED);
    EXPECT_FALSE(cluster->leader().state().orders().contains(501));
    EXPECT_TRUE(cluster->leader().state().orders().contains(502));
    cluster->expectEqualStates();
}

// Or the check would wait for figures that never come, and every check after it.
TEST_F(RiskServerTest, AnOrderWithoutAShockLeavesChecksWithoutFigures)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, { 1e12, {} });
    cluster->sequence({ 0, FEED, -1, encoded<sbe::ScenarioSet>([](sbe::ScenarioSet& message) {
                            message.setId(3).seed(1).scenarioCount(100).runIntervalMs(1'000).correlationCount(0);
                            auto& shocks = message.shocksCount(4);
                            for (std::uint32_t id = 1; id <= 4; ++id)
                            {
                                shocks.next().underlyingId(id).spot(0.02).volatility(0.05);
                            }
                        }) });
    setSpot(*cluster, 4, 50.0);
    cluster->sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([](sbe::InstrumentDefinition& message) {
                            message.instrumentId(93).underlyingId(4).strike(0.0).multiplier(1.0).expiryNs(0).kind(
                                sbe::InstrumentKind::UNDERLYING);
                        }) });
    cluster->heartbeat();
    cluster->settle();
    ASSERT_EQ(ordered(*cluster, 501, 100, 93, 10).decision, sbe::CheckDecision::ACCEPTED);
    sendScenarios(*cluster, 0.1); // only 1 to 3
    cluster->heartbeat();
    EXPECT_EQ(checked(*cluster, 100, 2, 10).decision, sbe::CheckDecision::NO_FIGURES);
    EXPECT_EQ(cluster->completedRuns().size(), 2u) << "a run does without orders";
    close(*cluster, 501);
    EXPECT_EQ(checked(*cluster, 100, 2, 10).decision, sbe::CheckDecision::ACCEPTED);
}

// From before they had an orderId.
TEST_F(RiskServerTest, ReadsFillsAndChecksOfTheVersionBefore)
{
    auto cluster = readyCluster();
    const auto old = [](std::vector<char> bytes, const std::size_t blockLength) {
        sbe::MessageHeader(bytes.data(), bytes.size()).version(2).blockLength(static_cast<std::uint16_t>(blockLength));
        bytes.resize(sbe::MessageHeader::encodedLength() + blockLength);
        return bytes;
    };
    const auto filled = encoded<sbe::Fill>(
        [](sbe::Fill& message) { message.fillId(1).quantity(25).price(1.0).accountId(700).instrumentId(2); });
    const auto asked = encoded<sbe::TradeCheck>(
        [](sbe::TradeCheck& message) { message.correlationId(1).quantity(5).accountId(700).instrumentId(2); });
    cluster->sequence({ 0, FEED, -1, old(filled, 31) });
    cluster->sequence({ 0, FEED, 9, old(asked, 23) });
    EXPECT_EQ(cluster->leader().skipped(), 2u);
    cluster->sequence({ 0, FEED, -1, old(filled, 32) });
    cluster->sequence({ 0, FEED, 9, old(asked, 24) });
    EXPECT_EQ(cluster->leader().skipped(), 2u);
    const auto& state = cluster->leader().state();
    EXPECT_EQ(state.inputs().positions.at({ 700, 2 }), 25);
    ASSERT_EQ(state.openChecks().size(), 1u);
    EXPECT_FALSE(state.openChecks().begin()->second.orderId);
}

// The worker makes a book from the cut and the accounts it was given. What came after those must count as well,
// whoever leads by then.
TEST_F(RiskServerTest, WhatChangesWhileTheWorkerComputesCounts)
{
    enum class Change
    {
        Fill,
        FirstFill,
        Account,
        Instrument
    };
    enum class Then
    {
        Goes,
        FailsOver,
        FailsOverToARestoredOne
    };
    for (const auto change : { Change::Fill, Change::FirstFill, Change::Account, Change::Instrument })
    {
        for (const auto then : { Then::Goes, Then::FailsOver, Then::FailsOverToARestoredOne })
        {
            SCOPED_TRACE("change " + std::to_string(static_cast<int>(change)) + ", then " +
                         std::to_string(static_cast<int>(then)));
            auto cluster = readyCluster();
            define(*cluster, 1, {}, { 0.0, {} }); // broken by every trade, so that the reply gives the figure
            define(*cluster, 100, 1, {});
            define(*cluster, 101, 1, {});
            define(*cluster, 102, {}, {});
            define(*cluster, 103, 1, {});
            fill(*cluster, 100, 2, 100);
            fill(*cluster, 101, 2, 200);
            fill(*cluster, 102, 2, 300);
            cluster->heartbeat();
            ASSERT_NE(cluster->leader().state().pendingCut(), nullptr);
            cluster->leader().doWork(); // gives the cut to the worker

            std::vector<std::uint32_t> group{ 1, 100, 101, 103 };
            switch (change)
            {
                case Change::Fill:
                    fill(*cluster, 101, 2, 400);
                    break;
                case Change::FirstFill:
                    fill(*cluster, 103, 2, 400);
                    break;
                case Change::Account:
                    define(*cluster, 102, 1, {});
                    group.push_back(102);
                    break;
                case Change::Instrument: {
                    const auto listed = cluster->leader().state().inputs().instruments.at(2);
                    ASSERT_EQ(listed.type, InstrumentType::Underlying);
                    cluster->sequence(
                        { 0, FEED, -1, encoded<sbe::InstrumentDefinition>([&](sbe::InstrumentDefinition& message) {
                              message.instrumentId(2)
                                  .underlyingId(listed.underlyingId)
                                  .strike(0.0)
                                  .multiplier(3.0 * listed.multiplier)
                                  .expiryNs(0)
                                  .kind(sbe::InstrumentKind::UNDERLYING);
                          }) });
                    break;
                }
            }
            if (then == Then::FailsOverToARestoredOne)
            {
                std::vector<std::uint8_t> buffer(1 << 20);
                std::int32_t index = 0;
                while (const auto length = cluster->leader().onSnapshot(buffer, index))
                {
                    cluster->replicas[1]->server.onRestore(std::span(buffer).first(static_cast<std::size_t>(length)),
                                                           index++);
                }
            }
            if (then != Then::Goes)
            {
                cluster->failOver();
            }
            // Of an account and an instrument that did not change, or the check itself would notice.
            check(*cluster, 1, change == Change::Instrument ? 103 : 100, 1, 10);
            cluster->settle();
            const auto reply = checkReplies(*cluster).at(1);
            EXPECT_EQ(reply.decision, sbe::CheckDecision::VALUE_AT_RISK_LIMIT);
            EXPECT_EQ(reply.decider, (RiskSubject{ false, 1 }));
            const double expected = valueAtRiskOf(cluster->leader().state(), group, 1, 10);
            EXPECT_NEAR(reply.risk, expected, 1e-4 * expected);
            cluster->expectEqualStates();
        }
    }
}

// Whatever the log brings, the leader's book is the one that would be made of the state.
class RiskServerSeedTest
  : public RiskServerTest
  , public testing::WithParamInterface<std::uint64_t>
{};

TEST_P(RiskServerSeedTest, ChecksKeepUpWithEverythingOnTheLog)
{
    std::uint64_t random = GetParam();
    const auto next = [&](const std::uint32_t below) {
        random = random * 6'364'136'223'846'793'005 + 1'442'695'040'888'963'407;
        return static_cast<std::uint32_t>((random >> 33) % below);
    };
    const auto cluster = readyCluster();
    cluster->catchUp(); // so that a book goes on from leader to leader
    const auto sequence = [&](std::vector<char> bytes) { cluster->sequence({ 0, FEED, -1, std::move(bytes) }); };
    const RiskLimits none;
    define(*cluster, 1, {}, { 0.0, {} }); // broken by every trade that adds, so that the reply gives the figure
    define(*cluster, 0, {}, { 0.0, {} }, sbe::Scope::BOOK);
    define(*cluster, 100, 1, none);
    define(*cluster, 101, 1, none);
    define(*cluster, 102, {}, none);
    cluster->heartbeat(); // without the time there are no expiries
    std::map<sbe::CheckDecision::Value, std::size_t> decisions;
    std::uint64_t id = 0;
    std::size_t behind = 0;
    for (int step = 0; step < 600; ++step)
    {
        SCOPED_TRACE(step);
        const std::uint32_t account = 100 + next(3);
        const std::uint32_t instrument = 1 + next(20); // 18 to 20 are futures
        const std::int64_t quantity = static_cast<std::int64_t>(1 + next(20)) * (next(2) == 0 ? 1 : -1);
        const auto& state = cluster->leader().state();
        switch (next(10))
        {
            case 0:
                fill(*cluster, account, instrument, quantity);
                break;
            case 1: {
                const auto& orders = state.orders().orders();
                if (!orders.empty())
                {
                    const auto [orderId, order] = *std::next(orders.begin(), next(orders.size()));
                    const auto part = order.quantity / 2 != 0 ? order.quantity / 2 : order.quantity;
                    fill(*cluster, order.accountId, order.instrumentId, part, orderId);
                }
                break;
            }
            case 2:
                if (const auto& orders = state.orders().orders(); !orders.empty())
                {
                    close(*cluster, std::next(orders.begin(), next(orders.size()))->first);
                }
                break;
            case 3:
                setSpot(*cluster, 1 + next(3), 50.0 + 10 * next(10));
                break;
            case 4:
                sequence(encoded<sbe::FuturePrice>([&](sbe::FuturePrice& message) {
                    message.instrumentId(18 + next(3)).price(50.0 + 10 * next(10));
                }));
                break;
            case 5: {
                const auto listed = state.inputs().instruments.at(instrument);
                const bool isFuture = listed.type == InstrumentType::Future;
                const bool isStock = listed.type == InstrumentType::Underlying;
                sequence(encoded<sbe::InstrumentDefinition>([&](sbe::InstrumentDefinition& message) {
                    message.instrumentId(instrument)
                        .underlyingId(listed.underlyingId)
                        .strike(listed.strike)
                        .multiplier(1.0 + next(5))
                        .expiryNs(listed.expiryNs)
                        .kind(isFuture  ? sbe::InstrumentKind::FUTURE
                              : isStock ? sbe::InstrumentKind::UNDERLYING
                                        : sbe::InstrumentKind::CALL);
                }));
                break;
            }
            case 6:
                define(*cluster, 102, next(2) == 0 ? std::optional(1u) : std::nullopt, none);
                define(*cluster, 1, {}, { next(2) == 0 ? 0.0 : 1e12, {} });
                define(*cluster, 0, {}, { next(3) == 0 ? 0.0 : 1e12, {} }, sbe::Scope::BOOK);
                break;
            case 7:
                cluster->heartbeat();
                cluster->settle();
                break;
            case 8:
                cluster->letFollowersWork();
                if (next(3) == 0)
                {
                    check(*cluster, 100'000 + static_cast<std::uint64_t>(step), account, instrument, quantity,
                          100'000 + static_cast<std::uint64_t>(step));
                    cluster->leader().doWork(); // it may be accepted, but the reply is lost
                    cluster->failOver();
                }
                break;
            default:
                cluster->leader().doWork(); // so that things change while the worker has a cut
                break;
        }
        cluster->takeInPrices();
        // A new leader may just have accepted what the last one had.
        cluster->sequenceInFlight(cluster->inFlight.size());
        const auto orders = cluster->leader().state().orders().quantities(); // before this one
        const auto reply = ordered(*cluster, ++id, account, instrument, quantity);
        ASSERT_EQ(reply.status, sbe::CheckStatus::OK);
        ++decisions[reply.decision];
        if (reply.cut != cluster->leader().state().lastInputSeqNo())
        {
            // Figures made anew have just come, and lack the prices since they were asked for. That is rare.
            ++behind;
            continue;
        }

        const auto& now = cluster->leader().state();
        const ScenarioSet scenarios(now.inputs().scenarios->definition);
        ScenarioBook expected(std::make_shared<const ScenarioPricer>(scenarios), now.inputs().scenarios->underlyingIds,
                              reply.valuationTimeNs);
        expected.follow(now.inputs(), now.accounts(), orders);
        const auto checked = expected.check(account, instrument, quantity);
        ASSERT_TRUE(checked);
        ASSERT_EQ(reply.before, checked->impact.before.valueAtRisk99);
        ASSERT_EQ(reply.after, checked->impact.after.valueAtRisk99);
        const auto decision = decisionOf(account, checked->levels);
        ASSERT_EQ(reply.decision == sbe::CheckDecision::ACCEPTED, !decision.breach);
        if (decision.breach)
        {
            ASSERT_EQ(reply.decider, decision.subject);
            ASSERT_EQ(reply.risk, decision.breach->risk);
        }
    }
    EXPECT_GT(decisions[sbe::CheckDecision::ACCEPTED], 50u);
    EXPECT_GT(decisions[sbe::CheckDecision::VALUE_AT_RISK_LIMIT], 50u);
    EXPECT_LT(behind, 10u);
    cluster->expectEqualStates();
}

INSTANTIATE_TEST_SUITE_P(Seeds, RiskServerSeedTest, testing::Range<std::uint64_t>(1, 9));

// A check does not wait for prices that are being worked out, and says from which message on it may lack some.
TEST_F(RiskServerTest, ChecksGoOnWhilePricesAreWorkedOut)
{
    auto cluster = readyCluster();
    fill(*cluster, 5'000, 1, 100); // the stock of the first underlying
    cluster->heartbeat();
    cluster->settle();
    const auto answer = [&](const std::uint64_t id) {
        check(*cluster, id, 5'000, 1, 100);
        cluster->leader().doWork();
        cluster->sequenceInFlight(cluster->inFlight.size());
        return checkReplies(*cluster).at(id);
    };
    const auto before = answer(1);
    const auto spot = cluster->leader().state().inputs().market.at(1).spot;
    setSpot(*cluster, 1, 2 * spot);
    const auto priced = cluster->leader().state().lastInputSeqNo();
    fill(*cluster, 5'000, 1, 100);

    const auto meanwhile = answer(2);
    EXPECT_EQ(meanwhile.cut, priced - 1);
    EXPECT_EQ(meanwhile.before, before.after) << "the fill counts, at the old price";
    query(*cluster, 1, 5'000);
    cluster->leader().doWork();
    cluster->sequenceInFlight(1);
    EXPECT_EQ(queryReplies(*cluster).at(1).cut, priced - 1);
    EXPECT_EQ(queryReplies(*cluster).at(1).risk.tail.valueAtRisk99, before.after);

    cluster->takeInPrices();
    const auto after = answer(3);
    EXPECT_EQ(after.cut, cluster->leader().state().lastInputSeqNo());
    EXPECT_NEAR(after.before, 2 * before.after, 1e-3);
}

TEST_F(RiskServerTest, WhatOneAccountLacksDoesNotStopTheOthers)
{
    auto cluster = readyCluster();
    define(*cluster, 100, {}, { 1e12, {} });
    define(*cluster, 101, {}, { 1e12, {} });
    cluster->sequence({ 0, FEED, -1, encoded<sbe::InstrumentDefinition>([](sbe::InstrumentDefinition& message) {
                            message.instrumentId(90).underlyingId(1).strike(0.0).multiplier(1.0).expiryNs(0).kind(
                                sbe::InstrumentKind::FUTURE);
                        }) });
    fill(*cluster, 100, 90, 1); // it has no price
    cluster->heartbeat();
    cluster->settle();
    EXPECT_EQ(cluster->leader().state().lastRun(), nullptr) << "a run is of all accounts";
    EXPECT_EQ(checked(*cluster, 100, 2, 10).decision, sbe::CheckDecision::NO_FIGURES);
    EXPECT_EQ(checked(*cluster, 101, 2, 10).decision, sbe::CheckDecision::ACCEPTED);
    cluster->sequence({ 0, FEED, -1, encoded<sbe::FuturePrice>([](sbe::FuturePrice& message) {
                            message.instrumentId(90).price(100.0);
                        }) });
    EXPECT_EQ(checked(*cluster, 100, 2, 10).decision, sbe::CheckDecision::ACCEPTED);
}

// Options lose value while nothing happens.
TEST_F(RiskServerTest, TimePassesForChecksWithoutInputs)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto first = checked(*cluster, 5'000, 12, 10);
    for (int i = 0; i < 9; ++i)
    {
        cluster->heartbeat();
        cluster->settle();
    }
    EXPECT_EQ(checked(*cluster, 5'000, 12, 10).valuationTimeNs, first.valuationTimeNs);
    cluster->heartbeat();
    cluster->leader().doWork(); // asks for a younger one
    check(*cluster, 100, 5'000, 12, 10);
    cluster->leader().doWork();
    cluster->sequenceInFlight(1);
    EXPECT_EQ(checkReplies(*cluster).at(100).valuationTimeNs, first.valuationTimeNs) << "and does not wait for it";
    cluster->settle();
    check(*cluster, 101, 5'000, 12, 10);
    cluster->settle();
    EXPECT_EQ(checkReplies(*cluster).at(101).valuationTimeNs, first.valuationTimeNs + 10 * SECOND);
    EXPECT_EQ(cluster->completedRuns().size(), 1u);
}

// To make one takes several times as long as the run that would wait for it.
TEST_F(RiskServerTest, OnlySomeRunsBringABook)
{
    auto cluster = readyCluster();
    std::set<std::int64_t> times;
    for (int i = 0; i < 25; ++i)
    {
        setSpot(*cluster, 1, 100.0 + i);
        cluster->heartbeat();
        cluster->settle();
        times.insert(checked(*cluster, 5'000, 1, 10).valuationTimeNs);
    }
    EXPECT_EQ(cluster->completedRuns().size(), 25u);
    EXPECT_EQ(times,
              (std::set<std::int64_t>{ *times.begin(), *times.begin() + 10 * SECOND, *times.begin() + 20 * SECOND }));
}

TEST_F(RiskServerTest, ChecksWaitForFiguresOfNewScenarios)
{
    auto cluster = readyCluster();
    cluster->heartbeat();
    cluster->settle();
    const auto before = checked(*cluster, 5'000, 2, 100);
    sendScenarios(*cluster, 0.1);
    check(*cluster, 50, 5'000, 2, 100);
    cluster->leader().doWork();
    EXPECT_TRUE(cluster->inFlight.empty());
    cluster->settle();
    const auto after = checkReplies(*cluster).at(50);
    EXPECT_EQ(after.status, sbe::CheckStatus::OK);
    EXPECT_NE(after.after, before.after);
}

} // namespace
} // namespace org::limitless::riskeron::server
