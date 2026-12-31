#include "ink/sema/resolve/hygiene_table.h"

#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <limits>
#include <unordered_set>

namespace ink::sema
{
    HygieneTable::HygieneTable() = default;

    std::uint32_t HygieneTable::allocateScopeMark() noexcept
    {
        INK_PANIC_IF(NextScopeMark == std::numeric_limits<std::uint32_t>::max(), "HygieneTable exhausted scope mark space");
        return NextScopeMark++;
    }

    std::uint32_t HygieneTable::allocateExpansionMark() noexcept
    {
        INK_PANIC_IF(NextExpansionMark == std::numeric_limits<std::uint32_t>::max(), "HygieneTable exhausted expansion mark space");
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

    HygieneId HygieneTable::internEntry(ModuleId OriginModule, bool IsCallSite, std::uint32_t LastExpansionMark, std::size_t Tail, std::size_t MarksCount)
    {
        const auto Key = std::make_tuple(OriginModule.Index, IsCallSite, LastExpansionMark, Tail);
        if (const auto Found = EntryIndex.find(Key); Found != EntryIndex.end())
        {
            return Found->second;
        }
        const HygieneId Id{static_cast<std::uint32_t>(Entries.size())};
        Entries.push_back(HygieneEntry{OriginModule, IsCallSite, LastExpansionMark, Tail, MarksCount});
        EntryIndex.emplace(Key, Id);
        return Id;
    }

    bool HygieneTable::hasExpansionMarks(HygieneId Id) const noexcept
    {
        INK_RETURN_IF(!Id.valid() || Id.Index >= Entries.size(), false);
        for (std::size_t Cur = Entries[Id.Index].Tail; Cur != 0U; Cur = MarkArena[Cur].Parent)
        {
            if (MarkArena[Cur].Mark.IsExpansionMark)
            {
                return true;
            }
        }
        return false;
    }

    HygieneId HygieneTable::findRootHygieneForModule(ModuleId Module) const noexcept
    {
        const auto It = ModuleRootHygiene.find(Module);
        return It == ModuleRootHygiene.end() ? HygieneId{} : It->second;
    }

    HygieneId HygieneTable::rootHygieneForModule(ModuleId Module)
    {
        if (const auto Root = findRootHygieneForModule(Module); Root.valid())
        {
            return Root;
        }
        const HygieneMark RootMark{false, allocateScopeMark()};
        const std::array<HygieneMark, 1> Marks = {RootMark};
        const HygieneId Id = intern(Module, Marks, false, 0U);
        ModuleRootHygiene[Module] = Id;
        return Id;
    }

    HygieneId HygieneTable::intern(ModuleId OriginModule, std::span<const HygieneMark> Marks, bool IsCallSite, std::uint32_t LastExpansionMark)
    {
        std::size_t Tail = 0U;
        std::uint32_t EffectiveLastExpansion = LastExpansionMark;
        for (const HygieneMark& Mark : Marks)
        {
            Tail = internMarkNode(Tail, Mark);
            if (Mark.IsExpansionMark && LastExpansionMark == 0U)
            {
                EffectiveLastExpansion = Mark.MarkValue;
            }
        }
        return internEntry(OriginModule, IsCallSite, EffectiveLastExpansion, Tail, Marks.size());
    }

    HygieneId HygieneTable::appendScopeMark(HygieneId Base, std::uint32_t ScopeMark)
    {
        INK_CHECK(Base.valid() && Base.Index < Entries.size());
        const HygieneEntry BaseEntry = Entries[Base.Index];
        const std::size_t NewTail = internMarkNode(BaseEntry.Tail, HygieneMark{false, ScopeMark});
        return internEntry(BaseEntry.OriginModule, BaseEntry.IsCallSite, BaseEntry.LastExpansionMark, NewTail, BaseEntry.MarksCount + 1U);
    }

    HygieneId HygieneTable::appendExpansionMark(HygieneId Base, HygieneId ExpansionSiteBase, std::uint32_t ExpansionMark, bool ForceCallSite)
    {
        INK_CHECK(Base.valid() && Base.Index < Entries.size());
        if (ForceCallSite)
        {
            INK_CHECK(ExpansionSiteBase.valid() && ExpansionSiteBase.Index < Entries.size());
            const HygieneEntry SiteEntry = Entries[ExpansionSiteBase.Index];
            return internEntry(SiteEntry.OriginModule, true, ExpansionMark, SiteEntry.Tail, SiteEntry.MarksCount);
        }
        const HygieneEntry BaseEntry = Entries[Base.Index];
        const std::size_t NewTail = internMarkNode(BaseEntry.Tail, HygieneMark{true, ExpansionMark});
        return internEntry(BaseEntry.OriginModule, false, ExpansionMark, NewTail, BaseEntry.MarksCount + 1U);
    }

    const HygieneEntry& HygieneTable::get(HygieneId Id) const noexcept
    {
        INK_CHECK(Id.valid() && Id.Index < Entries.size());
        return Entries[Id.Index];
    }

    std::vector<HygieneMark> HygieneTable::marksOf(HygieneId Id) const
    {
        INK_RETURN_IF(!Id.valid() || Id.Index >= Entries.size(), {});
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
        INK_RETURN_IF(!DeclHygiene.valid() || !RefHygiene.valid(), true);
        INK_RETURN_IF(DeclHygiene == RefHygiene, true);
        const HygieneEntry& DeclEntry = Entries[DeclHygiene.Index];
        const HygieneEntry& RefEntry = Entries[RefHygiene.Index];
        INK_RETURN_IF(DeclEntry.MarksCount > RefEntry.MarksCount, false);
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
            INK_RETURN_IF(!Found, false);
        }
        return true;
    }

    bool HygieneTable::sameExpansionContext(HygieneId Left, HygieneId Right) const noexcept
    {
        INK_RETURN_IF(Left == Right, true);
        const bool LeftHasExp = hasExpansionMarks(Left);
        const bool RightHasExp = hasExpansionMarks(Right);
        INK_RETURN_IF(!LeftHasExp && !RightHasExp, true);
        INK_RETURN_IF(LeftHasExp != RightHasExp, false);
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
        INK_RETURN_IF(!Left.valid() || !Right.valid(), false);
        const std::uint32_t LeftMark = Entries[Left.Index].LastExpansionMark;
        const std::uint32_t RightMark = Entries[Right.Index].LastExpansionMark;
        return LeftMark != 0U && LeftMark == RightMark;
    }
} // namespace ink::sema
