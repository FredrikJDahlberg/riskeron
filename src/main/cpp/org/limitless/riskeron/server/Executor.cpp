#include "org/limitless/riskeron/server/Executor.hpp"

#include <algorithm>
#include <utility>

namespace org::limitless::riskeron::server {

ThreadPool::ThreadPool(const unsigned threadCount)
{
    const unsigned count = threadCount != 0 ? threadCount : std::max(1u, std::thread::hardware_concurrency() / 2);
    m_threads.reserve(count);
    for (unsigned i = 0; i < count; ++i)
    {
        m_threads.emplace_back([this] { run(); });
    }
}

ThreadPool::~ThreadPool()
{
    {
        const std::lock_guard lock(m_mutex);
        m_stopping = true;
    }
    m_wake.notify_all();
    for (auto& thread : m_threads)
    {
        thread.join();
    }
}

void ThreadPool::submit(Step step)
{
    {
        const std::lock_guard lock(m_mutex);
        m_waiting.push_back(std::move(step));
    }
    m_wake.notify_one();
}

void ThreadPool::run()
{
    std::unique_lock lock(m_mutex);
    while (true)
    {
        m_wake.wait(lock, [this] { return m_stopping || !m_waiting.empty(); });
        if (m_stopping)
        {
            return;
        }
        Step step = std::move(m_waiting.front());
        m_waiting.pop_front();
        lock.unlock();
        const bool hasMore = step();
        if (!hasMore)
        {
            step = nullptr; // what it holds may take a while to free
        }
        lock.lock();
        if (hasMore)
        {
            m_waiting.push_back(std::move(step)); // this thread takes the next one, so no other need wake
        }
    }
}

} // namespace org::limitless::riskeron::server
