#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "org/limitless/riskeron/server/RiskState.hpp"
#include "org/limitless/riskeron/server/RiskWorker.hpp"

namespace org::limitless::riskeron::server {

/** Changes whenever the same inputs can give other figures by more than rounding. */
inline constexpr std::uint16_t MODEL_VERSION = 1;

/** A sequenced message, valid only during the call it is passed to. */
struct LogMessage
{
    std::int64_t clusterSeqNo = 0;
    std::int32_t sourceId = 0;
    std::int32_t connectionId = 0;
    std::uint16_t groupMask = 0;
    std::span<const char> bytes; // with its SBE message header
    std::int64_t clusterTimeNs = 0;
};

struct CheckAnswer
{
    enum class Status : std::uint8_t
    {
        Ok,
        NoResult,
        UnknownInstrument,
        NoShock,
        NoPrice
    };

    Status status = Status::NoResult;
    std::int64_t cut = 0;
    std::int64_t valuationTimeNs = 0;
    TradeImpact impact;
    Decision decision;
};

/** The way to the log. Both return false if the message was not taken and is to be offered again. */
class LogPublisher
{
  public:
    virtual ~LogPublisher() = default;

    virtual bool publish(std::span<const char> message) = 0;
    virtual bool reply(const Requester& requester, std::span<const char> message) = 0;
};

/**
 * One replica of the risk server, without its connection to the cluster. Every replica applies the log to a RiskState.
 * The leader's also has the newest cut computed, publishes the run, and answers queries and trade checks.
 *
 * What the leader has sent is remembered only here, and forgotten when it loses the lead: the next leader sends
 * whatever the log then lacks. Single-threaded, but for the threads of the worker
 * and of the pricing.
 */
class RiskServer
{
  public:
    /**
     * @param sourceId the server's own; runs from others are skipped
     * @param worker   computes the runs. It, pricing and publisher must outlive this
     * @param pricing  works out what new prices do to the figures for trade checks
     */
    RiskServer(std::int32_t sourceId, Worker& worker, Executor& pricing, LogPublisher& publisher);

    // From the log, in its order.

    void onMessage(const LogMessage& message);
    void onTime(std::int64_t clusterTimeNs);

    void onLeadershipChanged(bool leading);

    /** The log has been read up to where it was at the start. Only then is it worth keeping the live figures. */
    void onCaughtUp();

    /**
     * Does what the leader has to do, and what every replica does to be ready to lead.
     *
     * @return how much was done, 0 for nothing
     */
    int doWork();

    // Snapshots.

    static constexpr std::uint32_t SNAPSHOT_FORMAT = 5;

    /** Writes the record with this index. @return its length, or 0 after the last */
    std::int32_t onSnapshot(std::span<std::uint8_t> buffer, std::int32_t recordIndex);
    void onRestore(std::span<const std::uint8_t> record, std::int32_t recordIndex);

    [[nodiscard]] const RiskState& state() const
    {
        return m_state;
    }

    /** Messages skipped because they were malformed or unusable. Local to this process: a restart starts at 0. */
    [[nodiscard]] std::uint64_t skipped() const
    {
        return m_skipped;
    }

  private:
    bool apply(const LogMessage& message);
    void encode(const RunOutput& output);

    // Has the book make a change that the state has made. If it cannot, it is given up, and the next check asks for
    // another: it must never be left behind.
    template<typename Change>
    void updateBook(Change&& change);
    void updateBookOrders(std::uint32_t accountId, std::uint32_t instrumentId);

    void forgetBookOfOtherScenarios();
    [[nodiscard]] bool needsBook() const;
    int keepBook();
    void askForBook();
    void adopt(RunOutput& output);
    int answerCheck();
    int answerQuery();
    // Up to which message the book has every price.
    [[nodiscard]] std::int64_t cutOfBook() const;

    // Nothing while it has to wait for a book, which it asks for if none is on its way.
    std::optional<CheckAnswer> answerTo(const TradeCheck& check);
    std::optional<CheckAnswer> figuresOf(const TradeCheck& check);

    // The orders that this leader has accepted but whose replies are not on the log yet. Without them, two checks that
    // are answered before the first reply is on the log would each find room for itself alone.
    const OpenOrders& acceptedOrders();
    // Those and the ones of the state.
    OpenQuantity openQuantityOf(std::uint32_t accountId, std::uint32_t instrumentId);
    CheckContext contextOfChecks();

    // A book follows the log in everything but time, so it has to be replaced now and then. To make one takes several
    // times as long as a run, which would wait for it.
    static constexpr std::int64_t BOOK_AGE_NS = 10'000'000'000;
    static constexpr std::int64_t NOTHING = std::numeric_limits<std::int64_t>::min();

    std::int32_t m_sourceId;
    Worker& m_worker;
    Executor& m_pricing;
    LogPublisher& m_publisher;
    RiskState m_state;
    std::uint64_t m_skipped = 0;
    std::int64_t m_clusterTimeNs = 0; // 0 until the first heartbeat, also after a restore

    // Every replica keeps the live figures, so that a new leader has them at once. They are not replicated: each has
    // its own, by its own time.
    // Null, or of the present scenarios and up to date with the state but for its time and prices being worked out. The
    // worker makes it, and it follows the log from there.
    std::unique_ptr<ScenarioBook> m_book;
    std::shared_ptr<const ScenarioParameters> m_bookScenarios;
    bool m_isBookDue = false;      // one was asked for, for checks alone
    bool m_bookFailed = false;     // and could not be made
    std::int64_t m_nextBookNs = 0; // after a failure not before this, unless a check needs one
    bool m_isCaughtUp = false;
    std::shared_ptr<const Accounts> m_accountsNow; // a copy for the worker; null once an account is defined

    // The leader's.
    bool m_leading = false;
    std::uint64_t m_term = 0;                // counts changes of the lead, to tell what was computed before one
    std::int64_t m_submittedCut = NOTHING;   // newest cut given to the worker in this term
    std::int64_t m_repliedQuery = NOTHING;   // newest query answered in this term
    std::vector<std::vector<char>> m_outbox; // the messages of a run
    std::size_t m_sent = 0;                  // how many of them are published

    std::int64_t m_repliedCheck = NOTHING; // newest trade check answered in this term
    std::set<std::int64_t> m_accepted;     // checks for orders accepted in this term, until they have their replies
    OpenOrders m_acceptedOrders;           // of those

    std::vector<std::uint8_t> m_snapshot; // being written or restored
};

} // namespace org::limitless::riskeron::server
