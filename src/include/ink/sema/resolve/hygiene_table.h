#ifndef INK_SEMA_RESOLVE_HYGIENE_TABLE_H
#define INK_SEMA_RESOLVE_HYGIENE_TABLE_H

#include "ink/sema/session/sema_ids.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <span>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    struct HygieneMark
    {
            bool IsExpansionMark = false;
            std::uint32_t MarkValue = 0;

            constexpr bool operator==(const HygieneMark& Other) const noexcept = default;
    };

    struct MarkNode
    {
            std::size_t Parent = 0;
            HygieneMark Mark;
    };

    struct HygieneEntry
    {
            ModuleId OriginModule;
            bool IsCallSite = false;
            std::uint32_t LastExpansionMark = 0;
            std::size_t Tail = 0;
            std::size_t MarksCount = 0;
    };

    class HygieneTable final
    {
        public:
            HygieneTable();

            std::uint32_t allocateScopeMark() noexcept;
            std::uint32_t allocateExpansionMark() noexcept;

            HygieneId rootHygieneForModule(ModuleId Module);
            HygieneId intern(ModuleId OriginModule, std::span<const HygieneMark> Marks, bool IsCallSite, std::uint32_t LastExpansionMark = 0);
            HygieneId appendScopeMark(HygieneId Base, std::uint32_t ScopeMark);
            HygieneId appendExpansionMark(HygieneId Base, HygieneId ExpansionSiteBase, std::uint32_t ExpansionMark, bool ForceCallSite);

            const HygieneEntry& get(HygieneId Id) const noexcept;
            std::vector<HygieneMark> marksOf(HygieneId Id) const;
            bool isSubsetCompatible(HygieneId DeclHygiene, HygieneId RefHygiene) const noexcept;
            bool sameExpansionContext(HygieneId Left, HygieneId Right) const noexcept;
            std::size_t specificityScore(HygieneId DeclHygiene) const noexcept;
            bool sharesExpansionMark(HygieneId Left, HygieneId Right) const noexcept;

        private:
            std::size_t internMarkNode(std::size_t Parent, HygieneMark Mark);
            HygieneId internEntry(ModuleId OriginModule, bool IsCallSite, std::uint32_t LastExpansionMark, std::size_t Tail, std::size_t MarksCount);
            bool hasExpansionMarks(HygieneId Id) const noexcept;

            std::uint32_t NextScopeMark = 1;
            std::uint32_t NextExpansionMark = 1;
            std::vector<MarkNode> MarkArena{MarkNode{}};
            std::map<std::tuple<std::size_t, bool, std::uint32_t>, std::size_t> PrefixIndex;
            std::map<std::tuple<std::uint32_t, bool, std::uint32_t, std::size_t>, HygieneId> EntryIndex;
            std::deque<HygieneEntry> Entries;
            std::unordered_map<ModuleId, HygieneId> ModuleRootHygiene;
    };
} // namespace ink::sema

#endif
