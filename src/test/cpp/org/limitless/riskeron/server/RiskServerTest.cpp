#include <algorithm>
#include <chrono>
#include <deque>
#include <map>
#include <memory>
#include <stdexcept>
#include <thread>

#include <gtest/gtest.h>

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

    void submit(const Cut& cut, const std::uint64_t term) override
    {
        m_waiting = { cut, term };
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
            m_finished = m_calculator.compute(m_waiting.first, m_waiting.second);
        }
    }

  private:
    CutCalculator m_calculator;
    std::pair<Cut, std::uint64_t> m_waiting;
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
          server(SERVER, worker, *this)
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
            server.onMessage({ message.seqNo, message.sourceId, message.connectionId, 1, message.bytes });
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
            idle = work == 0 && inFlight.empty() ? idle + 1 : 0;
            sequenceInFlight(inFlight.size());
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
                               .scenarios = 500 };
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

    static void query(FakeCluster& cluster, const std::uint64_t correlationId, const std::uint32_t accountId)
    {
        cluster.sequence({ 0, FEED, 9, encoded<sbe::RiskQuery>([&](sbe::RiskQuery& message) {
                               message.correlationId(correlationId).accountId(accountId).scope(sbe::Scope::ACCOUNT);
                           }) });
    }

    static void check(FakeCluster& cluster, const std::uint64_t correlationId, const std::uint32_t accountId,
                      const std::uint32_t instrumentId, const std::int64_t quantity)
    {
        cluster.sequence({ 0, FEED, 9, encoded<sbe::TradeCheck>([&](sbe::TradeCheck& message) {
                               message.correlationId(correlationId)
                                   .accountId(accountId)
                                   .instrumentId(instrumentId)
                                   .quantity(quantity);
                           }) });
    }

    struct Checked
    {
        sbe::CheckStatus::Value status;
        std::int64_t cut;
        double before;
        double after;
        double shortfallAfter;
        double delta;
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
                                   reply.valueAtRisk99Before(),
                                   reply.valueAtRisk99After(),
                                   reply.expectedShortfall975After(),
                                   reply.delta() };
            EXPECT_TRUE(replies.emplace(reply.correlationId(), checked).second);
        });
        return replies;
    }

    static void fill(FakeCluster& cluster, const std::uint32_t accountId, const std::uint32_t instrumentId,
                     const std::int64_t quantity)
    {
        cluster.sequence({ 0, FEED, -1, encoded<sbe::Fill>([&](sbe::Fill& message) {
                               message.fillId(0).quantity(quantity).price(1.0).accountId(accountId).instrumentId(
                                   instrumentId);
                           }) });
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
        cluster.sequence(
            { 0, FEED, -1, encoded<sbe::MarketData>([&](sbe::MarketData& message) {
                  message.underlyingId(underlyingId).spot(spot).volatility(0.2).rate(0.0).dividendYield(0.0);
              }) });
    }

    // What a run of these inputs with another position would give the account.
    static AccountRisk recomputed(const Cut& cut, const std::uint32_t accountId, const std::uint32_t instrumentId,
                                  const std::int64_t quantity)
    {
        auto inputs = *cut.inputs;
        inputs.positions[{ accountId, instrumentId }] += quantity;
        const auto output = CutCalculator(reference).compute(
            { cut.seqNo, cut.valuationTimeNs, std::make_shared<const RiskInputs>(inputs), false }, 1);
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

TEST_F(RiskServerTest, EveryQueryIsAnsweredOnceAndFromTheRunBeforeIt)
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
                EXPECT_EQ(reply.cut(), first.cut);
                EXPECT_EQ(reply.valueAtRisk99(), first.accounts.at(reply.accountId()).tail.valueAtRisk99);
            }
        });
        EXPECT_EQ(replies, (std::map<std::uint64_t, int>{ { 1, 1 }, { 2, 1 }, { 3, 1 }, { 4, 1 } }));
        EXPECT_TRUE(cluster->leader().state().openQueries().empty());
        cluster->expectEqualStates();
    }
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
            check(*cluster, i, m_feed.accountId(i % 4), 5, 3);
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
    FakeCluster::Replica& publisher = *cluster->replicas[0];
    RiskServer restored(SERVER, worker, publisher);
    RiskServer replayed(SERVER, worker, publisher);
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
    const auto failed =
        calculator.compute({ cut.seqNo, cut.valuationTimeNs, std::make_shared<const RiskInputs>(inputs), false }, 1);
    EXPECT_FALSE(failed.failure.empty());
    EXPECT_EQ(failed.cut, cut.seqNo);
    EXPECT_TRUE(calculator.compute(cut, 1).failure.empty());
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
        worker->submit(cut, 1);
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
        const auto expected = calculator.compute(cuts.at(output.cut), 1);
        EXPECT_EQ(output.report.book.tail.valueAtRisk99, expected.report.book.tail.valueAtRisk99);
        EXPECT_EQ(output.report.book.exposure.value, expected.report.book.exposure.value);
    }
    worker->submit(cuts.begin()->second, 2);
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
        worker.submit(cut, 1);
    }
    worker.submit(cut, 1);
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
        EXPECT_EQ(reply.before, cluster->leader().state().lastRun()->accounts.at(account).tail.valueAtRisk99);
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
        EXPECT_EQ(reply.cut, cut.seqNo);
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
    check(cluster, 2, 1, 2, 100); // within the interval, so still at the old price
    cluster.settle();
    cluster.heartbeat();
    check(cluster, 3, 1, 2, 100);
    cluster.settle();
    const auto replies = checkReplies(cluster);
    ASSERT_EQ(replies.size(), 3u);
    EXPECT_EQ(replies.at(2).cut, replies.at(1).cut);
    EXPECT_GT(replies.at(3).cut, replies.at(1).cut);
    EXPECT_EQ(replies.at(3).delta, 2 * replies.at(1).delta);
    EXPECT_EQ(replies.at(3).after, 2 * replies.at(1).after);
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
    // Far in the money it moves as the underlying does. Both are in double precision; 100 is the size of a price.
    EXPECT_NEAR(replies.at(1).after, replies.at(2).after, 1e-10 * 100.0);
}

} // namespace
} // namespace org::limitless::riskeron::server
