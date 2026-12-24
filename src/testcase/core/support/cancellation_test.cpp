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
        EXPECT_FALSE(Empty.valid());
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

    // Moving a CancellationSource transfers shared state cleanly while leaving the moved-from source inert and safe to query or cancel.
    TEST(CancellationTokenTest, MovedFromSourceIsSafeAndTransferredSourceCancelsTokens)
    {
        CancellationSource Original;
        const CancellationToken Token = Original.token();
        ASSERT_TRUE(Token.valid());
        EXPECT_FALSE(Token.isCancelled());

        CancellationSource Moved(std::move(Original));
        EXPECT_FALSE(Original.isCancelled());
        Original.cancel();
        EXPECT_FALSE(Original.isCancelled());
        EXPECT_FALSE(Token.isCancelled());
        EXPECT_FALSE(Original.token().valid());

        Moved.cancel();
        EXPECT_TRUE(Moved.isCancelled());
        EXPECT_TRUE(Token.isCancelled());
    }
} // namespace ink::core::test
