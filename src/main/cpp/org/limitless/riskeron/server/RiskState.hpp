#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "org/limitless/riskeron/Model.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/Scenarios.hpp"

namespace org::limitless::riskeron::server {

/** An instrument as the log defines it: its expiry is a point in time. */
struct ListedInstrument
{
    InstrumentType type = InstrumentType::Underlying;
    std::uint32_t underlyingId = 0;
    double strike = 0.0;
    double multiplier = 1.0;
    std::int64_t expiryNs = 0;

    bool operator==(const ListedInstrument&) const = default;
};

struct ScenarioParameters
{
    ScenarioDefinition definition;            // its shocks are in the order of underlyingIds
    std::vector<std::uint32_t> underlyingIds; // no id twice
    std::uint32_t runIntervalMs = 0;
};

/** Everything a run takes in. */
struct RiskInputs
{
    std::map<std::uint32_t, ListedInstrument> instruments;
    std::map<std::uint32_t, UnderlyingMarket> market;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::int64_t> positions; // of account and instrument; 0 stays
    std::shared_ptr<const ScenarioParameters> scenarios;                       // null until a set is complete

    /** Whether there is a market and a shock for every instrument held, and a market for every other shock. */
    [[nodiscard]] bool canBeValued() const;

    /** Whether there are positions too, and so something for a run. */
    [[nodiscard]] bool isComplete() const
    {
        return !positions.empty() && canBeValued();
    }
};

/** @param underlying its index in the market */
[[nodiscard]] Instrument instrumentOf(const ListedInstrument& listed, std::uint32_t underlying,
                                      std::int64_t valuationTimeNs);

/** The inputs of a run in the library's terms. */
struct RiskModel
{
    Portfolio portfolio;
    Market market;                         // in the order of the scenario set's underlyings
    std::vector<std::uint32_t> accountIds; // of the portfolio's accounts, ascending
};

/** @param inputs that can be valued */
[[nodiscard]] RiskModel modelOf(const RiskInputs& inputs, std::int64_t valuationTimeNs);

/** What a run is of: the inputs up to a point in the log, valued at a time. */
struct Cut
{
    std::int64_t seqNo = 0; // clusterSeqNo of the last input applied
    std::int64_t valuationTimeNs = 0;
    std::shared_ptr<const RiskInputs> inputs;
    bool isForChecks = false; // made by the leader for trade checks alone: no run is published
};

/** The results of a run, as sequenced. */
struct RiskRun
{
    std::int64_t cut = 0;
    std::int64_t valuationTimeNs = 0;
    std::uint32_t scenarioSetId = 0;
    std::uint16_t modelVersion = 0;
    std::string backend;
    std::map<std::uint32_t, AccountRisk> accounts;
    std::optional<AccountRisk> book;

    [[nodiscard]] std::uint32_t resultCount() const
    {
        return static_cast<std::uint32_t>(accounts.size() + (book ? 1 : 0));
    }
};

/** Of all accounts together, or of one. */
struct RiskSubject
{
    bool isBook = false;
    std::uint32_t accountId = 0;
};

/** Where a reply goes. */
struct Requester
{
    std::int32_t sourceId = 0;
    std::int32_t connectionId = 0;
    std::uint16_t groupMask = 0;
};

/** A query and its answer, fixed when the query was sequenced. */
struct AnsweredQuery
{
    enum class Status : std::uint8_t
    {
        Ok,
        NoResult,
        UnknownAccount
    };

    Requester requester;
    std::uint64_t correlationId = 0;
    RiskSubject subject;
    Status status = Status::NoResult;
    std::int64_t cut = 0;
    std::int64_t valuationTimeNs = 0;
    AccountRisk risk;
};

/** A question what a trade would do. Its answer is the leader's to compute. */
struct TradeCheck
{
    Requester requester;
    std::uint64_t correlationId = 0;
    std::uint32_t accountId = 0;
    std::uint32_t instrumentId = 0;
    std::int64_t quantity = 0;
};

/**
 * The part of RiskServer that every replica holds alike. It changes only through what is on the log, in the log's
 * order: no clock, no result that was not sequenced, nothing about the node. Replicas that differ are fenced at the
 * next snapshot.
 *
 * An input it cannot use is skipped, and the method says so by returning false. All replicas skip the same ones.
 */
class RiskState
{
  public:
    static constexpr std::uint32_t MAX_SCENARIOS = 1'000'000;

    RiskState();

    // Inputs. seqNo is the clusterSeqNo of the message.

    bool onInstrument(std::int64_t seqNo, std::uint32_t instrumentId, const ListedInstrument& instrument);
    bool onMarket(std::int64_t seqNo, std::uint32_t underlyingId, const UnderlyingMarket& market);
    bool onFill(std::int64_t seqNo, std::uint32_t accountId, std::uint32_t instrumentId, std::int64_t quantity);

    /**
     * Replaces the scenarios in use, at once if there are no correlations to wait for.
     *
     * @param parameters       without correlations
     * @param correlationCount how many onCorrelations() is going to bring
     */
    bool onScenarioSet(std::int64_t seqNo, ScenarioParameters parameters, std::uint32_t correlationCount);

    /** @param offset how many correlations of the set came before these */
    bool onCorrelations(std::int64_t seqNo, std::uint32_t setId, std::uint32_t offset, std::span<const double> values);

    /** The cluster's clock. Makes a cut if one is due and the inputs have changed since the last. */
    void onTime(std::int64_t clusterTimeNs);

    // A run.

    /** Discards a run that was not completed. False, and nothing starts, if the cut has a completed run already. */
    bool onRunStarted(RiskRun run);
    bool onResult(std::int64_t cut, const RiskSubject& subject, const AccountRisk& risk);

    /**
     * @param failed the inputs could not be computed: the cut is done, and the last run remains the one to answer from
     * @return whether the run was adopted; false unless all of its results arrived
     */
    bool onRunCompleted(std::int64_t cut, std::uint32_t resultCount, bool failed);

    // Queries.

    void onQuery(std::int64_t seqNo, const Requester& requester, std::uint64_t correlationId,
                 const RiskSubject& subject);
    void onReply(std::int64_t querySeqNo);
    void onCheck(std::int64_t seqNo, const TradeCheck& check);
    void onCheckReply(std::int64_t checkSeqNo);

    /** The newest cut, if it has no completed run yet; else null. */
    [[nodiscard]] const Cut* pendingCut() const
    {
        return m_cut.inputs != nullptr ? &m_cut : nullptr;
    }

    /** The last completed run, or null. */
    [[nodiscard]] const RiskRun* lastRun() const
    {
        return m_lastRun ? &*m_lastRun : nullptr;
    }

    /** Queries without a sequenced reply, by clusterSeqNo. */
    [[nodiscard]] const std::map<std::int64_t, AnsweredQuery>& openQueries() const
    {
        return m_openQueries;
    }

    /** Trade checks without a sequenced reply, by clusterSeqNo. */
    [[nodiscard]] const std::map<std::int64_t, TradeCheck>& openChecks() const
    {
        return m_openChecks;
    }

    /** The clusterSeqNo of the newest input. */
    [[nodiscard]] std::int64_t lastInputSeqNo() const
    {
        return m_lastInputSeqNo;
    }

    /** The present inputs, copied, for trade checks. */
    [[nodiscard]] Cut cutForChecks(std::int64_t valuationTimeNs) const;

    [[nodiscard]] const RiskInputs& inputs() const
    {
        return *m_inputs;
    }

    /** The whole state. Equal states give equal bytes. */
    [[nodiscard]] std::vector<std::uint8_t> serialize() const;

    /** @throws std::runtime_error if the bytes are not from serialize() */
    [[nodiscard]] static RiskState deserialize(std::span<const std::uint8_t> bytes);

  private:
    struct IncomingScenarios
    {
        ScenarioParameters parameters;
        std::uint32_t expected = 0;
        std::vector<double> correlations; // the lower triangle, as sent
    };

    // The inputs, to change: a copy first if a cut was made of them.
    RiskInputs& change(std::int64_t seqNo);

    std::shared_ptr<RiskInputs> m_inputs;
    // Whether a cut has them. Whoever got the cut may still read them, on another thread, when it has its run.
    bool m_isInCut = false;
    std::optional<IncomingScenarios> m_incoming;
    std::int64_t m_lastInputSeqNo = 0;
    Cut m_cut;                       // without inputs once it has a completed run
    std::int64_t m_completedCut = 0; // of the last run completed or failed
    std::optional<RiskRun> m_openRun;
    std::optional<RiskRun> m_lastRun;
    std::map<std::int64_t, AnsweredQuery> m_openQueries;
    std::map<std::int64_t, TradeCheck> m_openChecks;
};

} // namespace org::limitless::riskeron::server
