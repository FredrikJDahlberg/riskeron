#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace org::limitless::riskeron::server {

/** Does work away from the thread that hands it over. */
class Executor
{
  public:
    /** Does a part of the work. It must not throw. @return whether there is more to do */
    using Step = std::function<bool()>;

    virtual ~Executor() = default;

    /** Calls it until it returns false, never twice at once. */
    virtual void submit(Step step) = 0;

    /** How many steps can be done at the same time, at least 1. */
    [[nodiscard]] virtual unsigned width() const = 0;
};

/** An Executor with threads of its own. Work takes turns after each step, so that much of it does not hold up little.
 */
class ThreadPool final : public Executor
{
  public:
    /** @param threadCount 0 for half of the hardware threads: the log and the runs need some too */
    explicit ThreadPool(unsigned threadCount = 0);

    /** Waits for the steps under way and drops the rest. */
    ~ThreadPool() override;

    void submit(Step step) override;

    [[nodiscard]] unsigned width() const override
    {
        return static_cast<unsigned>(m_threads.size());
    }

  private:
    void run();

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::deque<Step> m_waiting;
    bool m_stopping = false;
    std::vector<std::thread> m_threads;
};

} // namespace org::limitless::riskeron::server
