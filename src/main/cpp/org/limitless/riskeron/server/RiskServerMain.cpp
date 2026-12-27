// risk_server: one replica of the risk server, attached to the ClientProxy beside a cluster member. See the readme.
//
// Environment: SEQERON_NODE_MEMBER_ID (default 0), SEQERON_AERON_DIR, SEQERON_IDLE_STRATEGY, SEQERON_HOST_NAME (the
// proxy's hostName, default risk-server), RISKERON_BACKEND (metal, cpu or reference; default the fastest there is),
// RISKERON_LOG_RUNS=1 (print every adopted run with a digest of the replicated state, to compare replicas by).

#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>

#include "org/limitless/riskeron/FastCpuBackend.hpp"
#include "org/limitless/riskeron/ReferenceBackend.hpp"
#include "org/limitless/riskeron/server/Codec.hpp"
#include "org/limitless/riskeron/server/Hosting.hpp"
#include "org/limitless/riskeron/server/RiskServer.hpp"
#if defined(RISKERON_METAL)
#include "org/limitless/riskeron/MetalBackend.hpp"
#endif

#include "org/limitless/seqeron/app/Payload.hpp"
#include "org/limitless/seqeron/app/SnapshotListener.hpp"
#include "org/limitless/seqeron/protocol/Publish.hpp"

namespace {

using namespace org::limitless::riskeron;
using namespace org::limitless::riskeron::server;

constexpr std::int32_t SOURCE_ID = 20; // RISK-SERVER in the topology

BackendFactory backendNamed(const std::string& name)
{
    if (name == "cpu")
    {
        return [] { return std::make_unique<FastCpuBackend>(); };
    }
    if (name == "reference")
    {
        return [] { return std::make_unique<ReferenceBackend>(); };
    }
#if defined(RISKERON_METAL)
    if (name == "metal" || name.empty())
    {
        return [] { return std::make_unique<MetalBackend>(); };
    }
#else
    if (name.empty())
    {
        return [] { return std::make_unique<FastCpuBackend>(); };
    }
#endif
    throw std::invalid_argument("RISKERON_BACKEND: this build has no " + name);
}

class Replica final
  : public seqeron::app::SnapshotListener
  , private LogPublisher
{
  public:
    Replica(const BackendFactory& createBackend, const bool logRuns) :
      m_logRuns(logRuns),
      m_worker(createBackend),
      m_server(SOURCE_ID, m_worker, m_pricing, *this),
      m_application(configuration(*this), *this)
    {}

    int run()
    {
        return runHosted(m_application, m_fault, [this] { return m_server.doWork(); });
    }

    // The application's listener.

    void onSequenced(const seqeron::app::Payload& payload)
    {
        if (payload.payloadId() != RISK_PAYLOAD_ID)
        {
            return;
        }
        m_server.onMessage({ payload.clusterSeqNo(),
                             payload.sourceId(),
                             payload.connectionId(),
                             payload.groupMask(),
                             { payload.payload(), payload.payloadLength() },
                             payload.clusterTimestampNs() });
        if (m_logRuns)
        {
            logRun(payload.clusterSeqNo());
        }
    }

    void onClusterHeartbeat(const std::int64_t clusterTimeNs, std::int64_t)
    {
        m_server.onTime(clusterTimeNs);
    }

    void onLeadershipChanged(const bool leading)
    {
        std::puts(leading ? "# leading" : "# not leading");
        m_server.onLeadershipChanged(leading);
    }

    void onCaughtUp(const std::int64_t clusterSeqNo)
    {
        m_server.onCaughtUp();
        std::printf("# caught up at %lld, %llu messages skipped\n", static_cast<long long>(clusterSeqNo),
                    static_cast<unsigned long long>(m_server.skipped()));
    }

    void onFenced(const seqeron::app::ClusterError fence, const std::string& detail)
    {
        m_fault = std::string(seqeron::app::clusterErrorName(fence)) + ": " + detail;
    }

    // The snapshots'.

    std::uint32_t formatVersion() const override
    {
        return RiskServer::SNAPSHOT_FORMAT;
    }

    std::int32_t onSnapshot(const std::span<std::uint8_t> buffer, const std::int32_t recordIndex) override
    {
        return m_server.onSnapshot(buffer, recordIndex);
    }

    void onRestore(const std::span<const std::uint8_t> record, const std::int32_t recordIndex, std::uint32_t) override
    {
        if (recordIndex == 0)
        {
            std::puts("# restoring a snapshot");
        }
        m_server.onRestore(record, recordIndex);
        // Its last run was logged when it was adopted, if at all.
        m_loggedCut = m_server.state().lastRun() != nullptr ? m_server.state().lastRun()->cut : 0;
    }

  private:
    using Application = seqeron::hosted::Application<Replica>;

    static Application::Config configuration(Replica& replica)
    {
        Application::Config config;
        config.sourceId = SOURCE_ID;
        config.snapshots = &replica;
        config.hostName = seqeron::util::envString("SEQERON_HOST_NAME", "risk-server");
        return config;
    }

    // The server's way to the log.

    bool publish(const std::span<const char> message) override
    {
        return isTaken(m_application.publish(RISK_PAYLOAD_ID, reinterpret_cast<const std::uint8_t*>(message.data()),
                                             static_cast<std::uint16_t>(message.size())));
    }

    bool reply(const Requester& requester, const std::span<const char> message) override
    {
        return isTaken(m_application.reply({ requester.sourceId, requester.connectionId, requester.groupMask },
                                           RISK_PAYLOAD_ID, reinterpret_cast<const std::uint8_t*>(message.data()),
                                           static_cast<std::uint16_t>(message.size())));
    }

    static bool isTaken(const seqeron::protocol::Publish result)
    {
        if (result == seqeron::protocol::Publish::Refused)
        {
            throw std::runtime_error("a message was refused for good: does the topology fit?");
        }
        return result == seqeron::protocol::Publish::Published;
    }

    void logRun(const std::int64_t clusterSeqNo)
    {
        const RiskRun* const run = m_server.state().lastRun();
        if (run == nullptr || run->cut == m_loggedCut)
        {
            return;
        }
        m_loggedCut = run->cut;
        std::uint64_t digest = 0xcbf29ce484222325; // FNV-1a
        for (const std::uint8_t byte : m_server.state().serialize())
        {
            digest = (digest ^ byte) * 0x100000001b3;
        }
        std::printf("run cut=%lld completed=%lld backend=%s VaR=%.2f ES=%.2f orders=%zu open=%zu state=%016llx\n",
                    static_cast<long long>(run->cut), static_cast<long long>(clusterSeqNo), run->backend.c_str(),
                    run->book->tail.valueAtRisk99, run->book->tail.expectedShortfall975,
                    m_server.state().orders().orders().size(),
                    m_server.state().openQueries().size() + m_server.state().openChecks().size(),
                    static_cast<unsigned long long>(digest));
    }

    bool m_logRuns;
    std::int64_t m_loggedCut = 0;
    std::string m_fault;
    ThreadedWorker m_worker;
    ThreadPool m_pricing;
    RiskServer m_server;
    Application m_application;
};

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    try
    {
        Replica replica(backendNamed(seqeron::util::envString("RISKERON_BACKEND", "")),
                        seqeron::util::envFlag("RISKERON_LOG_RUNS"));
        return replica.run();
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "# %s\n", error.what());
        return 1;
    }
}
