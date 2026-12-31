#ifndef INK_SEMA_DIAGNOSTICS_LINT_REGISTRY_H
#define INK_SEMA_DIAGNOSTICS_LINT_REGISTRY_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/core/name/name.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ink::sema
{
    struct LintDescriptor
    {
            std::uint16_t LintBit = 0;
            std::string_view Name;
            core::DiagnosticKind DiagKind = core::DiagnosticKind::Unknown;
    };

    class LintRegistry final
    {
        public:
            LintRegistry();
            static std::shared_ptr<const LintRegistry> defaultInstance();

            bool registerExtensions(std::span<const std::pair<std::string, std::string>> PrefixAndRuleNames, std::string& Error);
            bool isExtension(std::string_view Name) const noexcept;
            std::span<const std::string> extensionNames() const noexcept;

            std::optional<std::uint64_t> resolveLintMask(std::string_view Name) const noexcept;
            std::optional<std::uint16_t> bitForDiagnostic(core::DiagnosticKind Kind) const noexcept;
            std::uint64_t allActiveBitsMask() const noexcept;
            std::span<const LintDescriptor> descriptors() const noexcept;

        private:
            std::vector<LintDescriptor> Descriptors;
            std::unordered_map<std::string_view, std::uint64_t> NameToMask;
            std::unordered_map<core::DiagnosticKind, std::uint16_t> KindToBit;
            std::uint64_t ActiveBitsMask = 0;
            std::vector<std::string> ExtensionNames;
    };

    using core::ExtensionAllowState;

    class LintScopeStack final
    {
        public:
            LintScopeStack() = default;

            void pushAllowMask(std::uint64_t Mask);
            void pushAllowScope(std::uint64_t Mask, std::span<const core::Name> ExtensionNames, bool AllowAll);
            void pushSnapshot(std::uint64_t EffectiveMask);
            void pushSnapshot(std::uint64_t EffectiveMask, std::span<const core::Name> ExtensionNames, bool AllowAll);
            void popAllowMask() noexcept;
            bool isAllowed(std::uint16_t LintBit) const noexcept;
            std::uint64_t currentEffectiveMask() const noexcept;
            const ExtensionAllowState& currentExtensionAllowState() const noexcept;

        private:
            std::vector<std::uint64_t> ActiveMasks;
            std::vector<ExtensionAllowState> ActiveExtensions;
    };

    class AllowScopeGuard final
    {
        public:
            AllowScopeGuard(LintScopeStack& Stack, std::uint64_t Mask)
                : Stack(Stack)
            {
                Stack.pushAllowMask(Mask);
            }

            AllowScopeGuard(LintScopeStack& Stack, std::uint64_t Mask, const ExtensionAllowState& Ext)
                : Stack(Stack)
            {
                Stack.pushAllowScope(Mask, Ext.Names, Ext.AllowAll);
            }

            ~AllowScopeGuard() noexcept
            {
                Stack.popAllowMask();
            }

            AllowScopeGuard(const AllowScopeGuard&) = delete;
            AllowScopeGuard& operator=(const AllowScopeGuard&) = delete;

        private:
            LintScopeStack& Stack;
    };

    class LintSnapshotGuard final
    {
        public:
            LintSnapshotGuard(LintScopeStack& Stack, std::uint64_t EffectiveMask)
                : Stack(Stack)
            {
                Stack.pushSnapshot(EffectiveMask);
            }

            LintSnapshotGuard(LintScopeStack& Stack, std::uint64_t EffectiveMask, const ExtensionAllowState& Ext)
                : Stack(Stack)
            {
                Stack.pushSnapshot(EffectiveMask, Ext.Names, Ext.AllowAll);
            }

            ~LintSnapshotGuard() noexcept
            {
                Stack.popAllowMask();
            }

            LintSnapshotGuard(const LintSnapshotGuard&) = delete;
            LintSnapshotGuard& operator=(const LintSnapshotGuard&) = delete;

        private:
            LintScopeStack& Stack;
    };
} // namespace ink::sema

#endif
