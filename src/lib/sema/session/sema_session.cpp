#include "ink/sema/session/sema_session.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/query/protocol_query_cache.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <utility>

namespace ink::sema
{
    struct QueryCacheWrites
    {
            std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash> LoweredBodies;
            std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> ComptimeConstVals;
            std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> MaterializedGlobalInits;
    };

    namespace
    {
        hir::GenericArg deepCopyGenericArg(hir::HirArena& Arena, const hir::GenericArg& Arg)
        {
            hir::GenericArg Copy = Arg;
            if (Arg.IsPack && !Arg.PackElements.empty())
            {
                std::vector<hir::GenericArg> Elements;
                Elements.reserve(Arg.PackElements.size());
                for (const hir::GenericArg& Elem : Arg.PackElements)
                {
                    Elements.push_back(deepCopyGenericArg(Arena, Elem));
                }
                Copy.PackElements = Arena.copySlice<hir::GenericArg>(Elements);
            }
            return Copy;
        }
    } // namespace

    SemaSession::SemaSession(SemaContext& Context, const target::TargetContext& Target, SemaSessionOptions Options)
        : Context(Context),
          Target(Target),
          Options(std::move(Options)),
          ActiveLintScopes(std::make_unique<LintScopeStack>()),
          DiagEmitter(std::make_unique<SemaDiagEmitter>(Context.diagnostics(), Context.lintRegistry(), *ActiveLintScopes, this->Options)),
          Arena(),
          Types(Arena, this->Target),
          Layouts(Types),
          SyntheticAst(),
          Queries(std::make_unique<QueryEngine>(*this, *DiagEmitter)),
          ProtocolCache(std::make_unique<ProtocolQueryCache>()),
          Hygiene(std::make_unique<HygieneTable>()),
          Resolver(std::make_unique<NameResolver>(*this)),
          ModulesGraph(std::make_unique<ModuleGraph>()),
          Extensions(std::make_unique<ExtendRegistry>(*this)),
          ConstPool(std::make_unique<ConstValPool>()),
          FileReader(std::make_unique<SandboxFileReader>()),
          InstRegistry(std::make_unique<InstanceOutputRegistry>()),
          CoreItems(std::make_unique<WellKnownItems>())
    {
        // Reserve origin 0 as the sentinel default origin.
        HirOrigins.push_back(HirSourceOrigin{});
    }

    SemaSession::~SemaSession() = default;

    const target::TargetContext& SemaSession::target() const noexcept
    {
        return Target;
    }

    const SemaSessionOptions& SemaSession::options() const noexcept
    {
        return Options;
    }

    void SemaSession::recordModuleLoadFailure(ModuleLoadError Error)
    {
        if (!FirstModuleLoadFailure.has_value())
        {
            FirstModuleLoadFailure = std::move(Error);
        }
    }

    const ModuleLoadError* SemaSession::firstModuleLoadFailure() const noexcept
    {
        return FirstModuleLoadFailure.has_value() ? &*FirstModuleLoadFailure : nullptr;
    }

    SemaDiagEmitter& SemaSession::diagEmitter() noexcept
    {
        return *DiagEmitter;
    }

    LintScopeStack& SemaSession::lintScopes() noexcept
    {
        return *ActiveLintScopes;
    }

    void SemaSession::recordExtensionLintScope(ExtensionLintSite Site, std::span<const core::Name> Names, bool AllowAll)
    {
        ExtensionLintScopeEntry Entry;
        Entry.AllowAll = AllowAll;
        Entry.AllowedRuleNames.reserve(Names.size());
        for (core::Name Name : Names)
        {
            Entry.AllowedRuleNames.emplace_back(core::NamePool::instance().text(Name));
        }
        for (auto& [ExistingSite, ExistingEntry] : ExtensionLintScopes)
        {
            if (ExistingSite == Site)
            {
                ExistingEntry = std::move(Entry);
                return;
            }
        }
        ExtensionLintScopes.emplace_back(std::move(Site), std::move(Entry));
    }

    std::optional<bool> SemaSession::isExtensionSuppressed(ExtensionLintSite Site, std::string_view RuleName) const
    {
        for (const auto& [ExistingSite, Entry] : ExtensionLintScopes)
        {
            if (ExistingSite == Site)
            {
                if (Entry.AllowAll)
                {
                    return true;
                }
                return std::ranges::find(Entry.AllowedRuleNames, RuleName) != Entry.AllowedRuleNames.end();
            }
        }
        return std::nullopt;
    }

    hir::HirArena& SemaSession::hirArena() noexcept
    {
        return Arena;
    }

    hir::HirOriginId SemaSession::registerHirOrigin(const HirSourceOrigin& Origin)
    {
        const hir::HirOriginId Id{static_cast<std::uint32_t>(HirOrigins.size())};
        HirOrigins.push_back(Origin);
        return Id;
    }

    const HirSourceOrigin* SemaSession::findHirOrigin(hir::HirOriginId Id) const noexcept
    {
        return Id.Index < HirOrigins.size() ? &HirOrigins[Id.Index] : nullptr;
    }

    QueryEngine& SemaSession::queryEngine() noexcept
    {
        return *Queries;
    }

    ProtocolQueryCache& SemaSession::protocolQueryCache() noexcept
    {
        return *ProtocolCache;
    }

    ExtendRegistry& SemaSession::extendRegistry() noexcept
    {
        return *Extensions;
    }

    InstanceOutputRegistry& SemaSession::instantiationRegistry() noexcept
    {
        return *InstRegistry;
    }

    frontend::ast::ASTContext& SemaSession::syntheticAstContext() noexcept
    {
        return SyntheticAst;
    }

    std::expected<ModuleId, core::Diagnostic> SemaSession::registerSourceModule(std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot)
    {
        if (PathToModule.contains(CanonicalPath))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePhysicalFileAlias>(core::SourceRange{}, CanonicalPath, PhysicalFileKey).source(Source).build());
        }
        if (!PhysicalFileKey.empty() && PhysicalKeyToModule.contains(PhysicalFileKey))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePhysicalFileAlias>(core::SourceRange{}, CanonicalPath, PhysicalFileKey).source(Source).build());
        }

        const ModuleId Id{static_cast<std::uint32_t>(Modules.size())};
        DeclHeadersByModule.emplace_back();
        PathToModule.emplace(CanonicalPath, Id);
        if (!PhysicalFileKey.empty())
        {
            PhysicalKeyToModule.emplace(PhysicalFileKey, Id);
        }
        ModulesGraph->registerModule(Id, PackageName);
        auto Provider = std::make_unique<SourceModuleProvider>(*this, Id, std::move(PackageName), std::move(CanonicalPath), std::move(PhysicalFileKey), IsDirectoryMod, Source, AstRoot);
        Modules.push_back(std::move(Provider));
        return Id;
    }

    std::expected<ModuleId, core::Diagnostic> SemaSession::attachMetadataModule(std::unique_ptr<ModuleInterface> DependencyProvider)
    {
        INK_CHECK(DependencyProvider != nullptr);
        const std::string CanonicalPath(DependencyProvider->canonicalPath());
        if (PathToModule.contains(CanonicalPath))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePhysicalFileAlias>(core::SourceRange{}, CanonicalPath, CanonicalPath).build());
        }
        const ModuleId Id{static_cast<std::uint32_t>(Modules.size())};
        DeclHeadersByModule.emplace_back();
        PathToModule.emplace(CanonicalPath, Id);
        ModulesGraph->registerModule(Id, std::string(DependencyProvider->packageName()));
        LoadedDependencies.push_back(Id);
        Modules.push_back(std::move(DependencyProvider));
        return Id;
    }

    ModuleInterface* SemaSession::getModule(ModuleId Id) const noexcept
    {
        return Id.valid() && Id.Index < Modules.size() ? Modules[Id.Index].get() : nullptr;
    }

    SourceModuleProvider* SemaSession::getSourceModule(ModuleId Id) const noexcept
    {
        ModuleInterface* Interface = getModule(Id);
        if (Interface == nullptr || Interface->isLoadedFromMetadata())
        {
            return nullptr;
        }
        return static_cast<SourceModuleProvider*>(Interface);
    }

    std::optional<ModuleId> SemaSession::findModuleByPath(std::string_view CanonicalPath) const noexcept
    {
        const auto Found = PathToModule.find(std::string(CanonicalPath));
        return Found != PathToModule.end() ? std::optional<ModuleId>(Found->second) : std::nullopt;
    }

    std::span<const ModuleId> SemaSession::loadedDependencyModules() const noexcept
    {
        return LoadedDependencies;
    }

    void SemaSession::setCoreModules(std::vector<ModuleId> ModulesList)
    {
        CoreModules = std::move(ModulesList);
    }

    std::span<const ModuleId> SemaSession::coreModules() const noexcept
    {
        return CoreModules;
    }

    hir::DefId SemaSession::allocateDefId(ModuleId OwnerModule, SemDeclHeader Header)
    {
        INK_CHECK(OwnerModule.valid() && OwnerModule.Index < DeclHeadersByModule.size());
        auto& Bucket = DeclHeadersByModule[OwnerModule.Index];
        const hir::DefId Id{OwnerModule.Index, static_cast<std::uint32_t>(Bucket.size())};
        Header.Def = Id;
        Bucket.push_back(std::move(Header));
        return Id;
    }

    const SemDeclHeader* SemaSession::findLoadedDeclHeader(hir::DefId Id) const noexcept
    {
        if (!Id.valid() || Id.ModuleIndex >= DeclHeadersByModule.size())
        {
            return nullptr;
        }
        const auto& Bucket = DeclHeadersByModule[Id.ModuleIndex];
        return Id.LocalDefIndex < Bucket.size() ? &Bucket[Id.LocalDefIndex] : nullptr;
    }

    std::expected<const SemDeclHeader*, ModuleLoadError> SemaSession::getDeclHeader(hir::DefId Id)
    {
        if (const SemDeclHeader* Loaded = findLoadedDeclHeader(Id))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{Id.ModuleIndex}))
        {
            return Mod->loadDeclHeader(Id);
        }
        return nullptr;
    }

    SemDeclHeader* SemaSession::getMutableDeclHeader(hir::DefId Id) noexcept
    {
        if (!Id.valid() || Id.ModuleIndex >= DeclHeadersByModule.size())
        {
            return nullptr;
        }
        auto& Bucket = DeclHeadersByModule[Id.ModuleIndex];
        return Id.LocalDefIndex < Bucket.size() ? &Bucket[Id.LocalDefIndex] : nullptr;
    }

    const DeclAttrSummary* SemaSession::storeDeclAttrSummary(DeclAttrSummary Summary)
    {
        OwnedAttrSummaries.push_back(std::move(Summary));
        return &OwnedAttrSummaries.back();
    }

    void SemaSession::recordUnitTest(UnitTestEntry Entry)
    {
        UnitTests.push_back(std::move(Entry));
    }

    std::span<const UnitTestEntry> SemaSession::unitTests() const noexcept
    {
        return UnitTests;
    }

    void SemaSession::storeInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance, std::span<const AppliedAttribute> AppliedAttrs, const DeclAttrSummary* DecodedAttrs)
    {
        InstantiatedAttrs[InstantiatedDeclKey{Def, Instance}] = InstantiatedDeclAttrs{Arena.copySlice(AppliedAttrs), DecodedAttrs};
    }

    const InstantiatedDeclAttrs* SemaSession::findInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        const auto Found = InstantiatedAttrs.find(InstantiatedDeclKey{Def, Instance});
        return Found != InstantiatedAttrs.end() ? &Found->second : nullptr;
    }

    std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> SemaSession::getInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        if (const InstantiatedDeclAttrs* Loaded = findInstantiatedAttrs(Def, Instance))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{Def.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadInstantiatedAttrs(Def, Instance);
        }
        return nullptr;
    }

    void SemaSession::storeFunctionDetail(hir::DefId Def, SemFunctionDetail Detail, const hir::MonomorphKey* Instance)
    {
        Detail.CheckedWin32ParamStackBytes.reset();
        FunctionDetails[InstantiatedDeclKey{Def, Instance}] = std::make_unique<SemFunctionDetail>(std::move(Detail));
    }

    void SemaSession::storeVarDetail(hir::DefId Def, SemVarDetail Detail, const hir::MonomorphKey* Instance)
    {
        VarDetails[InstantiatedDeclKey{Def, Instance}] = std::make_unique<SemVarDetail>(std::move(Detail));
    }

    void SemaSession::storeTypeAliasDetail(hir::DefId Def, SemTypeAliasDetail Detail, const hir::MonomorphKey* Instance)
    {
        TypeAliasDetails[InstantiatedDeclKey{Def, Instance}] = std::make_unique<SemTypeAliasDetail>(std::move(Detail));
    }

    void SemaSession::storeEnumVariantDetail(hir::DefId Def, SemEnumVariantDetail Detail, const hir::MonomorphKey* Instance)
    {
        EnumVariantDetails[InstantiatedDeclKey{Def, Instance}] = std::make_unique<SemEnumVariantDetail>(std::move(Detail));
    }

    const SemFunctionDetail* SemaSession::readFunctionSignature(hir::DefId Def, core::SourceId UseSource, core::SourceRange UseSpan, const hir::MonomorphKey* Instance) const
    {
        const auto Found = FunctionDetails.find(InstantiatedDeclKey{Def, Instance});
        const auto Key = QueryKey::makeDecl(QueryKind::DeclSignature, Def, Instance);
        if (!Queries->isActiveOnStack(Key))
        {
            Queries->recordDependency(Key, UseSource, UseSpan, Found != FunctionDetails.end());
        }
        return Found != FunctionDetails.end() ? Found->second.get() : nullptr;
    }

    const SemFunctionDetail* SemaSession::findFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        return readFunctionSignature(Def, {}, {}, Instance);
    }

    const SemVarDetail* SemaSession::findVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        const auto Found = VarDetails.find(InstantiatedDeclKey{Def, Instance});
        return Found != VarDetails.end() ? Found->second.get() : nullptr;
    }

    std::expected<const SemFunctionDetail*, ModuleLoadError> SemaSession::getFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        if (const SemFunctionDetail* Loaded = findFunctionDetail(Def, Instance))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{Def.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadFunctionDetail(Def, Instance);
        }
        return nullptr;
    }

    std::expected<const SemVarDetail*, ModuleLoadError> SemaSession::getVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        if (const SemVarDetail* Loaded = findVarDetail(Def, Instance))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{Def.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadVarDetail(Def, Instance);
        }
        return nullptr;
    }

    std::expected<const SemTypeAliasDetail*, ModuleLoadError> SemaSession::getTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        const auto Found = TypeAliasDetails.find(InstantiatedDeclKey{Def, Instance});
        if (Found != TypeAliasDetails.end())
        {
            return Found->second.get();
        }
        if (ModuleInterface* Mod = getModule(ModuleId{Def.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadTypeAliasDetail(Def, Instance);
        }
        return nullptr;
    }

    std::expected<const SemEnumVariantDetail*, ModuleLoadError> SemaSession::getEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        const auto Found = EnumVariantDetails.find(InstantiatedDeclKey{Def, Instance});
        if (Found != EnumVariantDetails.end())
        {
            return Found->second.get();
        }
        if (ModuleInterface* Mod = getModule(ModuleId{Def.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadEnumVariantDetail(Def, Instance);
        }
        return nullptr;
    }

    const hir::MonomorphKey* SemaSession::internMonomorphKey(const hir::MonomorphKey& RawKey)
    {
        if (const auto Found = InternedMonomorphKeys.find(RawKey); Found != InternedMonomorphKeys.end())
        {
            return Found->second;
        }
        auto* Interned = Arena.create<hir::MonomorphKey>();
        Interned->ParentInstance = RawKey.ParentInstance != nullptr ? internMonomorphKey(*RawKey.ParentInstance) : nullptr;
        Interned->TemplateDef = RawKey.TemplateDef;
        if (!RawKey.CanonicalArgs.empty())
        {
            std::vector<hir::GenericArg> CopiedArgs;
            CopiedArgs.reserve(RawKey.CanonicalArgs.size());
            for (const hir::GenericArg& Arg : RawKey.CanonicalArgs)
            {
                CopiedArgs.push_back(deepCopyGenericArg(Arena, Arg));
            }
            Interned->CanonicalArgs = Arena.copySlice<hir::GenericArg>(CopiedArgs);
        }
        Interned->ForwardModes = Arena.copySlice(RawKey.ForwardModes);
        InternedMonomorphKeys.emplace(*Interned, Interned);
        return Interned;
    }

    StageViewId SemaSession::registerStageView(const StageViewRecord& View)
    {
        StageViewRecord Copy = View;
        Copy.Id = StageViewId{static_cast<std::uint32_t>(StageViews.size())};
        StageViews.push_back(Copy);
        return Copy.Id;
    }

    const StageViewRecord* SemaSession::findStageView(StageViewId Id) const noexcept
    {
        return Id.Index < StageViews.size() ? &StageViews[Id.Index] : nullptr;
    }

    std::uint32_t SemaSession::registerQuoteTemplate(QuoteTemplateRecord Template)
    {
        const auto Id = static_cast<std::uint32_t>(QuoteTemplates.size());
        Template.TemplateId = Id;
        QuoteTemplates.push_back(std::move(Template));
        return Id;
    }

    const QuoteTemplateRecord* SemaSession::findQuoteTemplate(std::uint32_t SessionTemplateId) const noexcept
    {
        return SessionTemplateId < QuoteTemplates.size() ? &QuoteTemplates[SessionTemplateId] : nullptr;
    }

    CodeFragmentId SemaSession::reserveCodeFragment(std::optional<ImportedCodeFragmentOrigin> Origin)
    {
        const CodeFragmentId Id{static_cast<std::uint32_t>(CodeFragments.size())};
        const std::uint32_t Owner = SyntheticAst.allocateQuoteSubstitutionOwner();
        CodeFragmentRecord Placeholder;
        Placeholder.Id = Id;
        Placeholder.PrimarySubstitutionOwner = Owner;
        CodeFragments.push_back(std::move(Placeholder));
        FragmentOrigins.push_back(Origin);
        CompletedFragments.push_back(false);
        OwnerToFragment[Owner] = Id;
        return Id;
    }

    std::uint32_t SemaSession::substitutionOwner(CodeFragmentId Id) const noexcept
    {
        return Id.valid() && Id.Index < CodeFragments.size() ? CodeFragments[Id.Index].PrimarySubstitutionOwner : frontend::ast::QuoteSubstitution::InvalidOwner;
    }

    bool SemaSession::registerReplayOwner(CodeFragmentId Id, std::uint32_t Owner)
    {
        if (!Id.valid() || Id.Index >= CodeFragments.size() || Owner == frontend::ast::QuoteSubstitution::InvalidOwner || OwnerToFragment.contains(Owner))
        {
            return false;
        }
        OwnerToFragment[Owner] = Id;
        return true;
    }

    bool SemaSession::finishCodeFragment(CodeFragmentId Id, CodeFragmentRecord Fragment)
    {
        if (!Id.valid() || Id.Index >= CodeFragments.size() || CompletedFragments[Id.Index])
        {
            return false;
        }
        Fragment.Id = Id;
        Fragment.PrimarySubstitutionOwner = CodeFragments[Id.Index].PrimarySubstitutionOwner;
        CodeFragments[Id.Index] = std::move(Fragment);
        CompletedFragments[Id.Index] = true;
        return true;
    }

    CodeFragmentId SemaSession::findFragmentByOwner(std::uint32_t Owner) const noexcept
    {
        const auto Found = OwnerToFragment.find(Owner);
        return Found != OwnerToFragment.end() ? Found->second : CodeFragmentId{};
    }

    std::optional<ImportedCodeFragmentOrigin> SemaSession::findFragmentOrigin(CodeFragmentId Id) const noexcept
    {
        return Id.valid() && Id.Index < FragmentOrigins.size() ? FragmentOrigins[Id.Index] : std::nullopt;
    }

    const CodeFragmentRecord* SemaSession::findCodeFragment(CodeFragmentId SessionFragmentId) const noexcept
    {
        if (!SessionFragmentId.valid() || SessionFragmentId.Index >= CodeFragments.size() || !CompletedFragments[SessionFragmentId.Index])
        {
            return nullptr;
        }
        return &CodeFragments[SessionFragmentId.Index];
    }

    void SemaSession::storeTemplateSkeleton(hir::DefId TemplateDef, TemplateSkeleton Skeleton)
    {
        TemplateSkeletons[TemplateDef] = std::make_unique<TemplateSkeleton>(std::move(Skeleton));
    }

    std::expected<const TemplateSkeleton*, ModuleLoadError> SemaSession::getTemplateSkeleton(hir::DefId TemplateDef)
    {
        if (const auto Found = TemplateSkeletons.find(TemplateDef); Found != TemplateSkeletons.end())
        {
            return Found->second.get();
        }
        if (ModuleInterface* Mod = getModule(ModuleId{TemplateDef.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadTemplateSkeleton(TemplateDef);
        }
        return nullptr;
    }

    void SemaSession::storeExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance, ExpandedContainer Container)
    {
        ExpandedContainers[InstantiatedDeclKey{TargetDef, Instance}] = std::make_unique<ExpandedContainer>(std::move(Container));
    }

    const ExpandedContainer* SemaSession::findExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const auto Found = ExpandedContainers.find(InstantiatedDeclKey{TargetDef, Instance});
        return Found != ExpandedContainers.end() ? Found->second.get() : nullptr;
    }

    std::expected<const ExpandedContainer*, ModuleLoadError> SemaSession::getExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance)
    {
        if (const ExpandedContainer* Loaded = findExpandedContainer(TargetDef, Instance))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{TargetDef.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadDeclShape(TargetDef, Instance);
        }
        return nullptr;
    }

    void SemaSession::storeValidatedExtend(hir::DefId ExtendDef, ValidatedExtend Extend)
    {
        ValidatedExtends[ExtendDef] = std::make_unique<ValidatedExtend>(std::move(Extend));
    }

    const ValidatedExtend* SemaSession::findValidatedExtend(hir::DefId ExtendDef) const noexcept
    {
        const auto Found = ValidatedExtends.find(ExtendDef);
        return Found != ValidatedExtends.end() ? Found->second.get() : nullptr;
    }

    std::expected<const ValidatedExtend*, ModuleLoadError> SemaSession::getValidatedExtend(hir::DefId ExtendDef)
    {
        if (const ValidatedExtend* Loaded = findValidatedExtend(ExtendDef))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{ExtendDef.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadExtendDetail(ExtendDef);
        }
        return nullptr;
    }

    void SemaSession::storeNominalHierarchy(hir::TypeId Type, NominalHierarchyInfo Hierarchy)
    {
        NominalHierarchies[Type.Index] = std::make_unique<NominalHierarchyInfo>(std::move(Hierarchy));
    }

    const NominalHierarchyInfo* SemaSession::findNominalHierarchy(hir::TypeId Type) const noexcept
    {
        const auto Found = NominalHierarchies.find(Type.Index);
        return Found != NominalHierarchies.end() ? Found->second.get() : nullptr;
    }

    std::optional<bool> SemaSession::findFfiSafety(hir::TypeId Type) const noexcept
    {
        const auto Found = FfiSafetyCache.find(Type.Index);
        return Found != FfiSafetyCache.end() ? std::optional<bool>(Found->second) : std::nullopt;
    }

    void SemaSession::storeFfiSafety(hir::TypeId Type, bool IsSafe)
    {
        FfiSafetyCache[Type.Index] = IsSafe;
        Types.setFfiSafeFlag(Type, IsSafe);
    }

    void SemaSession::registerBuiltinAttributes(ModuleId BuiltinModule)
    {
        SourceModuleProvider* BuiltinMod = getSourceModule(BuiltinModule);
        INK_CHECK(BuiltinMod != nullptr);
        if (!BuiltinMod->rootScope().valid())
        {
            BuiltinMod->setRootScope(Resolver->createScope(ScopeId{}, BuiltinModule, ScopeKind::ModuleRoot));
        }
        const ScopeId RootScope = BuiltinMod->rootScope();
        const HygieneId RootHygiene = Hygiene->rootHygieneForModule(BuiltinModule);

        auto RegisterOne = [&](std::string_view NameText, BuiltinAttrKind Kind, std::array<std::uint64_t, 3> Masks, bool Repeatable, bool RawIdents)
        {
            const core::Name Name = core::NamePool::instance().intern(NameText);
            if (Resolver->scope(RootScope).Symbols.contains(Name))
            {
                return;
            }
            SemDeclHeader Header;
            Header.LexicalScope = RootScope;
            Header.Kind = SemDeclKind::Attribute;
            Header.Name = Name;
            Header.Visibility = frontend::ast::VisibilityKind::Public;
            Header.Hygiene = RootHygiene;
            Header.Origin.KeywordOriginModule = BuiltinModule;
            const hir::DefId Def = allocateDefId(BuiltinModule, std::move(Header));

            AttributeDef Attr;
            Attr.AttrDefId = Def;
            Attr.BuiltinKind = Kind;
            Attr.TargetMaskByScope = Masks;
            Attr.IsRepeatable = Repeatable;
            Attr.RawIdentifierArgs = RawIdents;
            RegisteredAttributes[Def] = std::make_unique<AttributeDef>(Attr);

            ScopeBindingEntry Entry;
            Entry.Def = Def;
            Entry.Hygiene = RootHygiene;
            Resolver->scope(RootScope).Symbols[Name].push_back(Entry);
        };

        for (const auto& Desc : builtinAttributes())
        {
            RegisterOne(Desc.Name, Desc.Kind, Desc.Masks, Desc.Repeatable, Desc.Shape == BuiltinArgShape::LintNames);
        }
    }

    const AttributeDef* SemaSession::findAttributeDef(hir::DefId AttrDef) const noexcept
    {
        const auto Found = RegisteredAttributes.find(AttrDef);
        return Found != RegisteredAttributes.end() ? Found->second.get() : nullptr;
    }

    std::expected<const AttributeDef*, ModuleLoadError> SemaSession::getAttributeDef(hir::DefId AttrDef)
    {
        if (const AttributeDef* Loaded = findAttributeDef(AttrDef))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{AttrDef.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadAttributeDef(AttrDef);
        }
        return nullptr;
    }

    bool SemaSession::registerCustomAttribute(const AttributeDef& Def)
    {
        const hir::DefId Key = Def.AttrDefId;
        if (RegisteredAttributes.contains(Key))
        {
            return false;
        }
        RegisteredAttributes[Key] = std::make_unique<AttributeDef>(Def);
        return true;
    }

    void SemaSession::registerDecoratorDef(hir::DefId DecDef, DecoratorDef Def)
    {
        RegisteredDecorators[DecDef] = std::make_unique<DecoratorDef>(std::move(Def));
    }

    const DecoratorDef* SemaSession::findDecoratorDef(hir::DefId DecDef) const noexcept
    {
        const auto Found = RegisteredDecorators.find(DecDef);
        return Found != RegisteredDecorators.end() ? Found->second.get() : nullptr;
    }

    std::expected<const DecoratorDef*, ModuleLoadError> SemaSession::getDecoratorDef(hir::DefId DecDef)
    {
        if (const DecoratorDef* Loaded = findDecoratorDef(DecDef))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{DecDef.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadDecoratorDef(DecDef);
        }
        return nullptr;
    }

    void SemaSession::setPreprocEnvDigest(std::optional<frontend::preprocessor::PreprocessorEnvDigest> Digest) noexcept
    {
        PreprocEnvDigest = Digest;
    }

    const std::optional<frontend::preprocessor::PreprocessorEnvDigest>& SemaSession::preprocEnvDigest() const noexcept
    {
        return PreprocEnvDigest;
    }

    void SemaSession::finishQueryWrites(std::size_t Version, bool Publish)
    {
        const auto Found = PendingWrites.find(Version);
        if (Found == PendingWrites.end())
        {
            return;
        }
        if (Publish)
        {
            for (const auto& [Key, Body] : Found->second->LoweredBodies)
            {
                LoweredBodies[Key] = Body;
            }
            for (const auto& [Key, Val] : Found->second->ComptimeConstVals)
            {
                ComptimeConstVals[Key] = Val;
            }
            for (const auto& [Key, Val] : Found->second->MaterializedGlobalInits)
            {
                MaterializedGlobalInits[Key] = Val;
            }
        }
        PendingWrites.erase(Found);
    }

    void SemaSession::registerLoweredBody(const BodyLookupKey& Key, const hir::HirFuncBody* Body)
    {
        INK_CHECK(Body && Body->IsFinalized);
#if INK_ENABLE_ASSERTIONS
        for (const auto& Slot : Body->LocalSlots)
        {
            if (Slot.Span.isValid())
            {
                const auto* Origin = findHirOrigin(Slot.Origin);
                INK_CHECK(Origin && Origin->Source == Slot.Source && Origin->Span == Slot.Span);
            }
        }
#endif
        const std::size_t Version = Queries->currentWriteVersion();
        if (Version != 0U)
        {
            auto& Slot = PendingWrites[Version];
            if (Slot == nullptr)
            {
                Slot = std::make_unique<QueryCacheWrites>();
            }
            Slot->LoweredBodies[Key] = Body;
            return;
        }
        LoweredBodies[Key] = Body;
    }

    const hir::HirFuncBody* SemaSession::findLoweredBody(const BodyLookupKey& Key) const noexcept
    {
        QueryKey QKey;
        QKey.Kind = QueryKind::LowerFuncBody;
        QKey.Body = Key;
        const std::size_t Version = Queries->visibleVersion(QKey);
        if (Version != 0U)
        {
            if (const auto PendingIt = PendingWrites.find(Version); PendingIt != PendingWrites.end())
            {
                if (const auto BodyIt = PendingIt->second->LoweredBodies.find(Key); BodyIt != PendingIt->second->LoweredBodies.end())
                {
                    return BodyIt->second;
                }
            }
        }
        const auto Found = LoweredBodies.find(Key);
        return Found != LoweredBodies.end() ? Found->second : nullptr;
    }

    std::expected<const hir::HirFuncBody*, ModuleLoadError> SemaSession::getLoweredBody(const BodyLookupKey& Key)
    {
        if (const hir::HirFuncBody* Loaded = findLoweredBody(Key))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{Key.OwnerDef.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadEvaluatableBody(Key);
        }
        return nullptr;
    }

    void SemaSession::registerComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance, hir::ConstValId Value)
    {
        const std::size_t Version = Queries->currentWriteVersion();
        if (Version != 0U)
        {
            auto& Slot = PendingWrites[Version];
            if (Slot == nullptr)
            {
                Slot = std::make_unique<QueryCacheWrites>();
            }
            Slot->ComptimeConstVals[InstantiatedDeclKey{ConstDef, Instance}] = Value;
            return;
        }
        ComptimeConstVals[InstantiatedDeclKey{ConstDef, Instance}] = Value;
    }

    std::optional<hir::ConstValId> SemaSession::findComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const InstantiatedDeclKey Key{ConstDef, Instance};
        QueryKey QKey;
        QKey.Kind = QueryKind::ComptimeConstEval;
        QKey.TargetDef = ConstDef;
        QKey.InstanceKey = Instance;
        const std::size_t Version = Queries->visibleVersion(QKey);
        if (Version != 0U)
        {
            if (const auto PendingIt = PendingWrites.find(Version); PendingIt != PendingWrites.end())
            {
                if (const auto It = PendingIt->second->ComptimeConstVals.find(Key); It != PendingIt->second->ComptimeConstVals.end())
                {
                    return It->second;
                }
            }
        }
        const auto Found = ComptimeConstVals.find(Key);
        return Found != ComptimeConstVals.end() ? std::optional<hir::ConstValId>(Found->second) : std::nullopt;
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SemaSession::getComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance)
    {
        if (const auto Loaded = findComptimeConstVal(ConstDef, Instance))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{ConstDef.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadComptimeConstVal(ConstDef, Instance);
        }
        return std::nullopt;
    }

    void SemaSession::registerMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance, hir::ConstValId Value)
    {
        const std::size_t Version = Queries->currentWriteVersion();
        if (Version != 0U)
        {
            auto& Slot = PendingWrites[Version];
            if (Slot == nullptr)
            {
                Slot = std::make_unique<QueryCacheWrites>();
            }
            Slot->MaterializedGlobalInits[InstantiatedDeclKey{GlobalDef, Instance}] = Value;
            return;
        }
        MaterializedGlobalInits[InstantiatedDeclKey{GlobalDef, Instance}] = Value;
    }

    std::optional<hir::ConstValId> SemaSession::findMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const InstantiatedDeclKey Key{GlobalDef, Instance};
        QueryKey QKey;
        QKey.Kind = QueryKind::GlobalInitValue;
        QKey.TargetDef = GlobalDef;
        QKey.InstanceKey = Instance;
        const std::size_t Version = Queries->visibleVersion(QKey);
        if (Version != 0U)
        {
            if (const auto PendingIt = PendingWrites.find(Version); PendingIt != PendingWrites.end())
            {
                if (const auto It = PendingIt->second->MaterializedGlobalInits.find(Key); It != PendingIt->second->MaterializedGlobalInits.end())
                {
                    return It->second;
                }
            }
        }
        const auto Found = MaterializedGlobalInits.find(Key);
        return Found != MaterializedGlobalInits.end() ? std::optional<hir::ConstValId>(Found->second) : std::nullopt;
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SemaSession::getMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance)
    {
        if (const auto Loaded = findMaterializedGlobalInit(GlobalDef, Instance))
        {
            return Loaded;
        }
        if (ModuleInterface* Mod = getModule(ModuleId{GlobalDef.ModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
        {
            return Mod->loadMaterializedGlobalInit(GlobalDef, Instance);
        }
        return std::nullopt;
    }

    void SemaSession::storeReflectTypeInfo(hir::TypeId Type, ComptimeValue Value)
    {
        ReflectTypeInfoCache[Type.Index] = std::make_unique<ComptimeValue>(std::move(Value));
    }

    const ComptimeValue* SemaSession::findReflectTypeInfo(hir::TypeId Type) const noexcept
    {
        const auto Found = ReflectTypeInfoCache.find(Type.Index);
        return Found != ReflectTypeInfoCache.end() ? Found->second.get() : nullptr;
    }

    void SemaSession::storeCtorDelegationTarget(const InstantiatedDeclKey& CtorKey, std::optional<InstantiatedDeclKey> TargetKey)
    {
        CtorDelegationTargets[CtorKey] = TargetKey;
    }

    const std::optional<InstantiatedDeclKey>* SemaSession::findCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) const noexcept
    {
        const auto Found = CtorDelegationTargets.find(CtorKey);
        return Found != CtorDelegationTargets.end() ? &Found->second : nullptr;
    }

    const std::deque<SemDeclHeader>& SemaSession::declHeadersInModule(ModuleId Module) const noexcept
    {
        INK_CHECK(Module.valid() && Module.Index < DeclHeadersByModule.size());
        return DeclHeadersByModule[Module.Index];
    }

    const std::unordered_map<InstantiatedDeclKey, InstantiatedDeclAttrs, InstantiatedDeclKeyHash>& SemaSession::allInstantiatedAttrs() const noexcept
    {
        return InstantiatedAttrs;
    }

    const std::unordered_map<hir::MonomorphKey, const hir::MonomorphKey*, hir::MonomorphKeyHash>& SemaSession::allInternedMonomorphKeys() const noexcept
    {
        return InternedMonomorphKeys;
    }

    const std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash>& SemaSession::allLoweredBodies() const noexcept
    {
        return LoweredBodies;
    }

    const std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash>& SemaSession::allComptimeConstVals() const noexcept
    {
        return ComptimeConstVals;
    }

    const std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash>& SemaSession::allMaterializedGlobalInits() const noexcept
    {
        return MaterializedGlobalInits;
    }

    const std::deque<QuoteTemplateRecord>& SemaSession::quoteTemplates() const noexcept
    {
        return QuoteTemplates;
    }

    std::vector<const CodeFragmentRecord*> SemaSession::codeFragments() const
    {
        std::vector<const CodeFragmentRecord*> Completed;
        for (std::size_t Index = 0; Index < CodeFragments.size(); ++Index)
        {
            if (CompletedFragments[Index])
            {
                Completed.push_back(&CodeFragments[Index]);
            }
        }
        return Completed;
    }

    void SemaSession::invalidateLayout(hir::TypeId Type) noexcept
    {
        Layouts.invalidateLayout(Type);
        for (auto& [Key, Function] : FunctionDetails)
        {
            if (Function->CheckedWin32ParamStackBytes)
            {
                Function->CheckedWin32ParamStackBytes.reset();
            }
        }
    }

    void SemaSession::invalidateFfiSafety(hir::TypeId Type) noexcept
    {
        FfiSafetyCache.erase(Type.Index);
        if (Type.valid() && Type.Index < Types.typeCount())
        {
            Types.setFfiSafeFlag(Type, false);
        }
    }

    void SemaSession::invalidateHierarchy(hir::TypeId Type) noexcept
    {
        NominalHierarchies.erase(Type.Index);
    }

    void SemaSession::invalidateDeclDetails(const InstantiatedDeclKey& Key) noexcept
    {
        FunctionDetails.erase(Key);
        VarDetails.erase(Key);
        TypeAliasDetails.erase(Key);
        EnumVariantDetails.erase(Key);
    }

    void SemaSession::invalidateInstantiatedAttrs(const InstantiatedDeclKey& Key) noexcept
    {
        InstantiatedAttrs.erase(Key);
    }

    void SemaSession::invalidateValidatedExtend(hir::DefId ExtendDef) noexcept
    {
        ValidatedExtends.erase(ExtendDef);
    }

    void SemaSession::invalidateAttributeOrDecoratorDef(hir::DefId Def) noexcept
    {
        RegisteredAttributes.erase(Def);
        RegisteredDecorators.erase(Def);
    }

    void SemaSession::invalidateExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) noexcept
    {
        ExpandedContainers.erase(InstantiatedDeclKey{TargetDef, Instance});
    }

    void SemaSession::invalidateLoweredBody(const BodyLookupKey& Key) noexcept
    {
        LoweredBodies.erase(Key);
    }

    void SemaSession::invalidateComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) noexcept
    {
        ComptimeConstVals.erase(InstantiatedDeclKey{ConstDef, Instance});
    }

    void SemaSession::invalidateMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) noexcept
    {
        MaterializedGlobalInits.erase(InstantiatedDeclKey{GlobalDef, Instance});
    }

    void SemaSession::invalidateReflectTypeInfo(hir::TypeId Type) noexcept
    {
        ReflectTypeInfoCache.erase(Type.Index);
    }

    void SemaSession::invalidateCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) noexcept
    {
        CtorDelegationTargets.erase(CtorKey);
    }
} // namespace ink::sema
