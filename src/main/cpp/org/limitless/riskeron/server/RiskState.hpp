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
#include "org/limitless/riskeron/server/Accounts.hpp"
#include "org/limitless/riskeron/server/Markets.hpp"
#include "org/limitless/riskeron/server/OpenOrders.hpp"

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
    std::map<std::uint32_t, double> futurePrices;                              // by instrument, only of futures
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::int64_t> positions; // of account and instrument; 0 stays
    std::shared_ptr<const ScenarioParameters> scenarios;                       // null until a set is complete

    /** Whether every instrument held can be valued, and there is a market for every shock. */
    [[nodiscard]] bool canBeValued() const;

    /** Whether there are scenarios with a shock for the instrument, and a price if it is a future. */
    [[nodiscard]] bool canBeValued(const std::uint32_t instrumentId) const
    {
        return hasShock(instrumentId) && hasPrice(instrumentId);
    }

    /** @param instrumentId one that is defined, here and below */
    [[nodiscard]] bool hasShock(std::uint32_t instrumentId) const;

    /** False only for a future that has had no price. */
    [[nodiscard]] bool hasPrice(std::uint32_t instrumentId) const;
};

/**
 * @param underlying  its index in the market
 * @param futurePrice ignored unless it is a future
 */
[[nodiscard]] Instrument instrumentOf(const ListedInstrument& listed, std::uint32_t underlying,
                                      std::int64_t valuationTimeNs, double futurePrice);

/** Of the instrument with this id. */
[[nodiscard]] Instrument instrumentOf(const RiskInputs& inputs, std::uint32_t instrumentId, std::uint32_t underlying,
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

/** A question what a trade would do, or whether an order may be opened. Its answer is the leader's to compute. */
struct TradeCheck
{
    Requester requester;
    std::uint64_t correlationId = 0;
    std::uint32_t accountId = 0;
    std::uint32_t instrumentId = 0;
    std::int64_t quantity = 0;
    std::optional<std::uint64_t> orderId; // of an order to open; none for a question alone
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

    /** @param marketId where it is traded, or nothing if that is not known */
    bool onInstrument(std::int64_t seqNo, std::uint32_t instrumentId, const ListedInstrument& instrument,
                      std::optional<std::uint32_t> marketId = std::nullopt);
    bool onMarket(std::int64_t seqNo, std::uint32_t underlyingId, const UnderlyingMarket& market);
    bool onFuturePrice(std::int64_t seqNo, std::uint32_t instrumentId, double price);
    bool onFill(std::int64_t seqNo, std::uint32_t accountId, std::uint32_t instrumentId, std::int64_t quantity,
                std::optional<std::uint64_t> orderId = std::nullopt);

    /**
     * Replaces the scenarios in use, at once if there are no correlations to wait for.
     *
     * @param parameters       without correlations
     * @param correlationCount how many onCorrelations() is going to bring
     */
    bool onScenarioSet(std::int64_t seqNo, ScenarioParameters parameters, std::uint32_t correlationCount);

    /** @param offset how many correlations of the set came before these */
    bool onCorrelations(std::int64_t seqNo, std::uint32_t setId, std::uint32_t offset, std::span<const double> values);

    // Accounts. They change no figure, so they make no cut due. A fill counts whatever they say.

    bool onAccount(std::uint32_t accountId, const AccountDefinition& definition);
    bool onBookLimits(const RiskLimits& limits);
    void onStatus(const RiskSubject& subject, TradingStatus status);

    // Markets. They change no figure either. A time is that of the message on the log.

    /**
     * @param underlyingId nothing for the whole market
     * @param sinceNs      by the market's clock
     */
    void onMarketState(std::uint32_t marketId, std::optional<std::uint32_t> underlyingId, MarketState state,
                       std::int64_t sinceNs, std::int64_t clusterTimeNs);

    /** A price from the market was sequenced. */
    void onPriceFrom(std::uint32_t marketId, std::int64_t clusterTimeNs);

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

    /** @param accepted opens the order, if the check was for one */
    void onCheckReply(std::int64_t checkSeqNo, bool accepted = false);

    /** Closes an order, or keeps it from being opened if its check has no reply yet. */
    void onOrderClosed(std::uint64_t orderId);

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

    /** What inputs().canBeValued() says, without looking through them. */
    [[nodiscard]] bool canBeValued() const
    {
        return m_canBeValued;
    }

    [[nodiscard]] const Accounts& accounts() const
    {
        return m_accounts;
    }

    [[nodiscard]] const Markets& markets() const
    {
        return m_markets;
    }

    /** Of the market of an instrument; unknown if it is not defined. */
    [[nodiscard]] MarketStatus marketOf(std::uint32_t instrumentId) const;

    /** The least open state of what the account or the book holds, and the longest that one was not heard. */
    [[nodiscard]] MarketStatus marketOf(const RiskSubject& subject) const;

    [[nodiscard]] const OpenOrders& orders() const
    {
        return m_orders;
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

    void install(std::int64_t seqNo, ScenarioParameters parameters);

    // Where the instrument is traded and on what, or nothing if the market is not known.
    [[nodiscard]] std::optional<Markets::Part> partOf(std::uint32_t instrumentId) const;
    void countHeld();

    std::shared_ptr<RiskInputs> m_inputs;
    // Of the inputs. Not in a snapshot, because it follows from them. Every change that can affect it updates it: a new
    // price of a known underlying or a fill of a known position cannot, and those are nearly all there are.
    bool m_canBeValued = false;
    // Whether a cut has them. Whoever got the cut may still read them, on another thread, when it has its run.
    bool m_isInCut = false;
    Accounts m_accounts; // not in the inputs: a run does without them
    OpenOrders m_orders; // nor are these
    Markets m_markets;   // nor these
    // How many positions there are in each part of a market, for the book: to look through them all takes too long. Not
    // in a snapshot, because it follows from the rest.
    std::map<std::optional<Markets::Part>, std::uint32_t> m_heldIn;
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
