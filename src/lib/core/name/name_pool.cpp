#include "ink/core/name/name_pool.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <mutex>
#include <utility>

namespace ink::core
{
    namespace
    {
        constexpr std::size_t MaxSlabSize = 1048576U;

        struct BucketCoordinate
        {
                std::size_t Bucket;
                std::size_t Offset;
        };

        constexpr BucketCoordinate locateBucket(std::size_t Index, std::size_t FirstBucketBits, std::size_t FirstBucketSize) noexcept
        {
            const std::size_t Adjusted = Index + FirstBucketSize;
            const unsigned Width = std::bit_width(Adjusted);
            const std::size_t Bucket = static_cast<std::size_t>(Width) - (FirstBucketBits + 1U);
            const std::size_t Offset = Adjusted - (std::size_t{1U} << (Width - 1U));
            return {Bucket, Offset};
        }
    } // namespace

    NamePool& NamePool::instance()
    {
        // Intentionally leaked so interned names and views remain valid throughout static destruction.
        static NamePool* const Instance = new NamePool();
        return *Instance;
    }

    NamePool::NamePool() = default;
    NamePool::~NamePool() = default;

    Name NamePool::findUnlocked(std::string_view Text) const noexcept
    {
        if (Text.empty())
        {
            return NAME_None;
        }
        const auto Entry = Names.find(Text);
        return Entry == Names.end() ? NAME_None : Entry->second;
    }

    std::string_view NamePool::storeBytesUnlocked(std::string_view Text)
    {
        if (ActiveSlab == nullptr || Text.size() > ActiveSlabCapacity - ActiveSlabUsed)
        {
            const std::size_t Capacity = std::max(NextSlabSize, Text.size());
            auto Slab = std::make_unique_for_overwrite<char[]>(Capacity);
            char* Raw = Slab.get();
            ByteSlabs.push_back(std::move(Slab));
            if (Capacity == NextSlabSize)
            {
                ActiveSlab = Raw;
                ActiveSlabUsed = 0U;
                ActiveSlabCapacity = Capacity;
                if (NextSlabSize < MaxSlabSize)
                {
                    NextSlabSize = std::min(NextSlabSize * 2U, MaxSlabSize);
                }
            }
            else
            {
                // Keep the existing active slab for smaller future spellings instead of abandoning its free tail.
                std::memcpy(Raw, Text.data(), Text.size());
                return {Raw, Text.size()};
            }
        }
        char* Destination = ActiveSlab + ActiveSlabUsed;
        std::memcpy(Destination, Text.data(), Text.size());
        ActiveSlabUsed += Text.size();
        return {Destination, Text.size()};
    }

    Name NamePool::intern(std::string_view Text)
    {
        if (Text.empty())
        {
            return NAME_None;
        }
        {
            const std::shared_lock<std::shared_mutex> ReadLock(Mutex);
            const Name Existing = findUnlocked(Text);
            if (Existing.valid())
            {
                return Existing;
            }
        }
        const std::unique_lock<std::shared_mutex> Lock(Mutex);
        const Name Existing = findUnlocked(Text);
        if (Existing.valid())
        {
            return Existing;
        }
        const std::size_t NextIndex = Count.load(std::memory_order_relaxed);
        if (NextIndex >= Name::InvalidIndex)
        {
            return NAME_None;
        }
        const BucketCoordinate Location = locateBucket(NextIndex, FirstBucketBits, FirstBucketSize);
        if (Buckets[Location.Bucket] == nullptr)
        {
            const std::size_t BucketCapacity = FirstBucketSize << Location.Bucket;
            Buckets[Location.Bucket] = new std::string_view[BucketCapacity];
        }
        const std::string_view Stored = storeBytesUnlocked(Text);
        const Name Result(static_cast<Name::IndexType>(NextIndex));
        Buckets[Location.Bucket][Location.Offset] = Stored;
        Names.emplace(Stored, Result);
        Count.store(NextIndex + 1U, std::memory_order_release);
        return Result;
    }

    Name NamePool::find(std::string_view Text) const noexcept
    {
        if (Text.empty())
        {
            return NAME_None;
        }
        const std::shared_lock<std::shared_mutex> Lock(Mutex);
        return findUnlocked(Text);
    }

    std::string_view NamePool::text(Name Value) const noexcept
    {
        const std::size_t Published = Count.load(std::memory_order_acquire);
        if (!Value.valid() || Value.index() >= Published)
        {
            return {};
        }
        const BucketCoordinate Location = locateBucket(Value.index(), FirstBucketBits, FirstBucketSize);
        return Buckets[Location.Bucket][Location.Offset];
    }

    bool NamePool::contains(Name Value) const noexcept
    {
        return Value.valid() && Value.index() < Count.load(std::memory_order_acquire);
    }

    std::size_t NamePool::size() const noexcept
    {
        return Count.load(std::memory_order_acquire);
    }
} // namespace ink::core
