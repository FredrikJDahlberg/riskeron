// risk_feed: publishes a SyntheticFeed, asks for the book's risk and to open an order, in turns, and prints the runs
// and replies it sees. It closes its orders again, but keeps the newest few open. It is one instance of the gateway
// pair RISK-FEED-A and RISK-FEED-B, attached to the ClientProxy of that name. The active one goes on where the log
// ends, so both need the same settings, and so does a restarted one. See the readme.
//
// Environment: SEQERON_NODE_MEMBER_ID (default 0), SEQERON_AERON_DIR, SEQERON_IDLE_STRATEGY, RISKERON_FEED_NAME
// (default RISK-FEED-A), and RISKERON_FEED_ with UNDERLYINGS, INSTRUMENTS (all of them), FUTURES (how many of those
// are futures, one for each underlying), ACCOUNTS, POSITIONS (per account), SCENARIOS, SEED, RUN_INTERVAL_MS (1000),
// RATE (messages a second once the portfolio is there, 100), QUERY_INTERVAL_MS (1000).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "org/limitless/riskeron/server/Codec.hpp"
#include "org/limitless/riskeron/server/Hosting.hpp"
#include "org/limitless/riskeron/server/SyntheticFeed.hpp"

#include "org/limitless/seqeron/app/Payload.hpp"
#include "org/limitless/seqeron/app/SnapshotListener.hpp"
#include "org/limitless/seqeron/hosted/Gateway.hpp"
#include "org/limitless/seqeron/protocol/Publish.hpp"

namespace {

using namespace org::limitless::riskeron;
using namespace org::limitless::riskeron::server;

constexpr std::int32_t SOURCE_ID = 21; // the pair's in the topology
constexpr std::int32_t NO_CONNECTION = -1;
constexpr std::size_t KEPT_ORDERS = 3;
constexpr std::int64_t SECOND = 1'000'000'000;

std::uint32_t setting(const std::string& name, const std::uint32_t fallback)
{
    const auto value = seqeron::util::envInt(("RISKERON_FEED_" + name).c_str(), static_cast<std::int32_t>(fallback));
    if (value < 0)
    {
        throw std::invalid_argument("RISKERON_FEED_" + name + " must not be negative");
    }
    return static_cast<std::uint32_t>(value);
}

SyntheticSize sizeFromSettings()
{
    const SyntheticSize defaults;
    const std::uint32_t underlyings = setting("UNDERLYINGS", defaults.underlyings);
    const std::uint32_t instruments = setting("INSTRUMENTS", defaults.instruments);
    // A future on each underlying, if there is room.
    const std::uint32_t futures = std::min(underlyings, instruments - std::min(underlyings, instruments));
    return { .underlyings = underlyings,
             .instruments = instruments,
             .accounts = setting("ACCOUNTS", defaults.accounts),
             .positionsPerAccount = setting("POSITIONS", defaults.positionsPerAccount),
             .scenarios = setting("SCENARIOS", defaults.scenarios),
             .futures = setting("FUTURES", futures) };
}

class Feed final : public seqeron::app::SnapshotListener
{
  public:
    Feed() :
      m_feed(sizeFromSettings(), setting("SEED", 1), setting("RUN_INTERVAL_MS", 1'000)),
      m_rate(setting("RATE", 100)),
      m_queryIntervalNs(std::int64_t{ setting("QUERY_INTERVAL_MS", 1'000) } * 1'000'000),
      m_gateway(configuration(*this), *this)
    {}

    int run()
    {
        const int code = runHosted(m_gateway, m_fault, [this] { return doWork(); });
        if (!m_latenciesMs.empty())
        {
            std::ranges::sort(m_latenciesMs);
            const auto at = [&](const std::size_t percent) {
                return m_latenciesMs[(m_latenciesMs.size() - 1) * percent / 100];
            };
            std::printf("# %zu runs, from cut to completion: median %.1f ms, 99 %% %.1f ms\n", m_latenciesMs.size(),
                        at(50), at(99));
        }
        return code;
    }

    // The gateway's listener.

    bool onActivated(std::int32_t)
    {
        // Everything an earlier active instance sent and the log will ever have is behind this.
        std::printf("# active, going on from message %llu\n", static_cast<unsigned long long>(m_onLog));
        m_next = m_onLog;
        m_isClosing = false;
        m_isActive = true;
        return true;
    }

    void onStandby()
    {
        std::puts("# standing by");
        m_isActive = false;
        m_connectionId = NO_CONNECTION;
        m_queries.clear();
    }

    void onSequenced(const seqeron::app::Payload& payload)
    {
        if (payload.payloadId() != RISK_PAYLOAD_ID)
        {
            return;
        }
        const Decoder decoder({ payload.payload(), payload.payloadLength() });
        switch (decoder.templateId())
        {
            case sbe::InstrumentDefinition::sbeTemplateId():
            case sbe::MarketData::sbeTemplateId():
            case sbe::ScenarioSet::sbeTemplateId():
            case sbe::ScenarioCorrelation::sbeTemplateId():
            case sbe::AccountDefinition::sbeTemplateId():
            case sbe::Fill::sbeTemplateId():
                m_onLog += payload.sourceId() == SOURCE_ID ? 1 : 0;
                break;
            case sbe::RiskRunStarted::sbeTemplateId():
                m_valuationTimeNs = decoder.decode<sbe::RiskRunStarted>().valuationTimeNs();
                break;
            case sbe::RiskRunCompleted::sbeTemplateId():
                onRunCompleted(decoder.decode<sbe::RiskRunCompleted>(), payload.clusterTimestampNs());
                break;
            case sbe::RiskQueryReply::sbeTemplateId():
                if (payload.sourceId() == SOURCE_ID && payload.connectionId() == m_connectionId)
                {
                    onReply(decoder.decode<sbe::RiskQueryReply>());
                }
                break;
            case sbe::OrderClosed::sbeTemplateId():
                std::erase(m_orders, decoder.decode<sbe::OrderClosed>().orderId());
                m_isClosing = false;
                break;
            case sbe::TradeCheckReply::sbeTemplateId():
                // Also those of the other instance, which may not live to close them.
                if (payload.sourceId() == SOURCE_ID)
                {
                    auto reply = decoder.decode<sbe::TradeCheckReply>();
                    if (reply.decision() == sbe::CheckDecision::ACCEPTED)
                    {
                        m_orders.push_back(reply.correlationId());
                    }
                }
                if (payload.sourceId() == SOURCE_ID && payload.connectionId() == m_connectionId)
                {
                    onReply(decoder.decode<sbe::TradeCheckReply>());
                }
                break;
            default:
                break;
        }
    }

    void onClusterHeartbeat(const std::int64_t clusterTimeNs, std::int64_t)
    {
        if (m_baseTimeNs == 0)
        {
            m_baseTimeNs = clusterTimeNs;
        }
    }

    void onCaughtUp(std::int64_t)
    {
        m_isCaughtUp = true;
    }

    void onFenced(const seqeron::app::ClusterError fence, const std::string& detail)
    {
        m_fault = std::string(seqeron::app::clusterErrorName(fence)) + ": " + detail;
    }

    // The snapshots': what follows from the log, two numbers and the open orders.

    std::uint32_t formatVersion() const override
    {
        return 2;
    }

    std::int32_t onSnapshot(const std::span<std::uint8_t> buffer, const std::int32_t recordIndex) override
    {
        if (recordIndex > 0)
        {
            return 0;
        }
        std::memcpy(buffer.data(), &m_onLog, sizeof m_onLog);
        std::memcpy(buffer.data() + sizeof m_onLog, &m_baseTimeNs, sizeof m_baseTimeNs);
        // The newest, if not all have room.
        const std::size_t fixed = sizeof m_onLog + sizeof m_baseTimeNs;
        const std::size_t count = std::min(m_orders.size(), (buffer.size() - fixed) / sizeof(std::uint64_t));
        std::memcpy(buffer.data() + fixed, m_orders.data() + (m_orders.size() - count), count * sizeof(std::uint64_t));
        return static_cast<std::int32_t>(fixed + count * sizeof(std::uint64_t));
    }

    void onRestore(const std::span<const std::uint8_t> record, std::int32_t, std::uint32_t) override
    {
        const std::size_t fixed = sizeof m_onLog + sizeof m_baseTimeNs;
        if (record.size() < fixed || (record.size() - fixed) % sizeof(std::uint64_t) != 0)
        {
            throw std::runtime_error("not a snapshot of risk_feed");
        }
        std::memcpy(&m_onLog, record.data(), sizeof m_onLog);
        std::memcpy(&m_baseTimeNs, record.data() + sizeof m_onLog, sizeof m_baseTimeNs);
        m_orders.resize((record.size() - fixed) / sizeof(std::uint64_t));
        std::memcpy(m_orders.data(), record.data() + fixed, m_orders.size() * sizeof(std::uint64_t));
    }

  private:
    using Gateway = seqeron::hosted::Gateway<Feed>;

    static Gateway::Config configuration(Feed& feed)
    {
        Gateway::Config config;
        config.sourceId = SOURCE_ID;
        config.snapshots = &feed;
        config.hostName = seqeron::util::envString("RISKERON_FEED_NAME", "RISK-FEED-A");
        return config;
    }

    int doWork()
    {
        if (!m_isActive || m_baseTimeNs == 0 || !m_gateway.canPublish())
        {
            m_streamStartNs = 0;
            return 0;
        }
        const std::int64_t now = steadyNanos();
        int work = 0;
        // The setup as fast as it is taken, the rest at the rate.
        if (m_next < m_feed.setupCount())
        {
            work += publishNext() ? 1 : 0;
        }
        else
        {
            if (m_streamStartNs == 0)
            {
                m_streamStartNs = now;
                m_streamSent = 0;
            }
            const auto due = static_cast<double>(now - m_streamStartNs) / SECOND * m_rate;
            if (static_cast<double>(m_streamSent) < due && publishNext())
            {
                ++m_streamSent;
                ++work;
            }
        }
        return work + closeOrder() + query(now);
    }

    bool publishNext()
    {
        const auto message = m_feed.message(m_next, m_baseTimeNs);
        if (!publish(Gateway::NO_CONNECTION, message))
        {
            return false;
        }
        ++m_next;
        return true;
    }

    int closeOrder()
    {
        if (m_isClosing || m_orders.size() <= KEPT_ORDERS ||
            !publish(NO_CONNECTION,
                     encoded<sbe::OrderClosed>([&](sbe::OrderClosed& message) { message.orderId(m_orders.front()); })))
        {
            return 0;
        }
        m_isClosing = true;
        return 1;
    }

    int query(const std::int64_t now)
    {
        if (m_queryIntervalNs == 0 || now < m_nextQueryNs)
        {
            return 0;
        }
        if (m_connectionId == NO_CONNECTION)
        {
            m_connectionId = m_gateway.openConnection();
            return 0;
        }
        // Unique over both instances and all restarts, as connection ids are.
        const std::uint64_t correlationId =
            (static_cast<std::uint64_t>(m_connectionId) << 32) | (m_queryCount & 0xffffffff);
        const auto message = m_queryCount % 2 == 0 ? encoded<sbe::RiskQuery>([&](sbe::RiskQuery& body) {
            body.correlationId(correlationId).accountId(0).scope(sbe::Scope::BOOK);
        })
                                                   : m_feed.tradeCheck(m_queryCount / 2, correlationId);
        if (!publish(m_connectionId, message))
        {
            return 0;
        }
        m_queries.emplace(correlationId, now);
        ++m_queryCount;
        m_nextQueryNs = now + m_queryIntervalNs;
        return 1;
    }

    bool publish(const std::int32_t connectionId, const std::vector<char>& message)
    {
        const auto result =
            m_gateway.publish(connectionId, RISK_PAYLOAD_ID, reinterpret_cast<const std::uint8_t*>(message.data()),
                              static_cast<std::uint16_t>(message.size()));
        if (result == seqeron::protocol::Publish::Refused)
        {
            throw std::runtime_error("a message was refused for good: does the topology fit?");
        }
        return result == seqeron::protocol::Publish::Published;
    }

    void onRunCompleted(const sbe::RiskRunCompleted& run, const std::int64_t clusterTimestampNs)
    {
        const double latencyMs = static_cast<double>(clusterTimestampNs - m_valuationTimeNs) / 1e6;
        std::printf("run cut=%lld results=%u%s %.1f ms after the cut\n", static_cast<long long>(run.cut()),
                    run.resultCount(), run.status() == sbe::RunStatus::COMPLETED ? "" : " FAILED", latencyMs);
        if (m_isCaughtUp)
        {
            m_latenciesMs.push_back(latencyMs);
        }
    }

    // How long the answer took, or nothing if there is no such query or it has its answer.
    std::optional<double> close(const std::uint64_t correlationId)
    {
        const auto query = m_queries.find(correlationId);
        if (query == m_queries.end())
        {
            std::printf("reply to %llu, which is not open\n", static_cast<unsigned long long>(correlationId));
            return std::nullopt;
        }
        const double latencyMs = static_cast<double>(steadyNanos() - query->second) / 1e6;
        m_queries.erase(query);
        return latencyMs;
    }

    void onReply(const sbe::TradeCheckReply& reply)
    {
        const auto latencyMs = close(reply.correlationId());
        if (!latencyMs)
        {
            return;
        }
        if (reply.status() == sbe::CheckStatus::OK)
        {
            std::printf(
                "check cut=%lld account=%u instrument=%u quantity=%lld VaR %.2f -> %.2f %s, answered in %.1f ms\n",
                static_cast<long long>(reply.cut()), reply.accountId(), reply.instrumentId(),
                static_cast<long long>(reply.quantity()), reply.valueAtRisk99Before(), reply.valueAtRisk99After(),
                sbe::CheckDecision::c_str(reply.decision()), *latencyMs);
        }
        else
        {
            std::printf("check has no result, status %s, %s, answered in %.1f ms\n",
                        sbe::CheckStatus::c_str(reply.status()), sbe::CheckDecision::c_str(reply.decision()),
                        *latencyMs);
        }
    }

    void onReply(const sbe::RiskQueryReply& reply)
    {
        const auto latencyMs = close(reply.correlationId());
        if (!latencyMs)
        {
            return;
        }
        if (reply.status() == sbe::QueryStatus::OK)
        {
            std::printf("book cut=%lld VaR=%.2f ES=%.2f value=%.2f, answered in %.1f ms, %zu queries open\n",
                        static_cast<long long>(reply.cut()), reply.valueAtRisk99(), reply.expectedShortfall975(),
                        reply.value(), *latencyMs, m_queries.size());
        }
        else
        {
            std::printf("book has no result yet, answered in %.1f ms\n", *latencyMs);
        }
    }

    SyntheticFeed m_feed;
    double m_rate;
    std::int64_t m_queryIntervalNs;
    std::string m_fault;

    // Follow from the log, and are alike in both instances.
    std::uint64_t m_onLog = 0;           // messages of the feed that were sequenced
    std::int64_t m_baseTimeNs = 0;       // the first heartbeat, from which expiries count
    std::vector<std::uint64_t> m_orders; // open ones, the oldest first

    bool m_isActive = false;
    bool m_isCaughtUp = false;
    bool m_isClosing = false; // a close is on its way
    std::uint64_t m_next = 0;
    std::int64_t m_streamStartNs = 0;
    std::uint64_t m_streamSent = 0;
    std::int32_t m_connectionId = NO_CONNECTION;
    std::uint64_t m_queryCount = 0;
    std::int64_t m_nextQueryNs = 0;
    std::map<std::uint64_t, std::int64_t> m_queries; // open ones and when they were sent
    std::int64_t m_valuationTimeNs = 0;              // of the run under way
    std::vector<double> m_latenciesMs;
    Gateway m_gateway;
};

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    try
    {
        return Feed().run();
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "# %s\n", error.what());
        return 1;
    }
}
