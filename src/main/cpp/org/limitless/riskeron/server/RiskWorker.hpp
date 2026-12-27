#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "org/limitless/riskeron/Backend.hpp"
#include "org/limitless/riskeron/RiskEngine.hpp"
#include "org/limitless/riskeron/ScenarioPricer.hpp"
#include "org/limitless/riskeron/server/RiskState.hpp"
#include "org/limitless/riskeron/server/ScenarioBook.hpp"

namespace org::limitless::riskeron::server {

/** From which relative move on a price counts for trade checks. ScenarioBook says what that leaves them off by. */
inline constexpr double PRICE_LIMIT = 0.0005;

/** What a cut lacks for a ScenarioBook: the accounts and orders when it was given to the worker. */
struct CheckContext
{
    std::shared_ptr<const Accounts> accounts; // null for no book
    OpenOrders::Quantities open;
};

/** A computed run that is not on the log yet. */
struct RunOutput
{
    std::uint64_t term = 0; // as given to submit()
    std::int64_t cut = 0;
    std::int64_t valuationTimeNs = 0;
    std::uint32_t scenarioSetId = 0;
    std::string failure; // why the inputs could not be computed; empty if they were
    std::vector<std::uint32_t> accountIds;
    RiskReport report;                                   // its accounts are in the order of accountIds
    bool isForChecks = false;                            // as the cut was; then without a report
    std::unique_ptr<ScenarioBook> book;                  // to answer trade checks from; null if there is a failure
    std::shared_ptr<const ScenarioParameters> scenarios; // that it was asked to use
};

/** Computes cuts for the leader, away from the thread that serves the log. */
class Worker
{
  public:
    virtual ~Worker() = default;

    /** Queues a cut in place of one still waiting. The context is for its ScenarioBook. */
    virtual void submit(const Cut& cut, const CheckContext& context, std::uint64_t term) = 0;

    /** The next finished run, or nothing. Does not wait. */
    virtual std::optional<RunOutput> poll() = 0;
};

using BackendFactory = std::function<std::unique_ptr<Backend>()>;

/** Computes one cut after another on the calling thread. Keeps the scenarios between cuts with the same set. */
class CutCalculator
{
  public:
    /** @param createBackend the preferred backend; FastCpuBackend takes over for good once it fails */
    explicit CutCalculator(const BackendFactory& createBackend);

    [[nodiscard]] RunOutput compute(const Cut& cut, const CheckContext& context, std::uint64_t term);

  private:
    PnlMatrix pnl(const RiskModel& model);

    std::unique_ptr<Backend> m_backend;
    bool m_isFallback = false;
    std::shared_ptr<const ScenarioParameters> m_parameters; // of m_scenarios
    std::shared_ptr<const ScenarioSet> m_scenarios;
    std::shared_ptr<const ScenarioPricer> m_pricer; // of the same
};

/** A Worker with a thread of its own, on which the backend is created and used. */
class ThreadedWorker final : public Worker
{
  public:
    explicit ThreadedWorker(BackendFactory createBackend);

    /** Waits for the computation under way. */
    ~ThreadedWorker() override;

    void submit(const Cut& cut, const CheckContext& context, std::uint64_t term) override;
    std::optional<RunOutput> poll() override;

  private:
    struct Job
    {
        Cut cut;
        CheckContext context;
        std::uint64_t term;
    };

    void run(const BackendFactory& createBackend);

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::optional<Job> m_waiting;
    std::optional<RunOutput> m_finished; // a newer one replaces one not polled
    bool m_stopping = false;
    std::thread m_thread; // last, so that it starts when the rest is there
};

} // namespace org::limitless::riskeron::server
