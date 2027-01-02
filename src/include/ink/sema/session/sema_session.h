#ifndef INK_SEMA_SESSION_SEMA_SESSION_H
#define INK_SEMA_SESSION_SEMA_SESSION_H

#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/cancellation.h"
#include "ink/core/support/hash.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/hir/hir_arena.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/well_known_items.h"
#include "ink/target/target_context.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ink::sema
{
    using core::LintOverrideEntry;
    using core::LintOverrideLevel;

    class SemaDiagEmitter;
    class LintScopeStack;
    class QueryEngine;
    class HygieneTable;
    class NameResolver;
    class ModuleGraph;
    class ExtendRegistry;
    class ConstValPool;
    class SandboxFileReader;

    struct ComptimeValue;
    struct QueryKey;
    struct VersionedCacheStore;

    enum class BootstrapMode : std::uint8_t
    {
        Normal,
        NoCore,
        BuildingBuiltin,
        BuildingCore,
    };

    struct UnitTestEntry
    {
            hir::DefId Function;
            hir::DefId ModuleDispatch;
            std::uint32_t Ordinal = 0;
            std::string DispatchSymbol;
    };

    using ExtensionLintSite = std::variant<InstantiatedDeclKey, const hir::HirFuncBody*, const hir::HirStmt*, const hir::HirExpr*>;

    struct ExtensionLintSiteHash
    {
            std::size_t operator()(const ExtensionLintSite& Site) const noexcept;
    };

    struct PackageFilePermission
    {
            bool AllowComptimeAbsIo = false;
            bool AllowComptimeOutsideIo = false;
    };

    struct SemaSessionOptions
    {
            core::CancellationToken Cancel;
            std::string CurrentPackageName;
            std::string PackageSemVer = std::string(core::DefaultPackageSemVer);
            std::string PackageRootDir;
            bool IsExecutableRoot = false;
            bool IsUnitTestBuild = false;
            std::optional<std::string> SingleFileRootSource;
            std::unordered_map<std::string, std::string> PackageResourceRoots;
            BootstrapMode Mode = BootstrapMode::Normal;
            core::BuildMode CurrentBuildMode = core::BuildMode::Debug;
            std::optional<std::string> AuthorizedStdPackage;
            PackageFilePermission ComptimeFileRequest;
            std::unordered_map<std::string, PackageFilePermission> PackageFileAccess;
            std::vector<LintOverrideEntry> LintOverrides;
            // When populated (e.g. CheckOnly cross-package sessions), explicit `import` / `from ... import`
            // may only address modules belonging to these directly declared packages (plus CurrentPackageName
            // and std.builtin); transitive snapshots stay mounted solely for indirect identity resolution.
            std::optional<std::unordered_set<std::string>> DirectDependencyPackages;
            // Optional flow profiling at an actual dereference. Report the
            // number of alternatives for this read and the live total.
            std::function<void(core::SourceRange, std::size_t, std::size_t)> ObserveBorrowCheck;
    };

    struct CachedTypeKey
    {
            std::vector<std::uint8_t> Bytes;
            std::uint64_t Hash64 = 0;
    };

    struct InstantiatedDeclAttrs
    {
            std::span<const AppliedAttribute> AppliedAttrs;
            const DeclAttrSummary* DecodedAttrs = nullptr;
    };

    class DefaultArgRecord final
    {
        public:
            DefaultArgRecord() = default;
            explicit DefaultArgRecord(const hir::HirExpr* Result)
                : Checked(Result)
            {
            }

            bool wasChecked() const noexcept
            {
                return Checked.has_value();
            }

            bool failed() const noexcept
            {
                return wasChecked() && !*Checked;
            }

            const hir::HirExpr* expression() const noexcept
            {
                return Checked.value_or(nullptr);
            }

        private:
            // Empty means unchecked. A completed check holds its HIR or null on failure.
            std::optional<const hir::HirExpr*> Checked;
    };

    class SemaSession final
    {
        public:
            SemaSession(SemaContext& Context, const target::TargetContext& Target, SemaSessionOptions Options);
            SemaSession(SemaContext&, const target::TargetContext&&, SemaSessionOptions) = delete;
            ~SemaSession();

            SemaSession(const SemaSession&) = delete;
            SemaSession& operator=(const SemaSession&) = delete;

            auto& context(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(Self.Context);
            }

            const target::TargetContext& target() const noexcept;
            const SemaSessionOptions& options() const noexcept;

            bool pollStatementCancellation(std::size_t Index) const noexcept
            {
                constexpr std::size_t PollInterval = 64U;
                return Index % PollInterval == 0U && options().Cancel.isCancelled();
            }

            void recordModuleLoadFailure(ModuleLoadError Error);
            const ModuleLoadError* firstModuleLoadFailure() const noexcept;

            template <typename ValueType>
            std::optional<ValueType> unwrapModuleLoad(std::expected<ValueType, ModuleLoadError> Result)
            {
                if (!Result.has_value())
                {
                    recordModuleLoadFailure(std::move(Result.error()));
                    return std::nullopt;
                }
                return std::move(*Result);
            }

            SemaDiagEmitter& diagEmitter() noexcept;
            LintScopeStack& lintScopes() noexcept;
            std::uint64_t allActiveLintBitsMask() const noexcept;
            struct InstanceWrapState
            {
                    const frontend::ast::BlockStmt* ReplacedWrapBody = nullptr;
                    HygieneId BodyHygiene;
                    bool ClearedGenerator = false;
            };
            void recordInstanceWrapState(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, InstanceWrapState State);
            const InstanceWrapState* findInstanceWrapState(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey) const noexcept;

            void recordExtensionLintScope(ExtensionLintSite Site, std::span<const core::Name> Names, bool AllowAll);
            ExtensionAllowState findExtensionLintScope(ExtensionLintSite Site) const;
            std::optional<bool> isExtensionSuppressed(ExtensionLintSite Site, std::string_view RuleName) const;

            hir::HirArena& hirArena() noexcept;
            hir::HirOriginId registerHirOrigin(const HirSourceOrigin& Origin);
            const HirSourceOrigin* findHirOrigin(hir::HirOriginId Id) const noexcept;
            std::size_t hirOriginCount() const noexcept;
            auto& typeTable(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(Self.Types);
            }

            // Record the nominal inputs of a derived flag even when no child query is needed.
            std::vector<hir::TypeId> nominalFlagInputs(hir::TypeId Type) const;

            const hir::LayoutTable& layoutTable() const noexcept
            {
                return Layouts;
            }

            QueryEngine& queryEngine() noexcept;
            const QueryEngine& queryEngine() const noexcept;
            HygieneTable& hygieneTable() noexcept;
            const HygieneTable& hygieneTable() const noexcept;

            struct HygieneIdentity
            {
                    ModuleId OriginModule;
                    bool IsCallSite;
                    std::uint32_t LastExpansionMark;
                    std::vector<HygieneMark> Marks;
            };

            HygieneIdentity hygieneIdentity(HygieneId Id) const;
            NameResolver& nameResolver() noexcept;
            const NameResolver& nameResolver() const noexcept;
            ModuleGraph& moduleGraph() noexcept;
            const ModuleGraph& moduleGraph() const noexcept;
            ExtendRegistry& extendRegistry() noexcept;
            const ExtendRegistry& extendRegistry() const noexcept;
            SandboxFileReader& sandboxFileReader() noexcept;
            const SandboxFileReader& sandboxFileReader() const noexcept;
            auto& constValPool(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(*Self.ConstPool);
            }

            auto& wellKnownItems(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(*Self.CoreItems);
            }

            auto& syntheticAstContext(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(Self.SyntheticAst);
            }

            std::expected<ModuleId, core::Diagnostic> registerSourceModule(std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot);
            std::expected<ModuleId, core::Diagnostic> attachMetadataModule(std::unique_ptr<ModuleInterface> DependencyProvider);
            ModuleInterface* getModule(ModuleId Id) const noexcept;
            std::size_t moduleCount() const noexcept;
            SourceModuleProvider* getSourceModule(ModuleId Id) const noexcept;
            std::optional<ModuleId> findModuleByPath(std::string_view CanonicalPath) const noexcept;
            std::span<const ModuleId> loadedDependencyModules() const noexcept;
            void setCoreModules(std::vector<ModuleId> Modules);
            std::span<const ModuleId> coreModules() const noexcept;

            hir::DefId allocateDefId(ModuleId OwnerModule, SemDeclHeader Header);
            std::size_t declHeaderCount(ModuleId OwnerModule) const noexcept;
            void rollbackDeclHeaders(ModuleId OwnerModule, std::size_t PreviousCount);
            const SemDeclHeader* findLoadedDeclHeader(hir::DefId Id) const noexcept;
            std::expected<const SemDeclHeader*, ModuleLoadError> getDeclHeader(hir::DefId Id);
            SemDeclHeader* getMutableDeclHeader(hir::DefId Id) noexcept;

            const DeclAttrSummary* storeDeclAttrSummary(DeclAttrSummary Summary);
            void storeDecodedHeaderAttrs(hir::DefId Def, const DeclAttrSummary* Summary);
            const DeclAttrSummary* readDecodedHeaderAttrs(hir::DefId Def, core::SourceId UseSource, core::SourceRange UseSpan) const;
            const DeclAttrSummary* readEffectiveDecodedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance, core::SourceId UseSource, core::SourceRange UseSpan) const;
            bool typeHasReflectMetadata(hir::TypeId Type) const noexcept;
            const DeclAttrSummary* findDecodedHeaderAttrs(hir::DefId Def) const noexcept;
            const DeclAttrSummary* effectiveDecodedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr) const noexcept;
            std::span<const AppliedAttribute> effectiveAppliedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr) const noexcept;
            bool isDerivedOrSameClass(hir::TypeId Candidate, hir::TypeId Base) const noexcept;
            bool implementsInterface(hir::TypeId Type, hir::TypeId Iface) const noexcept;
            hir::TypeId wellKnownNominalType(WellKnownItemKind Kind);
            hir::TypeId requireWellKnownNominalType(WellKnownItemKind Kind);
            const hir::NominalTypeInfo* ensureSliceNominalInfo(hir::TypeId SliceType);
            void recordUnitTest(UnitTestEntry Entry);
            std::span<const UnitTestEntry> unitTests() const noexcept;
            void storeInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance, std::span<const AppliedAttribute> AppliedAttrs, const DeclAttrSummary* DecodedAttrs);
            const InstantiatedDeclAttrs* findInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> getInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance);
            // Canonical parameter slices may borrow caller storage until this call returns.
            void storeFunctionDetail(hir::DefId Def, SemFunctionDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void registerVarSyntax(hir::DefId Def, SemVarDetail Syntax);
            void storeVarDetail(hir::DefId Def, SemVarDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void storeTypeAliasDetail(hir::DefId Def, SemTypeAliasDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            void storeEnumVariantDetail(hir::DefId Def, SemEnumVariantDetail Detail, const hir::MonomorphKey* Instance = nullptr);
            const SemFunctionDetail* readFunctionSignature(hir::DefId Def, core::SourceId UseSource, core::SourceRange UseSpan, const hir::MonomorphKey* Instance = nullptr) const;
            const SemFunctionDetail* findFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr) const noexcept;
            const SemVarDetail* readGlobalDeclType(hir::DefId Def, core::SourceId UseSource, core::SourceRange UseSpan, const hir::MonomorphKey* Instance = nullptr) const;
            const SemVarDetail* findVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr) const noexcept;
            const SemTypeAliasDetail* findTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr) const noexcept;
            const SemEnumVariantDetail* findEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr) const noexcept;
            std::expected<const SemFunctionDetail*, ModuleLoadError> getFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemVarDetail*, ModuleLoadError> getVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemTypeAliasDetail*, ModuleLoadError> getTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const SemEnumVariantDetail*, ModuleLoadError> getEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance = nullptr);

            const hir::MonomorphKey* internMonomorphKey(const hir::MonomorphKey& RawKey);
            StageViewId registerStageView(const StageViewRecord& View);
            const StageViewRecord* findStageView(StageViewId Id) const noexcept;
            void pushActiveStageView(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, StageViewId ViewId);
            void popActiveStageView(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey);
            const StageViewRecord* findActiveStageView(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey) const noexcept;
            void recordLoweredOriginalImplChain(hir::DefId WrapperDef, std::vector<hir::DefId> Chain);
            std::span<const hir::DefId> findLoweredOriginalImplChain(hir::DefId WrapperDef) const noexcept;
            void setWrapLayerDepth(hir::DefId OrigDef, std::uint32_t Depth);
            std::uint32_t findWrapLayerDepth(hir::DefId OrigDef) const noexcept;
            BodyLookupKey functionBodyKey(hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr) const noexcept;
            InstanceOutputRegistry& instanceOutputRegistry() noexcept;
            const InstanceOutputRegistry& instanceOutputRegistry() const noexcept;
            void setPlanInvalidationCallback(std::function<void(const hir::MonomorphKey*, std::size_t)> Callback);
            const StaticValidationItem* allocateValidationItem(StaticValidationItem Item);
            const ExpandedDeclPosition* allocateDeclPosition(ExpandedDeclPosition Pos);

            std::uint32_t registerQuoteTemplate(QuoteTemplateRecord Template);
            const QuoteTemplateRecord* findQuoteTemplate(std::uint32_t SessionTemplateId) const noexcept;
            CodeFragmentId reserveCodeFragment(std::optional<ImportedCodeFragmentOrigin> Origin);
            std::uint32_t substitutionOwner(CodeFragmentId Id) const noexcept;
            bool registerReplayOwner(CodeFragmentId Id, std::uint32_t Owner);
            bool finishCodeFragment(CodeFragmentId Id, CodeFragmentRecord Fragment);
            CodeFragmentId findFragmentByOwner(std::uint32_t Owner) const noexcept;
            std::optional<ImportedCodeFragmentOrigin> findFragmentOrigin(CodeFragmentId Id) const noexcept;
            const CodeFragmentRecord* findCodeFragment(CodeFragmentId SessionFragmentId) const noexcept;
            using BorrowedQuoteLoader = std::function<std::expected<CodeFragmentId, ModuleLoadError>(const frontend::ast::QuoteSubstitution&, bool)>;
            void bindBorrowedQuoteContext(const frontend::ast::ASTContext& Owner, BorrowedQuoteLoader Load);
            const CodeSubstitutionSlot* findCodeSubstitution(const frontend::ast::QuoteSubstitution& Substitution, bool IsDynamicIdent);
            std::optional<hir::ConstValId> findBoundSplicePayload(const frontend::ast::QuoteSubstitution& Substitution, bool IsDynamicIdent);
            std::optional<ComptimeValue> findBoundSpliceValue(const frontend::ast::QuoteSubstitution& Substitution, bool IsDynamicIdent);

            void setOnDemandTemplateSkeletonBuilder(std::function<const TemplateSkeleton*(hir::DefId)> Builder);
            void setOnDemandNominalInstantiator(std::function<void(hir::TypeId, core::SourceId, core::SourceRange)> Instantiator);
            void ensureNominalInstanceHydrated(hir::TypeId Type, core::SourceId UseSource, core::SourceRange UseSpan);
            using OnDemandHostInstanceResolver = std::function<std::optional<hir::DefId>(hir::DefId, const hir::MonomorphKey*, ModuleId, std::span<const std::uint8_t>)>;
            void setOnDemandHostInstanceResolver(OnDemandHostInstanceResolver Resolver);
            std::optional<hir::DefId> resolveInstantiatedMemberByStableKey(hir::DefId HostDeclDef, const hir::MonomorphKey* HostInstanceKey, ModuleId OwnerModule, std::span<const std::uint8_t> StableDeclKey);
            std::optional<hir::DefId> findInstantiatedDeclByStableKey(ModuleId OwnerModule, std::span<const std::uint8_t> StableDeclKey) const noexcept;
            void registerInstantiatedDeclStableKey(ModuleId OwnerModule, std::span<const std::uint8_t> StableDeclKey, hir::DefId Def);
            void storeTemplateSkeleton(hir::DefId TemplateDef, TemplateSkeleton Skeleton);
            const TemplateSkeleton* findTemplateSkeleton(hir::DefId TemplateDef) const noexcept;
            std::expected<const TemplateSkeleton*, ModuleLoadError> getTemplateSkeleton(hir::DefId TemplateDef);
            void storeExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance, ExpandedContainer Container);
            const ExpandedContainer* findExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<const ExpandedContainer*, ModuleLoadError> getExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance);
            void storeValidatedExtend(hir::DefId ExtendDef, ValidatedExtend Extend);
            const ValidatedExtend* findValidatedExtend(hir::DefId ExtendDef) const noexcept;
            std::expected<const ValidatedExtend*, ModuleLoadError> getValidatedExtend(hir::DefId ExtendDef);
            void storeNominalHierarchy(hir::TypeId Type, NominalHierarchyInfo Hierarchy);
            const NominalHierarchyInfo* findNominalHierarchy(hir::TypeId Type) const noexcept;
            const hir::TypeLayout* findComputedLayout(hir::TypeId Type) const noexcept;
            void storeComputedLayout(const hir::TypeLayout& Layout);
            void storeNominalInfo(hir::TypeId Type, hir::NominalTypeInfo Info);
            void storeClassVTable(hir::TypeId ClassType, hir::VTableLayout Layout);
            void storeInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::InterfaceTableLayout Layout);
            std::optional<FfiSafetyResult> findFfiSafetyResult(hir::TypeId Type) const noexcept;
            void storeFfiSafetyResult(hir::TypeId Type, const FfiSafetyResult& Result);
            std::optional<bool> findFfiSafety(hir::TypeId Type) const noexcept;
            void storeFfiSafety(hir::TypeId Type, bool IsSafe);
            std::optional<MaterializeTypeResult> findMaterializeTypeResult(const QueryKey& Key) const noexcept;
            void storeMaterializeTypeResult(const QueryKey& Key, MaterializeTypeResult Result);
            std::optional<bool> findProtocolCapability(const QueryKey& Key) const noexcept;
            void storeProtocolCapability(const QueryKey& Key, bool Satisfied);

            const AttributeDef* findAttributeDef(hir::DefId AttrDef) const noexcept;
            const AttributeDef* findAttributeDefByCompanion(hir::DefId CompanionStructDef) const noexcept;
            std::expected<const AttributeDef*, ModuleLoadError> getAttributeDef(hir::DefId AttrDef);
            void setOnDemandAttributeRegistrar(std::function<const AttributeDef*(hir::DefId)> Registrar);
            bool registerCustomAttribute(const AttributeDef& Def);
            std::uint32_t findOrAllocateAttrRecordSlot(const MountTarget& Target, std::uint32_t MountOrdinal, const ComptimeValue& RecordVal);
            void setOnDemandDecoratorRegistrar(std::function<const DecoratorDef*(hir::DefId)> Registrar);
            void registerDecoratorDef(hir::DefId DecDef, DecoratorDef Def);
            const DecoratorDef* findDecoratorDef(hir::DefId DecDef) const noexcept;
            std::expected<const DecoratorDef*, ModuleLoadError> getDecoratorDef(hir::DefId DecDef);

            void setPreprocEnvDigest(std::optional<frontend::preprocessor::PreprocessorEnvDigest> Digest) noexcept;
            const std::optional<frontend::preprocessor::PreprocessorEnvDigest>& preprocEnvDigest() const noexcept;

            void finishQueryWrites(std::size_t Version, bool Publish);

            // Commits immutable dependency snapshot records directly instead of staging them into an active consumer query version.
            class MetadataHydrationGuard final
            {
                public:
                    explicit MetadataHydrationGuard(SemaSession& Session) noexcept
                        : Session(Session)
                    {
                        ++Session.MetadataHydrationDepth;
                    }

                    MetadataHydrationGuard(const MetadataHydrationGuard&) = delete;
                    MetadataHydrationGuard& operator=(const MetadataHydrationGuard&) = delete;

                    ~MetadataHydrationGuard() noexcept
                    {
                        --Session.MetadataHydrationDepth;
                    }

                private:
                    SemaSession& Session;
            };

            void registerLoweredBody(const BodyLookupKey& Key, const hir::HirFuncBody* Body);
            const hir::HirFuncBody* readFunctionBody(hir::ResolvedMethodRef Method, core::SourceId UseSource, core::SourceRange UseSpan) const;
            const hir::HirFuncBody* findLoweredBody(const BodyLookupKey& Key) const noexcept;
            std::expected<const hir::HirFuncBody*, ModuleLoadError> getLoweredBody(const BodyLookupKey& Key);
            void recordCheckedDefaultArg(hir::DefId FuncDef, std::size_t ParamIndex, const hir::HirExpr* Expr);
            DefaultArgRecord checkedDefaultArg(hir::DefId FuncDef, std::size_t ParamIndex) const noexcept;
            std::span<const DefaultArgRecord> checkedDefaultArgs(hir::DefId FuncDef) const noexcept;
            void registerComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance, hir::ConstValId Value);
            std::optional<hir::ConstValId> findComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<std::optional<hir::ConstValId>, ModuleLoadError> getComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance);
            void registerMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance, hir::ConstValId Value);
            std::optional<hir::ConstValId> findMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) const noexcept;
            std::expected<std::optional<hir::ConstValId>, ModuleLoadError> getMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance);
            void storeReflectTypeInfo(hir::TypeId Type, ComptimeValue Value);
            const ComptimeValue* findReflectTypeInfo(hir::TypeId Type) const noexcept;
            void storeCtorDelegationTarget(const InstantiatedDeclKey& CtorKey, std::optional<InstantiatedDeclKey> Target);
            const std::optional<InstantiatedDeclKey>* findCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) const noexcept;
            std::vector<InstantiatedDeclKey> allCtorDelegationKeys() const;

            auto declHeadersInModule(ModuleId Module) const noexcept
            {
                // Definition checking may append synthesized declarations. Use
                // the original index interval, never iterators into a growing deque.
                const auto* Headers = &allDeclHeaders(Module);
                const auto HeaderAt = [Headers](std::size_t Index) -> const SemDeclHeader&
                {
                    return (*Headers)[Index];
                };
                return std::views::iota(std::size_t{0}, Headers->size()) | std::views::transform(HeaderAt) | std::views::filter([](const SemDeclHeader& Header)
                                                                                                                                {
                                                                                                                                    return Header.Def.valid();
                                                                                                                                });
            }
            const std::unordered_map<InstantiatedDeclKey, InstantiatedDeclAttrs, InstantiatedDeclKeyHash>& allInstantiatedAttrs() const noexcept;
            const std::unordered_map<hir::MonomorphKey, const hir::MonomorphKey*, hir::MonomorphKeyHash>& allInternedMonomorphKeys() const noexcept;
            const std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash>& allLoweredBodies() const noexcept;
            const std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash>& allComptimeConstVals() const noexcept;
            const std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash>& allMaterializedGlobalInits() const noexcept;
            const std::deque<QuoteTemplateRecord>& quoteTemplates() const noexcept;
            std::vector<const CodeFragmentRecord*> codeFragments() const;

            void storeCachedTypeKey(hir::TypeId Type, std::vector<std::uint8_t> KeyBytes, std::uint64_t Hash64);
            const CachedTypeKey* findCachedTypeKey(hir::TypeId Type) const noexcept;
            std::uint32_t allocateClosureExpandedOrder(ModuleId Module);
            void recordClosureBody(ModuleId Module, const hir::HirFuncBody* Body);
            std::span<const hir::HirFuncBody* const> closureBodiesInModule(ModuleId Module) const noexcept;

        private:
            friend struct VersionedCacheStore;
            friend class QueryEngine;
            friend struct PhaseServices;

            // Each driver owns its callbacks. Removing a driver exposes the previous live binding.
            struct DriverCallbacks
            {
                    std::function<const TemplateSkeleton*(hir::DefId)> OnDemandSkeletonBuilder;
                    std::function<void(hir::TypeId, core::SourceId, core::SourceRange)> OnDemandNominalInstantiator;
                    OnDemandHostInstanceResolver HostInstanceResolver;
                    std::function<const AttributeDef*(hir::DefId)> OnDemandAttributeRegistrar;
                    std::function<const DecoratorDef*(hir::DefId)> OnDemandDecoratorRegistrar;
                    std::function<void(const hir::MonomorphKey*, std::size_t)> PlanInvalidationCallback;
                    std::function<void(const QueryKey&)> InstantiatorInvalidator;
            };

            DriverCallbacks& driverCallbacks() noexcept
            {
                return Drivers.empty() ? StandaloneCallbacks : *Drivers.back();
            }

            DriverCallbacks StandaloneCallbacks;
            std::vector<DriverCallbacks*> Drivers;

            void commitComputedLayout(hir::TypeLayout Layout);
            void invalidateCachedTypeKey(hir::TypeId Type);
            std::vector<hir::TypeId> invalidateLayout(hir::TypeId Type);
            void invalidateFfiSafety(hir::TypeId Type) noexcept;
            void invalidateMaterializeType(const QueryKey& Key) noexcept;
            void invalidateProtocolCapability(const QueryKey& Key) noexcept;
            std::vector<hir::TypeId> invalidateHierarchy(hir::TypeId Type);
            void invalidateDeclDetails(const InstantiatedDeclKey& Key) noexcept;
            void invalidateGlobalDeclType(const InstantiatedDeclKey& Key) noexcept;
            void invalidateDecodedAttrs(const InstantiatedDeclKey& Key) noexcept;
            void invalidateInstantiatedAttrs(const InstantiatedDeclKey& Key) noexcept;
            void invalidateValidatedExtend(hir::DefId ExtendDef) noexcept;
            void invalidateAttributeOrDecoratorDef(hir::DefId Def) noexcept;
            void invalidateExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) noexcept;
            void invalidateLoweredBody(const BodyLookupKey& Key) noexcept;
            void invalidateComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) noexcept;
            void invalidateGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) noexcept;
            void invalidateReflectTypeInfo(hir::TypeId Type) noexcept;
            void invalidateCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) noexcept;

            struct RuntimeState;
            struct RuntimeDeleter
            {
                    void operator()(RuntimeState* State) const noexcept;
            };

            std::unique_ptr<RuntimeState, RuntimeDeleter> createRuntime();
            void resetRuntimeQueries() noexcept;
            void runtimeInvalidateSubgraph(const QueryKey& Root);
            std::size_t runtimeCurrentWriteVersion() const noexcept;
            std::size_t runtimeVisibleVersion(const QueryKey& Key) const noexcept;
            bool runtimeIsActiveOnStack(const QueryKey& Key) const noexcept;
            void runtimeRecordDependency(const QueryKey& TargetKey, core::SourceId UseSource, core::SourceRange UseSpan, bool Complete) const;
            void runtimeRegisterModuleInGraph(ModuleId Id, std::string PackageName);
            std::unique_ptr<SourceModuleProvider> runtimeCreateSourceModule(ModuleId Id, std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot);

            SemaContext& Context;
            const target::TargetContext& Target;
            SemaSessionOptions Options;
            std::uint32_t MetadataHydrationDepth = 0U;
            std::optional<ModuleLoadError> FirstModuleLoadFailure;
            std::optional<frontend::preprocessor::PreprocessorEnvDigest> PreprocEnvDigest;
            std::unique_ptr<LintScopeStack> ActiveLintScopes;
            std::unique_ptr<SemaDiagEmitter> DiagEmitter;
            hir::HirArena Arena;
            hir::TypeTable Types;
            hir::LayoutTable Layouts;
            frontend::ast::ASTContext SyntheticAst;
            std::unique_ptr<ConstValPool> ConstPool;
            std::unique_ptr<WellKnownItems> CoreItems;
            std::vector<std::unique_ptr<ModuleInterface>> Modules;
            std::unordered_map<ModuleId, SourceModuleProvider*> SourceModules;
            std::vector<ModuleId> LoadedDependencies;
            std::vector<ModuleId> CoreModules;
            std::unordered_map<std::string, ModuleId, core::TransparentStringHash, std::equal_to<>> PathToModule;
            std::unordered_map<std::string, ModuleId, core::TransparentStringHash, std::equal_to<>> PhysicalKeyToModule;
            const std::deque<SemDeclHeader>& allDeclHeaders(ModuleId Module) const noexcept;
            std::vector<std::deque<SemDeclHeader>> DeclHeadersByModule;
            std::vector<UnitTestEntry> UnitTests;
            struct ExtensionLintScopeRecord
            {
                    bool AllowAll = false;
                    std::unordered_set<core::Name> Names;
            };
            std::unordered_map<ExtensionLintSite, ExtensionLintScopeRecord, ExtensionLintSiteHash> ExtensionLintScopes;
            std::unordered_map<InstantiatedDeclKey, InstanceWrapState, InstantiatedDeclKeyHash> InstanceWrapStates;
            std::deque<DeclAttrSummary> OwnedAttrSummaries;
            std::unordered_map<hir::DefId, std::unique_ptr<TemplateSkeleton>, hir::DefIdHash> TemplateSkeletons;
            InstanceOutputRegistry InstanceOutputs;
            std::vector<std::pair<InstantiatedDeclKey, StageViewId>> ActiveStageViews;
            std::unordered_map<hir::DefId, std::vector<hir::DefId>, hir::DefIdHash> LoweredWrapChains;
            std::unordered_map<hir::DefId, std::uint32_t, hir::DefIdHash> WrapLayerDepths;
            std::unordered_map<hir::DefId, hir::DefId, hir::DefIdHash> CompanionToAttrDef;
            struct AttrRecordMountKey
            {
                    bool IsDecl = true;
                    hir::DefId DeclDef;
                    const hir::MonomorphKey* InstanceKey = nullptr;
                    SyntaxRootId SyntaxRoot;
                    std::uint32_t AstNodeOrdinal = 0;
                    std::uint32_t MountOrdinal = 0;

                    bool operator==(const AttrRecordMountKey& Other) const noexcept = default;
            };
            struct AttrRecordMountKeyHash
            {
                    std::size_t operator()(const AttrRecordMountKey& Key) const noexcept;
            };
            std::unordered_map<AttrRecordMountKey, std::uint32_t, AttrRecordMountKeyHash> MountAttrRecordSlots;
            std::deque<QuoteTemplateRecord> QuoteTemplates;
            std::deque<HirSourceOrigin> HirOrigins;
            std::deque<StageViewRecord> StageViews;
            std::deque<StaticValidationItem> OwnedValidationItems;
            std::deque<ExpandedDeclPosition> OwnedDeclPositions;
            std::unordered_map<std::uint32_t, CodeFragmentId> OwnerToFragment;
            std::unordered_map<const frontend::ast::ASTContext*, BorrowedQuoteLoader> BorrowedQuoteContexts;
            std::vector<std::optional<ImportedCodeFragmentOrigin>> FragmentOrigins;
            std::vector<bool> CompletedFragments;
            std::deque<CodeFragmentRecord> CodeFragments;
            std::unordered_map<hir::TypeId, CachedTypeKey> CachedTypeKeys;
            std::unordered_map<std::uint32_t, std::unordered_map<std::string, hir::DefId, core::TransparentStringHash, std::equal_to<>>> InstantiatedDeclByStableKey;
            std::unordered_map<hir::DefId, std::vector<DefaultArgRecord>, hir::DefIdHash> CheckedDefaultArgs;
            std::unordered_map<std::uint32_t, std::uint32_t> NextClosureOrderByModule;
            std::unordered_map<std::uint32_t, std::vector<const hir::HirFuncBody*>> ClosureBodiesByModule;
            std::unique_ptr<VersionedCacheStore> Caches;
            // Must remain the last member so QueryEngine unwinds active frames before Caches and session tables are destroyed.
            std::unique_ptr<RuntimeState, RuntimeDeleter> Runtime;
    };
} // namespace ink::sema

#endif
