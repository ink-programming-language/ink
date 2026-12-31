#ifndef INK_SEMA_EMISSION_REACHABILITY_COLLECTOR_H
#define INK_SEMA_EMISSION_REACHABILITY_COLLECTOR_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class SymbolMangler;
    class TypeKeyEncoder;
    struct CompactSymbol;

    enum class MachineLinkageKind : std::uint8_t
    {
        LocalInternal,
        ExternalStrong,
        ExternalDecl,
        LinkOnceOdr,
        AvailableExternally,
    };

    struct EmittedTypePlan
    {
            hir::TypeId Type;
            MachineLinkageKind Linkage = MachineLinkageKind::LocalInternal;
    };

    struct EmittedSymbolPlan
    {
            hir::DefId Def;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::uint32_t WrapLayerDepth = 0;
            hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None;
            ModuleId EmittingModule;
            frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Default;
            MachineLinkageKind Linkage = MachineLinkageKind::LocalInternal;
            bool EmitRuntimeMachineCode = false;
            bool RetainForExternalUse = false;
            bool ExportInInkMetaEvalBody = false;
    };

    struct EmittedClosureEntryPlan
    {
            ClosureEntryKey Key;
            hir::DefId CallTarget;
            const hir::MonomorphKey* CallInstance = nullptr;
            ModuleId EmittingModule;
            MachineLinkageKind Linkage = MachineLinkageKind::LinkOnceOdr;
    };

    struct ResolvedGlobalAllocator
    {
            hir::DefId DeclDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            bool DefinedInCurrentPackage = false;
            hir::ResolvedMethodRef AllocMethod;
            hir::ResolvedMethodRef FreeMethod;
    };

    class GlobalAllocatorValidator final
    {
        public:
            explicit GlobalAllocatorValidator(SemaSession& Session);

            std::expected<std::optional<ResolvedGlobalAllocator>, core::Diagnostic> validatePackageAllocator(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules = {}) const;

        private:
            SemaSession& Session;
    };

    // One representative per decorated machine name, including declarations outside the reachable set.
    struct ExplicitLinkSymbol
    {
            std::string Name;
            hir::DefId Def;
            hir::TypeId Type;
            bool IsExport;
            std::optional<bool> IsReadonly;
    };

    struct FfiSymbolSignature
    {
            bool IsExport = false;
            std::span<const std::uint8_t> TypeKey;
            std::optional<bool> IsReadonly;
    };

    enum class FfiConflictKind : std::uint8_t
    {
        ImportExport,
        DuplicateExport,
        IncompatibleImports,
    };

    class FfiSymbolConflictChecker final
    {
        public:
            using DecoratedFunctions = std::unordered_map<hir::DefId, std::string, hir::DefIdHash>;

            explicit FfiSymbolConflictChecker(SemaSession& Session);

            std::optional<std::vector<ExplicitLinkSymbol>> validatePackageFfiSymbols(std::span<const ModuleId> PackageModules, const TypeKeyEncoder& TypeKeys, const DecoratedFunctions& Preflight = {}) const;
            static std::optional<std::pair<FfiConflictKind, std::size_t>> checkGroup(std::span<const FfiSymbolSignature> Group);

        private:
            SemaSession& Session;
    };

    class ReachabilityCollector final
    {
        public:
            explicit ReachabilityCollector(SemaSession& Session);

            [[nodiscard]] bool belongsTo(const SemaSession& Owner) const noexcept
            {
                return &Session == &Owner;
            }

            std::optional<hir::DefId> programEntry() const noexcept;
            bool collectPackageReachability(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::span<const hir::HirInstanceStartupPlan> InstanceStartups, std::optional<ResolvedGlobalAllocator> GlobalAllocator);

            // Borrow only this sealed package's HIR. The session may also contain older bodies.
            const hir::HirFuncBody* findBody(const BodyLookupKey& Key) const noexcept;
            const hir::HirGlobalVar* findGlobal(const InstantiatedDeclKey& Key) const noexcept;
            bool hasDynamicInitializers() const noexcept;
            std::span<const EmittedSymbolPlan> symbolPlans() const noexcept;
            std::span<const EmittedClosureEntryPlan> closureEntryPlans() const noexcept;
            std::span<const hir::TypeId> sharedTypes() const noexcept;
            std::span<const EmittedTypePlan> reachableRuntimeTypes() const noexcept;
            std::span<const EmittedTypePlan> reachableReflectTypes() const noexcept;
            std::optional<ResolvedGlobalAllocator> globalAllocator() const noexcept;

        private:
            void traceRuntimeRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::span<const hir::HirInstanceStartupPlan> InstanceStartups, std::optional<ResolvedGlobalAllocator> GlobalAllocator);
            void traceComptimeEvalBodyRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules);

            SemaSession& Session;
            std::optional<hir::DefId> ProgramEntry;
            std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash> Bodies;
            std::unordered_map<InstantiatedDeclKey, const hir::HirGlobalVar*, InstantiatedDeclKeyHash> Globals;
            bool HasDynamicInitializers = false;
            std::vector<EmittedSymbolPlan> Plans;
            std::vector<EmittedClosureEntryPlan> ClosureEntries;
            std::vector<hir::TypeId> SharedTypes;
            std::vector<EmittedTypePlan> RuntimeTypes;
            std::vector<EmittedTypePlan> ReflectTypes;
            std::optional<ResolvedGlobalAllocator> BoundGlobalAllocator;
    };

    std::vector<CompactSymbol> collectCompactSymbols(const SemaSession& Session, const SymbolMangler& Mangler, std::span<const EmittedSymbolPlan> Plans, const ReachabilityCollector* Reachability = nullptr, std::span<const ModuleId> PackageModules = {});
} // namespace ink::sema

#endif
