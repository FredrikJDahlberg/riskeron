#include "org/limitless/riskeron/server/Executor.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

#include <gtest/gtest.h>

namespace org::limitless::riskeron::server {
namespace {

TEST(ThreadPoolTest, RepeatsEachStepUntilThereIsNoMore)
{
    std::atomic<int> count = 0;
    std::promise<void> done;
    ThreadPool pool(3);
    EXPECT_EQ(pool.width(), 3u);
    for (int i = 0; i < 50; ++i)
    {
        pool.submit([&, left = 20]() mutable {
            if (count.fetch_add(1) == 999)
            {
                done.set_value();
            }
            return --left > 0;
        });
    }
    ASSERT_EQ(done.get_future().wait_for(std::chrono::seconds(30)), std::future_status::ready);
}

TEST(ThreadPoolTest, LongWorkLetsShortWorkPass)
{
    std::atomic<bool> isShortDone = false;
    std::promise<void> done;
    ThreadPool pool(1);
    pool.submit([&] {
        if (isShortDone)
        {
            done.set_value();
            return false;
        }
        return true; // for ever, if it did not take turns
    });
    pool.submit([&] {
        isShortDone = true;
        return false;
    });
    ASSERT_EQ(done.get_future().wait_for(std::chrono::seconds(30)), std::future_status::ready);
}

TEST(ThreadPoolTest, DropsWhatIsLeftWhenItEnds)
{
    const auto held = std::make_shared<int>(0);
    {
        ThreadPool pool(2);
        for (int i = 0; i < 10; ++i)
        {
            pool.submit([held] {
                std::this_thread::yield();
                return true;
            });
        }
    }
    EXPECT_EQ(held.use_count(), 1);
}

} // namespace
} // namespace org::limitless::riskeron::server
