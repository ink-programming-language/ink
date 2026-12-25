#include "ink/sema/resolve/hygiene_table.h"

#include "ink/core/support/core_define.h"

#include <algorithm>
#include <limits>
#include <unordered_set>

namespace ink::sema
{
    HygieneTable::HygieneTable() = default;

    std::uint32_t HygieneTable::allocateScopeMark() noexcept
    {
        if (NextScopeMark == std::numeric_limits<std::uint32_t>::max())
        {
            INK_PANIC("HygieneTable exhausted scope mark space");
        }
        return NextScopeMark++;
    }

    std::uint32_t HygieneTable::allocateExpansionMark() noexcept
    {
        if (NextExpansionMark == std::numeric_limits<std::uint32_t>::max())
        {
            INK_PANIC("HygieneTable exhausted expansion mark space");
        }
        return NextExpansionMark++;
    }

    std::size_t HygieneTable::internMarkNode(std::size_t Parent, HygieneMark Mark)
    {
        const auto Key = std::make_tuple(Parent, Mark.IsExpansionMark, Mark.MarkValue);
        if (const auto Found = PrefixIndex.find(Key); Found != PrefixIndex.end())
        {
            return Found->second;
        }
        const std::size_t NewIndex = MarkArena.size();
        MarkArena.push_back(MarkNode{Parent, Mark});
        PrefixIndex.emplace(Key, NewIndex);
        return NewIndex;
    }

    HygieneId HygieneTable::rootHygieneForModule(ModuleId Module)
    {
        if (const auto Found = ModuleRootHygiene.find(Module.Index); Found != ModuleRootHygiene.end())
        {
            return Found->second;
        }
        const HygieneMark RootMark{false, allocateScopeMark()};
        const std::array<HygieneMark, 1> Marks = {RootMark};
        const HygieneId Id = intern(Module, Marks, false, 0U);
        ModuleRootHygiene[Module.Index] = Id;
        return Id;
    }

    HygieneId HygieneTable::intern(ModuleId OriginModule, std::span<const HygieneMark> Marks, bool IsCallSite, std::uint32_t LastExpansionMark)
    {
        std::size_t Tail = 0U;
        for (const HygieneMark& Mark : Marks)
        {
            Tail = internMarkNode(Tail, Mark);
        }
        const HygieneId Id{static_cast<std::uint32_t>(Entries.size())};
        Entries.push_back(HygieneEntry{OriginModule, IsCallSite, LastExpansionMark, Tail, Marks.size()});
        return Id;
    }

    HygieneId HygieneTable::appendScopeMark(HygieneId Base, std::uint32_t ScopeMark)
    {
        INK_CHECK(Base.valid() && Base.Index < Entries.size());
        const HygieneEntry& BaseEntry = Entries[Base.Index];
        const std::size_t NewTail = internMarkNode(BaseEntry.Tail, HygieneMark{false, ScopeMark});
        const HygieneId Id{static_cast<std::uint32_t>(Entries.size())};
        Entries.push_back(HygieneEntry{BaseEntry.OriginModule, BaseEntry.IsCallSite, BaseEntry.LastExpansionMark, NewTail, BaseEntry.MarksCount + 1U});
        return Id;
    }

    HygieneId HygieneTable::appendExpansionMark(HygieneId Base, HygieneId ExpansionSiteBase, std::uint32_t ExpansionMark, bool ForceCallSite)
    {
        INK_CHECK(Base.valid() && Base.Index < Entries.size());
        if (ForceCallSite)
        {
            INK_CHECK(ExpansionSiteBase.valid() && ExpansionSiteBase.Index < Entries.size());
            const HygieneEntry& SiteEntry = Entries[ExpansionSiteBase.Index];
            const HygieneId Id{static_cast<std::uint32_t>(Entries.size())};
            Entries.push_back(HygieneEntry{SiteEntry.OriginModule, true, ExpansionMark, SiteEntry.Tail, SiteEntry.MarksCount});
            return Id;
        }
        const HygieneEntry& BaseEntry = Entries[Base.Index];
        const std::size_t NewTail = internMarkNode(BaseEntry.Tail, HygieneMark{true, ExpansionMark});
        const HygieneId Id{static_cast<std::uint32_t>(Entries.size())};
        Entries.push_back(HygieneEntry{BaseEntry.OriginModule, false, ExpansionMark, NewTail, BaseEntry.MarksCount + 1U});
        return Id;
    }

    const HygieneEntry& HygieneTable::get(HygieneId Id) const noexcept
    {
        INK_CHECK(Id.valid() && Id.Index < Entries.size());
        return Entries[Id.Index];
    }

    std::vector<HygieneMark> HygieneTable::marksOf(HygieneId Id) const
    {
        if (!Id.valid() || Id.Index >= Entries.size())
        {
            return {};
        }
        const HygieneEntry& Entry = Entries[Id.Index];
        std::vector<HygieneMark> Result;
        Result.reserve(Entry.MarksCount);
        for (std::size_t Cursor = Entry.Tail; Cursor != 0U; Cursor = MarkArena[Cursor].Parent)
        {
            Result.push_back(MarkArena[Cursor].Mark);
        }
        std::ranges::reverse(Result);
        return Result;
    }

    bool HygieneTable::isSubsetCompatible(HygieneId DeclHygiene, HygieneId RefHygiene) const noexcept
    {
        if (!DeclHygiene.valid() || !RefHygiene.valid())
        {
            return true;
        }
        if (DeclHygiene == RefHygiene)
        {
            return true;
        }
        const HygieneEntry& DeclEntry = Entries[DeclHygiene.Index];
        const HygieneEntry& RefEntry = Entries[RefHygiene.Index];
        if (DeclEntry.MarksCount > RefEntry.MarksCount)
        {
            return false;
        }
        for (std::size_t DeclCur = DeclEntry.Tail; DeclCur != 0U; DeclCur = MarkArena[DeclCur].Parent)
        {
            const HygieneMark Needed = MarkArena[DeclCur].Mark;
            bool Found = false;
            for (std::size_t RefCur = RefEntry.Tail; RefCur != 0U; RefCur = MarkArena[RefCur].Parent)
            {
                if (MarkArena[RefCur].Mark == Needed)
                {
                    Found = true;
                    break;
                }
            }
            if (!Found)
            {
                return false;
            }
        }
        return true;
    }

    bool HygieneTable::sameExpansionContext(HygieneId Left, HygieneId Right) const noexcept
    {
        if (!Left.valid() || !Right.valid())
        {
            return !Left.valid() && !Right.valid();
        }
        if (Left == Right)
        {
            return true;
        }
        std::vector<std::uint32_t> LeftExp;
        std::vector<std::uint32_t> RightExp;
        for (std::size_t Cur = Entries[Left.Index].Tail; Cur != 0U; Cur = MarkArena[Cur].Parent)
        {
            if (MarkArena[Cur].Mark.IsExpansionMark)
            {
                LeftExp.push_back(MarkArena[Cur].Mark.MarkValue);
            }
        }
        for (std::size_t Cur = Entries[Right.Index].Tail; Cur != 0U; Cur = MarkArena[Cur].Parent)
        {
            if (MarkArena[Cur].Mark.IsExpansionMark)
            {
                RightExp.push_back(MarkArena[Cur].Mark.MarkValue);
            }
        }
        std::ranges::sort(LeftExp);
        std::ranges::sort(RightExp);
        LeftExp.erase(std::ranges::unique(LeftExp).begin(), LeftExp.end());
        RightExp.erase(std::ranges::unique(RightExp).begin(), RightExp.end());
        return LeftExp == RightExp;
    }

    std::size_t HygieneTable::specificityScore(HygieneId DeclHygiene) const noexcept
    {
        return DeclHygiene.valid() && DeclHygiene.Index < Entries.size() ? Entries[DeclHygiene.Index].MarksCount : 0U;
    }

    bool HygieneTable::sharesExpansionMark(HygieneId Left, HygieneId Right) const noexcept
    {
        if (!Left.valid() || !Right.valid())
        {
            return false;
        }
        const std::uint32_t LeftMark = Entries[Left.Index].LastExpansionMark;
        const std::uint32_t RightMark = Entries[Right.Index].LastExpansionMark;
        return LeftMark != 0U && LeftMark == RightMark;
    }
} // namespace ink::sema
