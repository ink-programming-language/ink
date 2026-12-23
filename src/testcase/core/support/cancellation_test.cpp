#include "ink/core/support/cancellation.h"

#include <gtest/gtest.h>

#include <atomic>
#include <thread>

namespace ink::core::test
{
    // A default-constructed empty CancellationToken never reports cancellation.
    TEST(CancellationTokenTest, EmptyTokenIsNeverCancelled)
    {
        const CancellationToken Empty;
        EXPECT_EQ(Empty.Flag, nullptr);
        EXPECT_FALSE(Empty.isCancelled());
    }

    // CancellationSource transitions monotonically from false to true across all copied tokens and threads.
    TEST(CancellationTokenTest, PropagatesMonotonicCancellationAcrossThreads)
    {
        CancellationSource Source;
        const CancellationToken FirstToken = Source.token();
        const CancellationToken SecondToken = FirstToken;
        EXPECT_FALSE(Source.isCancelled());
        EXPECT_FALSE(FirstToken.isCancelled());
        EXPECT_FALSE(SecondToken.isCancelled());

        std::atomic<bool> Observed{false};
        std::thread Worker(
            [&]()
            {
                while (!FirstToken.isCancelled())
                {
                    std::this_thread::yield();
                }
                Observed.store(true, std::memory_order_release);
            });

        Source.cancel();
        Worker.join();
        EXPECT_TRUE(Observed.load(std::memory_order_acquire));
        EXPECT_TRUE(Source.isCancelled());
        EXPECT_TRUE(FirstToken.isCancelled());
        EXPECT_TRUE(SecondToken.isCancelled());
    }
} // namespace ink::core::test
