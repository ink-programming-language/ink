#include "ink/core/name/name_pool.h"

#include <mutex>

namespace ink::core
{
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

    bool NamePool::containsUnlocked(Name Value) const noexcept
    {
        return Value.valid() && Value.index() < Spellings.size();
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
        if (Spellings.size() >= Name::InvalidIndex)
        {
            return NAME_None;
        }
        const Name Result(static_cast<Name::IndexType>(Spellings.size()));
        Spellings.emplace_back(Text);
        Names.emplace(std::string_view(Spellings.back()), Result);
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
        const std::shared_lock<std::shared_mutex> Lock(Mutex);
        return containsUnlocked(Value) ? std::string_view(Spellings[Value.index()]) : std::string_view{};
    }

    bool NamePool::contains(Name Value) const noexcept
    {
        const std::shared_lock<std::shared_mutex> Lock(Mutex);
        return containsUnlocked(Value);
    }

    std::size_t NamePool::size() const noexcept
    {
        const std::shared_lock<std::shared_mutex> Lock(Mutex);
        return Spellings.size();
    }
} // namespace ink::core
