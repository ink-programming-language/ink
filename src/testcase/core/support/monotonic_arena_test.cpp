#include "ink/core/support/monotonic_arena.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>

namespace ink::core::test
{
    static_assert(MonotonicByteArenaConfig{}.InitialSlabBytes == MonotonicByteArenaConfig::DefaultInitialSlabBytes);
    static_assert(MonotonicByteArenaConfig{}.MaxSlabBytes == MonotonicByteArenaConfig::DefaultMaxSlabBytes);
    static_assert(MonotonicByteArenaConfig{}.SlabGrowthFactor == MonotonicByteArenaConfig::DefaultSlabGrowthFactor);

    // MonotonicByteArena clamps extreme configs, rejects unrepresentable requests without mutating slabs, preserves active free space on oversized allocations, and keeps addresses stable across moves.
    TEST(MonotonicByteArenaTest, ClampsConfigsPreservesActiveSlabsAndSurvivesMoves)
    {
        constexpr auto Maximum = std::numeric_limits<std::size_t>::max();
        MonotonicByteArena Arena(MonotonicByteArenaConfig{64U, 64U, 1U});
        auto* First = static_cast<std::byte*>(Arena.allocateRaw(8U, 1U));
        ASSERT_NE(First, nullptr);

        // Oversized allocations and rejected allocations leave the active slab tail intact.
        auto* Large = static_cast<std::byte*>(Arena.allocateRaw(128U, 16U));
        ASSERT_NE(Large, nullptr);
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Large) % 16U, 0U);
        Large[0] = std::byte{0x5A};

        EXPECT_EQ(Arena.allocateRaw(1U, Maximum), nullptr);
        EXPECT_EQ(Arena.allocateRaw(Maximum, 64U), nullptr);
        EXPECT_EQ(Arena.allocateRaw(std::numeric_limits<std::ptrdiff_t>::max(), 128U), nullptr);

        auto* Tail = static_cast<std::byte*>(Arena.allocateRaw(56U, 1U));
        ASSERT_EQ(Tail, First + 8U);
        EXPECT_EQ(Large[0], std::byte{0x5A});

        // Extreme growth factor clamps cleanly to MaxSlabBytes without multiplying into overflow.
        MonotonicByteArena Capped(MonotonicByteArenaConfig{8U, 12U, Maximum});
        ASSERT_NE(Capped.allocateRaw(8U, 1U), nullptr);
        auto* Grown = static_cast<std::byte*>(Capped.allocateRaw(8U, 1U));
        ASSERT_NE(Grown, nullptr);
        EXPECT_EQ(Capped.allocateRaw(4U, 1U), Grown + 8U);

        // Zero-sized config clamps safely, empty copies return empty views, and moves preserve existing pointers.
        MonotonicByteArena Tiny(MonotonicByteArenaConfig{0U, 0U, 0U});
        EXPECT_TRUE(Tiny.copyString({}).empty());
        const std::string_view Saved = Tiny.copyString("stable-view");
        EXPECT_EQ(Saved, "stable-view");
        MonotonicByteArena Moved(std::move(Tiny));
        EXPECT_EQ(Saved, "stable-view");
        EXPECT_EQ(Moved.copyString("next"), "next");
        EXPECT_EQ(Saved, "stable-view");
    }
} // namespace ink::core::test
