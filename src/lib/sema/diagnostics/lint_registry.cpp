#include "ink/sema/diagnostics/lint_registry.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_set>

namespace ink::sema
{
    namespace
    {
        bool isValidAsciiIdentPart(std::string_view Text, bool AllowLeadingDigit) noexcept
        {
            INK_RETURN_IF(Text.empty(), false);
            for (std::size_t Index = 0; Index < Text.size(); ++Index)
            {
                const unsigned char Ch = static_cast<unsigned char>(Text[Index]);
                const bool IsAlpha = (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z');
                const bool IsDigit = Ch >= '0' && Ch <= '9';
                INK_RETURN_IF(Index == 0 && !AllowLeadingDigit && !IsAlpha && Ch != '_', false);
                INK_RETURN_IF(!IsAlpha && !IsDigit && Ch != '_', false);
            }
            return true;
        }

        constexpr std::uint32_t LintMaskWidth = std::numeric_limits<std::uint64_t>::digits;
        constexpr auto FirstWarning = static_cast<std::uint32_t>(core::DiagnosticKind::SemaWarnUnusedVariable);
        constexpr std::string_view AllGroupName = "all";
        constexpr std::string_view UnusedGroupName = "unused";

        enum class LintGroup : std::uint8_t
        {
            Explicit,
            All,
            Unused,
        };

        struct BuiltinLintRow
        {
                std::string_view Name;
                core::DiagnosticKind Kind;
                core::DiagnosticSeverity DefaultSeverity;
                LintGroup Group;
        };

        inline constexpr BuiltinLintRow BuiltinLintRows[] = {
#define INK_SEMA_LINT(Kind, Name, Group) {Name, core::DiagnosticKind::Kind, core::DiagnosticTraits<core::DiagnosticKind::Kind>::DefaultSeverity, LintGroup::Group},
#include "ink/sema/diagnostics/diagnostic_policy.def"
#undef INK_SEMA_LINT
        };

        consteval bool validateBuiltinLintRows() noexcept
        {
            static_assert(std::size(BuiltinLintRows) <= LintMaskWidth, "builtin lint descriptors exceed the lint mask capacity");
            std::uint64_t SeenBits = 0U;
            for (std::size_t I = 0U; I < std::size(BuiltinLintRows); ++I)
            {
                const BuiltinLintRow& Row = BuiltinLintRows[I];
                const std::uint32_t Number = static_cast<std::uint32_t>(Row.Kind);
                INK_RETURN_IF(Number < FirstWarning || Number >= FirstWarning + LintMaskWidth, false);
                INK_RETURN_IF(Row.DefaultSeverity != core::DiagnosticSeverity::Warning, false);
                INK_RETURN_IF(Row.Name.empty() || Row.Name == AllGroupName || Row.Name == UnusedGroupName, false);
                const std::uint64_t Mask = std::uint64_t{1U} << (Number - FirstWarning);
                INK_RETURN_IF((SeenBits & Mask) != 0U, false);
                SeenBits |= Mask;
                for (std::size_t J = 0U; J < I; ++J)
                {
                    INK_RETURN_IF(BuiltinLintRows[J].Name == Row.Name, false);
                }
            }
            return true;
        }

        static_assert(validateBuiltinLintRows(), "invalid or duplicate semantic lint descriptor in diagnostic_policy.def");
    } // namespace

    std::shared_ptr<const LintRegistry> LintRegistry::defaultInstance()
    {
        static const auto Default = std::make_shared<const LintRegistry>();
        return Default;
    }

    LintRegistry::LintRegistry()
    {
        std::uint64_t UnusedMask = 0U;
        std::uint64_t AllMask = 0U;
        Descriptors.reserve(std::size(BuiltinLintRows));
        for (const BuiltinLintRow& Row : BuiltinLintRows)
        {
            const auto Bit = static_cast<std::uint16_t>(static_cast<std::uint32_t>(Row.Kind) - FirstWarning);
            const std::uint64_t Mask = std::uint64_t{1U} << Bit;
            ActiveBitsMask |= Mask;
            Descriptors.push_back(LintDescriptor{Bit, Row.Name, Row.Kind});
            NameToMask.emplace(Row.Name, Mask);
            KindToBit.emplace(Row.Kind, Bit);
            if (Row.Group == LintGroup::Unused)
            {
                UnusedMask |= Mask;
            }
            if (Row.Group != LintGroup::Explicit)
            {
                AllMask |= Mask;
            }
        }

        NameToMask.emplace(UnusedGroupName, UnusedMask);
        NameToMask.emplace(AllGroupName, AllMask);
    }

    bool LintRegistry::registerExtensions(std::span<const std::pair<std::string, std::string>> PrefixAndRuleNames, std::string& Error)
    {
        std::vector<std::string> PendingNames;
        std::unordered_set<std::string> SeenFull(ExtensionNames.begin(), ExtensionNames.end());

        for (const auto& [Prefix, Rule] : PrefixAndRuleNames)
        {
            if (!isValidAsciiIdentPart(Prefix, false) || !isValidAsciiIdentPart(Rule, true))
            {
                Error = "invalid extension lint prefix or rule identifier";
                return false;
            }
            std::string Combined;
            Combined.reserve(Prefix.size() + 1U + Rule.size());
            Combined.append(Prefix);
            Combined.push_back('_');
            Combined.append(Rule);
            if (NameToMask.contains(Combined) || !SeenFull.insert(Combined).second)
            {
                Error = "duplicate or conflicting extension lint name: " + Combined;
                return false;
            }
            PendingNames.push_back(std::move(Combined));
        }

        for (std::string& Name : PendingNames)
        {
            ExtensionNames.push_back(std::move(Name));
        }
        return true;
    }

    bool LintRegistry::isExtension(std::string_view Name) const noexcept
    {
        return std::ranges::contains(ExtensionNames, Name);
    }

    std::span<const std::string> LintRegistry::extensionNames() const noexcept
    {
        return ExtensionNames;
    }

    std::optional<std::uint64_t> LintRegistry::resolveLintMask(std::string_view Name) const noexcept
    {
        const auto Found = NameToMask.find(Name);
        INK_RETURN_IF(Found == NameToMask.end(), std::nullopt);
        return Found->second;
    }

    std::optional<std::uint16_t> LintRegistry::bitForDiagnostic(core::DiagnosticKind Kind) const noexcept
    {
        const auto Found = KindToBit.find(Kind);
        INK_RETURN_IF(Found == KindToBit.end(), std::nullopt);
        return Found->second;
    }

    std::uint64_t LintRegistry::allActiveBitsMask() const noexcept
    {
        return ActiveBitsMask;
    }

    std::span<const LintDescriptor> LintRegistry::descriptors() const noexcept
    {
        return Descriptors;
    }

    void LintScopeStack::pushAllowMask(std::uint64_t Mask)
    {
        ActiveMasks.push_back(currentEffectiveMask() | Mask);
        ActiveExtensions.push_back(currentExtensionAllowState());
    }

    void LintScopeStack::pushAllowScope(std::uint64_t Mask, std::span<const core::Name> ExtensionNames, bool AllowAll)
    {
        ActiveMasks.push_back(currentEffectiveMask() | Mask);
        ExtensionAllowState Merged = currentExtensionAllowState();
        Merged.AllowAll = Merged.AllowAll || AllowAll;
        for (const core::Name Name : ExtensionNames)
        {
            if (Name != core::NAME_None && std::ranges::find(Merged.Names, Name) == Merged.Names.end())
            {
                Merged.Names.push_back(Name);
            }
        }
        ActiveExtensions.push_back(std::move(Merged));
    }

    void LintScopeStack::pushSnapshot(std::uint64_t EffectiveMask)
    {
        ActiveMasks.push_back(EffectiveMask);
        ActiveExtensions.push_back({});
    }

    void LintScopeStack::pushSnapshot(std::uint64_t EffectiveMask, std::span<const core::Name> ExtensionNames, bool AllowAll)
    {
        ActiveMasks.push_back(EffectiveMask);
        ExtensionAllowState State;
        State.AllowAll = AllowAll;
        for (const core::Name Name : ExtensionNames)
        {
            if (Name != core::NAME_None && std::ranges::find(State.Names, Name) == State.Names.end())
            {
                State.Names.push_back(Name);
            }
        }
        ActiveExtensions.push_back(std::move(State));
    }

    void LintScopeStack::popAllowMask() noexcept
    {
        INK_CHECK(!ActiveMasks.empty());
        if (!ActiveMasks.empty())
        {
            ActiveMasks.pop_back();
        }
        if (!ActiveExtensions.empty())
        {
            ActiveExtensions.pop_back();
        }
    }

    bool LintScopeStack::isAllowed(std::uint16_t LintBit) const noexcept
    {
        INK_RETURN_IF(LintBit >= LintMaskWidth, false);
        return (currentEffectiveMask() & (std::uint64_t{1U} << LintBit)) != 0U;
    }

    std::uint64_t LintScopeStack::currentEffectiveMask() const noexcept
    {
        return ActiveMasks.empty() ? 0U : ActiveMasks.back();
    }

    const ExtensionAllowState& LintScopeStack::currentExtensionAllowState() const noexcept
    {
        static const ExtensionAllowState Empty{};
        return ActiveExtensions.empty() ? Empty : ActiveExtensions.back();
    }
} // namespace ink::sema
