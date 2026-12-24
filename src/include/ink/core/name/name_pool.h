#ifndef INK_CORE_NAME_POOL_H
#define INK_CORE_NAME_POOL_H

#include "ink/core/name/name.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::core
{
    // Owns one process-wide, immortal copy of each spelling. Names and text views survive
    // all insertions and remain valid for the entire process lifetime.
    // Input is already validated/normalized by the frontend; interning compares bytes.
    // text(), contains(), and size() are lock-free via a monotonic segmented bucket table;
    // intern() and find() synchronize lookup/insertion via a shared/exclusive mutex.
    class NamePool final
    {
        public:
            static NamePool& instance();

            NamePool(const NamePool&) = delete;
            NamePool& operator=(const NamePool&) = delete;
            NamePool(NamePool&&) = delete;
            NamePool& operator=(NamePool&&) = delete;

            // Empty input or exhausted index space returns NAME_None.
            Name intern(std::string_view Text);
            // Missing or empty spellings return NAME_None without interning.
            Name find(std::string_view Text) const noexcept;
            // Invalid/out-of-range handles return an empty view without locking.
            std::string_view text(Name Value) const noexcept;
            bool contains(Name Value) const noexcept;
            std::size_t size() const noexcept;

        private:
            static constexpr std::size_t FirstBucketBits = 8U;
            static constexpr std::size_t FirstBucketSize = std::size_t{1U} << FirstBucketBits;
            // 25 geometric buckets cover indices 0 .. (2^33 - 257), exceeding Name::InvalidIndex.
            static constexpr std::size_t BucketCount = 25U;

            NamePool();
            ~NamePool();

            Name findUnlocked(std::string_view Text) const noexcept;
            std::string_view storeBytesUnlocked(std::string_view Text);

            mutable std::shared_mutex Mutex;
            std::atomic<std::size_t> Count{0U};
            // Each bucket pointer and slot is initialized strictly before Count publishes it.
            std::array<std::string_view*, BucketCount> Buckets{};
            // Monotonic byte slabs own the underlying characters with permanently stable addresses.
            std::vector<std::unique_ptr<char[]>> ByteSlabs;
            char* ActiveSlab = nullptr;
            std::size_t ActiveSlabUsed = 0U;
            std::size_t ActiveSlabCapacity = 0U;
            std::size_t NextSlabSize = 16384U;
            std::unordered_map<std::string_view, Name> Names;
    };
} // namespace ink::core

#endif
