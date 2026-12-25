#include "ink/sema/session/sema_session.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/core_define.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/session_runtime.h"

#include <utility>

namespace ink::sema
{
    struct QueryCacheWrites
    {
            std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash> LoweredBodies;
            std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> ComptimeConstVals;
            std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> MaterializedGlobalInits;
            std::unordered_map<hir::TypeId, FfiSafetyResult> FfiSafety;
            std::unordered_map<hir::TypeId, const hir::TypeLayout*> Layouts;
            std::unordered_map<hir::DefId, const DeclAttrSummary*, hir::DefIdHash> DecodedHeaderAttrs;
            std::unordered_map<InstantiatedDeclKey, InstantiatedDeclAttrs, InstantiatedDeclKeyHash> InstantiatedAttrs;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<SemFunctionDetail>, InstantiatedDeclKeyHash> FunctionDetails;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<SemVarDetail>, InstantiatedDeclKeyHash> VarDetails;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<SemTypeAliasDetail>, InstantiatedDeclKeyHash> TypeAliasDetails;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<SemEnumVariantDetail>, InstantiatedDeclKeyHash> EnumVariantDetails;
            std::unordered_map<InstantiatedDeclKey, std::unique_ptr<ExpandedContainer>, InstantiatedDeclKeyHash> ExpandedContainers;
            std::unordered_map<hir::DefId, std::unique_ptr<ValidatedExtend>, hir::DefIdHash> ValidatedExtends;
            std::unordered_map<hir::TypeId, std::unique_ptr<NominalHierarchyInfo>> NominalHierarchies;
            std::unordered_map<hir::TypeId, std::unique_ptr<ComptimeValue>> ReflectTypeInfos;
            std::unordered_map<InstantiatedDeclKey, std::optional<InstantiatedDeclKey>, InstantiatedDeclKeyHash> CtorDelegationTargets;
            std::unordered_map<hir::DefId, std::unique_ptr<AttributeDef>, hir::DefIdHash> RegisteredAttributes;
            std::unordered_map<hir::DefId, std::unique_ptr<DecoratorDef>, hir::DefIdHash> RegisteredDecorators;
    };

    namespace
    {
        template <typename LoadedType, typename LoadFn>
        std::expected<LoadedType, ModuleLoadError> loadFromMetadataOrDefault(SemaSession& Session, std::uint32_t OwnerModuleIndex, LoadedType Loaded, LoadedType EmptyValue, LoadFn&& Load)
        {
            if (Loaded)
            {
                return Loaded;
            }
            if (ModuleInterface* Mod = Session.getModule(ModuleId{OwnerModuleIndex}); Mod != nullptr && Mod->isLoadedFromMetadata())
            {
                return Load(*Mod);
            }
            return EmptyValue;
        }

        QueryCacheWrites& ensurePendingSlot(std::unordered_map<std::size_t, std::unique_ptr<QueryCacheWrites>>& PendingWrites, std::size_t Version)
        {
            auto& Slot = PendingWrites[Version];
            if (Slot == nullptr)
            {
                Slot = std::make_unique<QueryCacheWrites>();
            }
            return *Slot;
        }

        template <typename PendingMapType, typename KeyType, typename ValueType, typename MemberPtr>
        void writeVersionedValue(const SemaSessionRuntime& Runtime, PendingMapType& PendingWrites, auto& CommittedMap, MemberPtr PendingField, const KeyType& Key, ValueType Value)
        {
            const std::size_t Version = Runtime.currentWriteVersion();
            if (Version != 0U)
            {
                (ensurePendingSlot(PendingWrites, Version).*PendingField)[Key] = std::move(Value);
                return;
            }
            CommittedMap[Key] = std::move(Value);
        }

        template <typename PendingMapType, typename KeyType, typename ObjType, typename MemberPtr>
        void writeVersionedOwned(const SemaSessionRuntime& Runtime, PendingMapType& PendingWrites, auto& CommittedMap, MemberPtr PendingField, const KeyType& Key, ObjType Value)
        {
            auto Owned = std::make_unique<ObjType>(std::move(Value));
            const std::size_t Version = Runtime.currentWriteVersion();
            if (Version != 0U)
            {
                (ensurePendingSlot(PendingWrites, Version).*PendingField)[Key] = std::move(Owned);
                return;
            }
            CommittedMap[Key] = std::move(Owned);
        }

        template <typename ReturnType, typename PendingMapType, typename KeyType, typename MemberPtr>
        ReturnType readVersionedValue(const SemaSessionRuntime& Runtime, const PendingMapType& PendingWrites, const auto& CommittedMap, MemberPtr PendingField, const QueryKey& QKey, const KeyType& Key, ReturnType EmptyValue) noexcept
        {
            const std::size_t ActiveVer = Runtime.currentWriteVersion();
            if (ActiveVer != 0U)
            {
                if (const auto PendingIt = PendingWrites.find(ActiveVer); PendingIt != PendingWrites.end())
                {
                    const auto& FieldMap = (*PendingIt->second).*PendingField;
                    if (const auto It = FieldMap.find(Key); It != FieldMap.end())
                    {
                        return ReturnType(It->second);
                    }
                }
            }
            const std::size_t Version = Runtime.visibleVersion(QKey);
            if (Version != 0U && Version != ActiveVer)
            {
                if (const auto PendingIt = PendingWrites.find(Version); PendingIt != PendingWrites.end())
                {
                    const auto& FieldMap = (*PendingIt->second).*PendingField;
                    if (const auto It = FieldMap.find(Key); It != FieldMap.end())
                    {
                        return ReturnType(It->second);
                    }
                }
            }
            const auto Found = CommittedMap.find(Key);
            return Found != CommittedMap.end() ? ReturnType(Found->second) : EmptyValue;
        }

        template <typename PtrType, typename PendingMapType, typename KeyType, typename MemberPtr>
        PtrType readVersionedOwnedPtr(const SemaSessionRuntime& Runtime, const PendingMapType& PendingWrites, const auto& CommittedMap, MemberPtr PendingField, const QueryKey& QKey, const KeyType& Key, const QueryKey* SecondaryQKey = nullptr, const QueryKey* TertiaryQKey = nullptr) noexcept
        {
            const auto ProbeVersion = [&](std::size_t Ver) noexcept -> PtrType
            {
                if (Ver == 0U)
                {
                    return nullptr;
                }
                if (const auto PendingIt = PendingWrites.find(Ver); PendingIt != PendingWrites.end())
                {
                    const auto& FieldMap = (*PendingIt->second).*PendingField;
                    if (const auto It = FieldMap.find(Key); It != FieldMap.end())
                    {
                        return It->second.get();
                    }
                }
                return nullptr;
            };

            if (const PtrType ActiveHit = ProbeVersion(Runtime.currentWriteVersion()))
            {
                return ActiveHit;
            }
            if (const PtrType PrimaryHit = ProbeVersion(Runtime.visibleVersion(QKey)))
            {
                return PrimaryHit;
            }
            if (SecondaryQKey != nullptr)
            {
                if (const PtrType SecondaryHit = ProbeVersion(Runtime.visibleVersion(*SecondaryQKey)))
                {
                    return SecondaryHit;
                }
            }
            if (TertiaryQKey != nullptr)
            {
                if (const PtrType TertiaryHit = ProbeVersion(Runtime.visibleVersion(*TertiaryQKey)))
                {
                    return TertiaryHit;
                }
            }
            const auto Found = CommittedMap.find(Key);
            return Found != CommittedMap.end() ? Found->second.get() : nullptr;
        }
    } // namespace

    SemaSession::SemaSession(SemaContext& Context, const target::TargetContext& Target, SemaSessionOptions Options)
        : Context(Context),
          Target(Target),
          Options(std::move(Options)),
          ActiveLintScopes(std::make_unique<LintScopeStack>()),
          DiagEmitter(std::make_unique<SemaDiagEmitter>(Context.diagnostics(), Context.lintRegistry(), *ActiveLintScopes, this->Options.LintOverrides, this->Options.Cancel)),
          Arena(),
          Types(Arena, this->Target),
          Layouts(Arena, Types),
          SyntheticAst(),
          ConstPool(std::make_unique<ConstValPool>()),
          CoreItems(std::make_unique<WellKnownItems>()),
          Runtime(createDefaultSemaSessionRuntime(*this))
    {
        // Reserve origin 0 as the sentinel default origin.
        HirOrigins.push_back(HirSourceOrigin{});
    }

    SemaSession::~SemaSession()
    {
        if (Runtime != nullptr)
        {
            Runtime->resetQueries();
        }
    }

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
        return Runtime->queryEngine();
    }

    const QueryEngine& SemaSession::queryEngine() const noexcept
    {
        return Runtime->queryEngine();
    }

    HygieneTable& SemaSession::hygieneTable() noexcept
    {
        return Runtime->hygieneTable();
    }

    const HygieneTable& SemaSession::hygieneTable() const noexcept
    {
        return Runtime->hygieneTable();
    }

    NameResolver& SemaSession::nameResolver() noexcept
    {
        return Runtime->nameResolver();
    }

    const NameResolver& SemaSession::nameResolver() const noexcept
    {
        return Runtime->nameResolver();
    }

    ModuleGraph& SemaSession::moduleGraph() noexcept
    {
        return Runtime->moduleGraph();
    }

    const ModuleGraph& SemaSession::moduleGraph() const noexcept
    {
        return Runtime->moduleGraph();
    }

    ExtendRegistry& SemaSession::extendRegistry() noexcept
    {
        return Runtime->extendRegistry();
    }

    const ExtendRegistry& SemaSession::extendRegistry() const noexcept
    {
        return Runtime->extendRegistry();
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
        Runtime->registerModuleInGraph(Id, PackageName);
        auto Provider = Runtime->createSourceModule(*this, Id, std::move(PackageName), std::move(CanonicalPath), std::move(PhysicalFileKey), IsDirectoryMod, Source, AstRoot);
        SourceModules.emplace(Id, Provider.get());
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
        if (DependencyProvider->moduleId().valid() && DependencyProvider->moduleId() != Id)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePhysicalFileAlias>(core::SourceRange{}, CanonicalPath, "metadata ModuleId mismatch").build());
        }
        DeclHeadersByModule.emplace_back();
        PathToModule.emplace(CanonicalPath, Id);
        Runtime->registerModuleInGraph(Id, std::string(DependencyProvider->packageName()));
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
        const auto Found = SourceModules.find(Id);
        return Found != SourceModules.end() ? Found->second : nullptr;
    }

    std::optional<ModuleId> SemaSession::findModuleByPath(std::string_view CanonicalPath) const noexcept
    {
        const auto Found = PathToModule.find(CanonicalPath);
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

    void SemaSession::storeDecodedHeaderAttrs(hir::DefId Def, const DeclAttrSummary* Summary)
    {
        const std::size_t Version = Runtime->currentWriteVersion();
        if (Version != 0U)
        {
            ensurePendingSlot(PendingWrites, Version).DecodedHeaderAttrs[Def] = Summary;
            return;
        }
        if (SemDeclHeader* Header = getMutableDeclHeader(Def))
        {
            Header->DecodedAttrs = Summary;
        }
    }

    const DeclAttrSummary* SemaSession::findDecodedHeaderAttrs(hir::DefId Def) const noexcept
    {
        const std::size_t ActiveVer = Runtime->currentWriteVersion();
        if (ActiveVer != 0U)
        {
            if (const auto PendingIt = PendingWrites.find(ActiveVer); PendingIt != PendingWrites.end())
            {
                if (const auto It = PendingIt->second->DecodedHeaderAttrs.find(Def); It != PendingIt->second->DecodedHeaderAttrs.end())
                {
                    return It->second;
                }
            }
        }
        const std::size_t Version = Runtime->visibleVersion(QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Def, nullptr));
        if (Version != 0U && Version != ActiveVer)
        {
            if (const auto PendingIt = PendingWrites.find(Version); PendingIt != PendingWrites.end())
            {
                if (const auto It = PendingIt->second->DecodedHeaderAttrs.find(Def); It != PendingIt->second->DecodedHeaderAttrs.end())
                {
                    return It->second;
                }
            }
        }
        const SemDeclHeader* Header = findLoadedDeclHeader(Def);
        return Header != nullptr ? Header->DecodedAttrs : nullptr;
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
        const InstantiatedDeclKey Key{Def, Instance};
        const InstantiatedDeclAttrs Entry{Arena.copySlice(AppliedAttrs), DecodedAttrs};
        writeVersionedValue(*Runtime, PendingWrites, InstantiatedAttrs, &QueryCacheWrites::InstantiatedAttrs, Key, Entry);
    }

    const InstantiatedDeclAttrs* SemaSession::findInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        const InstantiatedDeclKey Key{Def, Instance};
        const auto ProbeVersion = [&](std::size_t Ver) noexcept -> const InstantiatedDeclAttrs*
        {
            if (Ver == 0U)
            {
                return nullptr;
            }
            if (const auto PendingIt = PendingWrites.find(Ver); PendingIt != PendingWrites.end())
            {
                if (const auto It = PendingIt->second->InstantiatedAttrs.find(Key); It != PendingIt->second->InstantiatedAttrs.end())
                {
                    return &It->second;
                }
            }
            return nullptr;
        };
        if (const auto* ActiveHit = ProbeVersion(Runtime->currentWriteVersion()))
        {
            return ActiveHit;
        }
        if (const auto* VisibleHit = ProbeVersion(Runtime->visibleVersion(QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Def, Instance))))
        {
            return VisibleHit;
        }
        const auto Found = InstantiatedAttrs.find(Key);
        return Found != InstantiatedAttrs.end() ? &Found->second : nullptr;
    }

    std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> SemaSession::getInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromMetadataOrDefault(*this, Def.ModuleIndex, findInstantiatedAttrs(Def, Instance), static_cast<const InstantiatedDeclAttrs*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadInstantiatedAttrs(Def, Instance);
                                         });
    }

    void SemaSession::storeFunctionDetail(hir::DefId Def, SemFunctionDetail Detail, const hir::MonomorphKey* Instance)
    {
        writeVersionedOwned(*Runtime, PendingWrites, FunctionDetails, &QueryCacheWrites::FunctionDetails, InstantiatedDeclKey{Def, Instance}, std::move(Detail));
    }

    void SemaSession::storeVarDetail(hir::DefId Def, SemVarDetail Detail, const hir::MonomorphKey* Instance)
    {
        writeVersionedOwned(*Runtime, PendingWrites, VarDetails, &QueryCacheWrites::VarDetails, InstantiatedDeclKey{Def, Instance}, std::move(Detail));
    }

    void SemaSession::storeTypeAliasDetail(hir::DefId Def, SemTypeAliasDetail Detail, const hir::MonomorphKey* Instance)
    {
        writeVersionedOwned(*Runtime, PendingWrites, TypeAliasDetails, &QueryCacheWrites::TypeAliasDetails, InstantiatedDeclKey{Def, Instance}, std::move(Detail));
    }

    void SemaSession::storeEnumVariantDetail(hir::DefId Def, SemEnumVariantDetail Detail, const hir::MonomorphKey* Instance)
    {
        writeVersionedOwned(*Runtime, PendingWrites, EnumVariantDetails, &QueryCacheWrites::EnumVariantDetails, InstantiatedDeclKey{Def, Instance}, std::move(Detail));
    }

    const SemFunctionDetail* SemaSession::readFunctionSignature(hir::DefId Def, core::SourceId UseSource, core::SourceRange UseSpan, const hir::MonomorphKey* Instance) const
    {
        const SemFunctionDetail* Found = findFunctionDetail(Def, Instance);
        const auto Key = QueryKey::makeDecl(QueryKind::DeclSignature, Def, Instance);
        if (!Runtime->isActiveOnStack(Key))
        {
            Runtime->recordDependency(Key, UseSource, UseSpan, Found != nullptr);
        }
        return Found;
    }

    const SemFunctionDetail* SemaSession::findFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::DeclSignature, Def, Instance);
        return readVersionedOwnedPtr<const SemFunctionDetail*>(*Runtime, PendingWrites, FunctionDetails, &QueryCacheWrites::FunctionDetails, QKey, InstantiatedDeclKey{Def, Instance});
    }

    const SemVarDetail* SemaSession::findVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        const QueryKey Primary = QueryKey::makeDecl(QueryKind::GlobalDeclType, Def, Instance);
        const QueryKey Secondary = QueryKey::makeDecl(QueryKind::GlobalInitValue, Def, Instance);
        const QueryKey Tertiary = QueryKey::makeDecl(QueryKind::ComptimeConstEval, Def, Instance);
        return readVersionedOwnedPtr<const SemVarDetail*>(*Runtime, PendingWrites, VarDetails, &QueryCacheWrites::VarDetails, Primary, InstantiatedDeclKey{Def, Instance}, &Secondary, &Tertiary);
    }

    const SemTypeAliasDetail* SemaSession::findTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::TypeAliasExpand, Def, Instance);
        return readVersionedOwnedPtr<const SemTypeAliasDetail*>(*Runtime, PendingWrites, TypeAliasDetails, &QueryCacheWrites::TypeAliasDetails, QKey, InstantiatedDeclKey{Def, Instance});
    }

    const SemEnumVariantDetail* SemaSession::findEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::EnumDiscriminant, Def, Instance);
        return readVersionedOwnedPtr<const SemEnumVariantDetail*>(*Runtime, PendingWrites, EnumVariantDetails, &QueryCacheWrites::EnumVariantDetails, QKey, InstantiatedDeclKey{Def, Instance});
    }

    std::expected<const SemFunctionDetail*, ModuleLoadError> SemaSession::getFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromMetadataOrDefault(*this, Def.ModuleIndex, findFunctionDetail(Def, Instance), static_cast<const SemFunctionDetail*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadFunctionDetail(Def, Instance);
                                         });
    }

    std::expected<const SemVarDetail*, ModuleLoadError> SemaSession::getVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromMetadataOrDefault(*this, Def.ModuleIndex, findVarDetail(Def, Instance), static_cast<const SemVarDetail*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadVarDetail(Def, Instance);
                                         });
    }

    std::expected<const SemTypeAliasDetail*, ModuleLoadError> SemaSession::getTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromMetadataOrDefault(*this, Def.ModuleIndex, findTypeAliasDetail(Def, Instance), static_cast<const SemTypeAliasDetail*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadTypeAliasDetail(Def, Instance);
                                         });
    }

    std::expected<const SemEnumVariantDetail*, ModuleLoadError> SemaSession::getEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromMetadataOrDefault(*this, Def.ModuleIndex, findEnumVariantDetail(Def, Instance), static_cast<const SemEnumVariantDetail*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadEnumVariantDetail(Def, Instance);
                                         });
    }

    const hir::MonomorphKey* SemaSession::internMonomorphKey(const hir::MonomorphKey& RawKey)
    {
        return Types.internMonomorphKey(RawKey);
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
        return Id.valid() && Id.Index < StageViews.size() ? &StageViews[Id.Index] : nullptr;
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

    const TemplateSkeleton* SemaSession::findTemplateSkeleton(hir::DefId TemplateDef) const noexcept
    {
        const auto Found = TemplateSkeletons.find(TemplateDef);
        return Found != TemplateSkeletons.end() ? Found->second.get() : nullptr;
    }

    std::expected<const TemplateSkeleton*, ModuleLoadError> SemaSession::getTemplateSkeleton(hir::DefId TemplateDef)
    {
        return loadFromMetadataOrDefault(*this, TemplateDef.ModuleIndex, findTemplateSkeleton(TemplateDef), static_cast<const TemplateSkeleton*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadTemplateSkeleton(TemplateDef);
                                         });
    }

    void SemaSession::storeExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance, ExpandedContainer Container)
    {
        writeVersionedOwned(*Runtime, PendingWrites, ExpandedContainers, &QueryCacheWrites::ExpandedContainers, InstantiatedDeclKey{TargetDef, Instance}, std::move(Container));
    }

    const ExpandedContainer* SemaSession::findExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const QueryKey Primary = QueryKey::makeDecl(QueryKind::ExpandDeclScope, TargetDef, Instance);
        const QueryKey Secondary = QueryKey::makeDecl(QueryKind::DeclShapeView, TargetDef, Instance);
        return readVersionedOwnedPtr<const ExpandedContainer*>(*Runtime, PendingWrites, ExpandedContainers, &QueryCacheWrites::ExpandedContainers, Primary, InstantiatedDeclKey{TargetDef, Instance}, &Secondary);
    }

    std::expected<const ExpandedContainer*, ModuleLoadError> SemaSession::getExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance)
    {
        return loadFromMetadataOrDefault(*this, TargetDef.ModuleIndex, findExpandedContainer(TargetDef, Instance), static_cast<const ExpandedContainer*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadDeclShape(TargetDef, Instance);
                                         });
    }

    void SemaSession::storeValidatedExtend(hir::DefId ExtendDef, ValidatedExtend Extend)
    {
        writeVersionedOwned(*Runtime, PendingWrites, ValidatedExtends, &QueryCacheWrites::ValidatedExtends, ExtendDef, std::move(Extend));
    }

    const ValidatedExtend* SemaSession::findValidatedExtend(hir::DefId ExtendDef) const noexcept
    {
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::ExtendValidate, ExtendDef);
        return readVersionedOwnedPtr<const ValidatedExtend*>(*Runtime, PendingWrites, ValidatedExtends, &QueryCacheWrites::ValidatedExtends, QKey, ExtendDef);
    }

    std::expected<const ValidatedExtend*, ModuleLoadError> SemaSession::getValidatedExtend(hir::DefId ExtendDef)
    {
        return loadFromMetadataOrDefault(*this, ExtendDef.ModuleIndex, findValidatedExtend(ExtendDef), static_cast<const ValidatedExtend*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadExtendDetail(ExtendDef);
                                         });
    }

    void SemaSession::storeNominalHierarchy(hir::TypeId Type, NominalHierarchyInfo Hierarchy)
    {
        writeVersionedOwned(*Runtime, PendingWrites, NominalHierarchies, &QueryCacheWrites::NominalHierarchies, Type, std::move(Hierarchy));
    }

    const NominalHierarchyInfo* SemaSession::findNominalHierarchy(hir::TypeId Type) const noexcept
    {
        const QueryKey QKey = QueryKey::makeType(QueryKind::ClassOrInterfaceHierarchy, Type);
        return readVersionedOwnedPtr<const NominalHierarchyInfo*>(*Runtime, PendingWrites, NominalHierarchies, &QueryCacheWrites::NominalHierarchies, QKey, Type);
    }

    const hir::TypeLayout* SemaSession::findComputedLayout(hir::TypeId Type) const noexcept
    {
        const std::size_t ActiveVer = Runtime->currentWriteVersion();
        if (ActiveVer != 0U)
        {
            if (const auto It = PendingWrites.find(ActiveVer); It != PendingWrites.end())
            {
                if (const auto Found = It->second->Layouts.find(Type); Found != It->second->Layouts.end())
                {
                    return Found->second;
                }
            }
        }
        const std::size_t Version = Runtime->visibleVersion(QueryKey::makeType(QueryKind::TypeLayoutCompute, Type));
        if (Version != 0U && Version != ActiveVer)
        {
            if (const auto It = PendingWrites.find(Version); It != PendingWrites.end())
            {
                if (const auto Found = It->second->Layouts.find(Type); Found != It->second->Layouts.end())
                {
                    return Found->second;
                }
            }
        }
        return Layouts.findLayout(Type);
    }

    void SemaSession::storeComputedLayout(const hir::TypeLayout& Layout)
    {
        INK_CHECK(Layout.Type.valid());
        hir::TypeLayout Copy = Layout;
        Copy.Fields = Arena.copySlice(Layout.Fields);
        const std::size_t Version = Runtime->currentWriteVersion();
        if (Version == 0U)
        {
            Layouts.storeLayout(Copy.Type, Copy);
            return;
        }
        // Arena-allocated immutable copy ensures pointers returned by findComputedLayout never dangle on candidate rollback.
        const auto* Stable = Arena.create<hir::TypeLayout>(Copy);
        ensurePendingSlot(PendingWrites, Version).Layouts[Copy.Type] = Stable;
    }

    std::optional<FfiSafetyResult> SemaSession::findFfiSafetyResult(hir::TypeId Type) const noexcept
    {
        return readVersionedValue<std::optional<FfiSafetyResult>>(*Runtime, PendingWrites, FfiSafetyCache, &QueryCacheWrites::FfiSafety, QueryKey::makeType(QueryKind::FfiSafetyCheck, Type), Type, std::nullopt);
    }

    void SemaSession::storeFfiSafetyResult(hir::TypeId Type, const FfiSafetyResult& Result)
    {
        writeVersionedValue(*Runtime, PendingWrites, FfiSafetyCache, &QueryCacheWrites::FfiSafety, Type, Result);
        if (Runtime->currentWriteVersion() == 0U)
        {
            Types.setFfiSafeFlag(Type, Result.Safe);
        }
    }

    std::optional<bool> SemaSession::findFfiSafety(hir::TypeId Type) const noexcept
    {
        const auto Result = findFfiSafetyResult(Type);
        return Result ? std::optional<bool>(Result->Safe) : std::nullopt;
    }

    void SemaSession::storeFfiSafety(hir::TypeId Type, bool IsSafe)
    {
        storeFfiSafetyResult(Type, FfiSafetyResult{IsSafe, IsSafe ? FfiUnsafeReason::None : FfiUnsafeReason::NotCAbiCompatible, Type, hir::AbiKind::Ink});
    }

    const AttributeDef* SemaSession::findAttributeDef(hir::DefId AttrDef) const noexcept
    {
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::AttributeDefRegister, AttrDef);
        return readVersionedOwnedPtr<const AttributeDef*>(*Runtime, PendingWrites, RegisteredAttributes, &QueryCacheWrites::RegisteredAttributes, QKey, AttrDef);
    }

    std::expected<const AttributeDef*, ModuleLoadError> SemaSession::getAttributeDef(hir::DefId AttrDef)
    {
        return loadFromMetadataOrDefault(*this, AttrDef.ModuleIndex, findAttributeDef(AttrDef), static_cast<const AttributeDef*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadAttributeDef(AttrDef);
                                         });
    }

    bool SemaSession::registerCustomAttribute(const AttributeDef& Def)
    {
        const hir::DefId Key = Def.AttrDefId;
        if (findAttributeDef(Key) != nullptr)
        {
            return false;
        }
        writeVersionedOwned(*Runtime, PendingWrites, RegisteredAttributes, &QueryCacheWrites::RegisteredAttributes, Key, Def);
        return true;
    }

    void SemaSession::registerDecoratorDef(hir::DefId DecDef, DecoratorDef Def)
    {
        writeVersionedOwned(*Runtime, PendingWrites, RegisteredDecorators, &QueryCacheWrites::RegisteredDecorators, DecDef, std::move(Def));
    }

    const DecoratorDef* SemaSession::findDecoratorDef(hir::DefId DecDef) const noexcept
    {
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::DecoratorDefRegister, DecDef);
        return readVersionedOwnedPtr<const DecoratorDef*>(*Runtime, PendingWrites, RegisteredDecorators, &QueryCacheWrites::RegisteredDecorators, QKey, DecDef);
    }

    std::expected<const DecoratorDef*, ModuleLoadError> SemaSession::getDecoratorDef(hir::DefId DecDef)
    {
        return loadFromMetadataOrDefault(*this, DecDef.ModuleIndex, findDecoratorDef(DecDef), static_cast<const DecoratorDef*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadDecoratorDef(DecDef);
                                         });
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
            QueryCacheWrites& Slot = *Found->second;
            for (const auto& [Key, Body] : Slot.LoweredBodies)
            {
                LoweredBodies[Key] = Body;
            }
            for (const auto& [Key, Val] : Slot.ComptimeConstVals)
            {
                ComptimeConstVals[Key] = Val;
            }
            for (const auto& [Key, Val] : Slot.MaterializedGlobalInits)
            {
                MaterializedGlobalInits[Key] = Val;
            }
            for (const auto& [Type, LayoutPtr] : Slot.Layouts)
            {
                if (LayoutPtr != nullptr)
                {
                    Layouts.storeLayout(Type, *LayoutPtr);
                }
            }
            for (const auto& [Type, Result] : Slot.FfiSafety)
            {
                FfiSafetyCache[Type] = Result;
                Types.setFfiSafeFlag(Type, Result.Safe);
            }
            for (const auto& [Def, Summary] : Slot.DecodedHeaderAttrs)
            {
                if (SemDeclHeader* Header = getMutableDeclHeader(Def))
                {
                    Header->DecodedAttrs = Summary;
                }
            }
            for (const auto& [Key, Entry] : Slot.InstantiatedAttrs)
            {
                InstantiatedAttrs[Key] = Entry;
            }
            for (auto& [Key, Detail] : Slot.FunctionDetails)
            {
                FunctionDetails[Key] = std::move(Detail);
            }
            for (auto& [Key, Detail] : Slot.VarDetails)
            {
                VarDetails[Key] = std::move(Detail);
            }
            for (auto& [Key, Detail] : Slot.TypeAliasDetails)
            {
                TypeAliasDetails[Key] = std::move(Detail);
            }
            for (auto& [Key, Detail] : Slot.EnumVariantDetails)
            {
                EnumVariantDetails[Key] = std::move(Detail);
            }
            for (auto& [Key, Container] : Slot.ExpandedContainers)
            {
                ExpandedContainers[Key] = std::move(Container);
            }
            for (auto& [Key, Extend] : Slot.ValidatedExtends)
            {
                ValidatedExtends[Key] = std::move(Extend);
            }
            for (auto& [Key, Hierarchy] : Slot.NominalHierarchies)
            {
                NominalHierarchies[Key] = std::move(Hierarchy);
            }
            for (auto& [Key, Info] : Slot.ReflectTypeInfos)
            {
                ReflectTypeInfoCache[Key] = std::move(Info);
            }
            for (const auto& [Key, TargetVal] : Slot.CtorDelegationTargets)
            {
                CtorDelegationTargets[Key] = TargetVal;
            }
            for (auto& [Key, Attr] : Slot.RegisteredAttributes)
            {
                RegisteredAttributes[Key] = std::move(Attr);
            }
            for (auto& [Key, Dec] : Slot.RegisteredDecorators)
            {
                RegisteredDecorators[Key] = std::move(Dec);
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
        writeVersionedValue(*Runtime, PendingWrites, LoweredBodies, &QueryCacheWrites::LoweredBodies, Key, Body);
    }

    const hir::HirFuncBody* SemaSession::findLoweredBody(const BodyLookupKey& Key) const noexcept
    {
        QueryKey QKey;
        QKey.Kind = QueryKind::LowerFuncBody;
        QKey.Body = Key;
        return readVersionedValue<const hir::HirFuncBody*>(*Runtime, PendingWrites, LoweredBodies, &QueryCacheWrites::LoweredBodies, QKey, Key, nullptr);
    }

    std::expected<const hir::HirFuncBody*, ModuleLoadError> SemaSession::getLoweredBody(const BodyLookupKey& Key)
    {
        return loadFromMetadataOrDefault(*this, Key.OwnerDef.ModuleIndex, findLoweredBody(Key), static_cast<const hir::HirFuncBody*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadEvaluatableBody(Key);
                                         });
    }

    void SemaSession::registerComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance, hir::ConstValId Value)
    {
        writeVersionedValue(*Runtime, PendingWrites, ComptimeConstVals, &QueryCacheWrites::ComptimeConstVals, InstantiatedDeclKey{ConstDef, Instance}, Value);
    }

    std::optional<hir::ConstValId> SemaSession::findComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const InstantiatedDeclKey Key{ConstDef, Instance};
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::ComptimeConstEval, ConstDef, Instance);
        return readVersionedValue<std::optional<hir::ConstValId>>(*Runtime, PendingWrites, ComptimeConstVals, &QueryCacheWrites::ComptimeConstVals, QKey, Key, std::nullopt);
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SemaSession::getComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance)
    {
        return loadFromMetadataOrDefault(*this, ConstDef.ModuleIndex, findComptimeConstVal(ConstDef, Instance), std::optional<hir::ConstValId>{}, [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadComptimeConstVal(ConstDef, Instance);
                                         });
    }

    void SemaSession::registerMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance, hir::ConstValId Value)
    {
        writeVersionedValue(*Runtime, PendingWrites, MaterializedGlobalInits, &QueryCacheWrites::MaterializedGlobalInits, InstantiatedDeclKey{GlobalDef, Instance}, Value);
    }

    std::optional<hir::ConstValId> SemaSession::findMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const InstantiatedDeclKey Key{GlobalDef, Instance};
        const QueryKey QKey = QueryKey::makeDecl(QueryKind::GlobalInitValue, GlobalDef, Instance);
        return readVersionedValue<std::optional<hir::ConstValId>>(*Runtime, PendingWrites, MaterializedGlobalInits, &QueryCacheWrites::MaterializedGlobalInits, QKey, Key, std::nullopt);
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SemaSession::getMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance)
    {
        return loadFromMetadataOrDefault(*this, GlobalDef.ModuleIndex, findMaterializedGlobalInit(GlobalDef, Instance), std::optional<hir::ConstValId>{}, [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadMaterializedGlobalInit(GlobalDef, Instance);
                                         });
    }

    void SemaSession::storeReflectTypeInfo(hir::TypeId Type, ComptimeValue Value)
    {
        writeVersionedOwned(*Runtime, PendingWrites, ReflectTypeInfoCache, &QueryCacheWrites::ReflectTypeInfos, Type, std::move(Value));
    }

    const ComptimeValue* SemaSession::findReflectTypeInfo(hir::TypeId Type) const noexcept
    {
        const QueryKey QKey = QueryKey::makeType(QueryKind::ReflectTypeInfo, Type);
        return readVersionedOwnedPtr<const ComptimeValue*>(*Runtime, PendingWrites, ReflectTypeInfoCache, &QueryCacheWrites::ReflectTypeInfos, QKey, Type);
    }

    void SemaSession::storeCtorDelegationTarget(const InstantiatedDeclKey& CtorKey, std::optional<InstantiatedDeclKey> TargetKey)
    {
        writeVersionedValue(*Runtime, PendingWrites, CtorDelegationTargets, &QueryCacheWrites::CtorDelegationTargets, CtorKey, TargetKey);
    }

    const std::optional<InstantiatedDeclKey>* SemaSession::findCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) const noexcept
    {
        const auto ProbeVersion = [&](std::size_t Ver) noexcept -> const std::optional<InstantiatedDeclKey>*
        {
            if (Ver == 0U)
            {
                return nullptr;
            }
            if (const auto PendingIt = PendingWrites.find(Ver); PendingIt != PendingWrites.end())
            {
                if (const auto It = PendingIt->second->CtorDelegationTargets.find(CtorKey); It != PendingIt->second->CtorDelegationTargets.end())
                {
                    return &It->second;
                }
            }
            return nullptr;
        };
        if (const auto* ActiveHit = ProbeVersion(Runtime->currentWriteVersion()))
        {
            return ActiveHit;
        }
        if (const auto* VisibleHit = ProbeVersion(Runtime->visibleVersion(QueryKey::makeDecl(QueryKind::CtorDelegationTarget, CtorKey.Def, CtorKey.Instance))))
        {
            return VisibleHit;
        }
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
        return Types.allInternedMonomorphKeys();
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

    void SemaSession::storeCachedTypeKey(hir::TypeId Type, std::vector<std::uint8_t> KeyBytes, std::uint64_t Hash64)
    {
        INK_CHECK(Type.valid() && Type.Index < Types.typeCount());
        CachedTypeKeys[Type] = CachedTypeKey{std::move(KeyBytes), Hash64};
    }

    const CachedTypeKey* SemaSession::findCachedTypeKey(hir::TypeId Type) const noexcept
    {
        if (!Type.valid())
        {
            return nullptr;
        }
        const auto Found = CachedTypeKeys.find(Type);
        return Found != CachedTypeKeys.end() ? &Found->second : nullptr;
    }

    void SemaSession::invalidateCachedTypeKey(hir::TypeId Type)
    {
        if (!Type.valid())
        {
            return;
        }
        for (const hir::TypeId Dependent : Types.collectDependentTypes(Type))
        {
            CachedTypeKeys.erase(Dependent);
        }
    }

    void SemaSession::invalidateLayout(hir::TypeId Type) noexcept
    {
        Layouts.invalidateLayout(Type);
    }

    void SemaSession::invalidateFfiSafety(hir::TypeId Type) noexcept
    {
        FfiSafetyCache.erase(Type);
        if (Type.valid() && Type.Index < Types.typeCount())
        {
            Types.setFfiSafeFlag(Type, false);
        }
    }

    void SemaSession::invalidateHierarchy(hir::TypeId Type)
    {
        NominalHierarchies.erase(Type);
        Layouts.invalidateTypeAndDependents(Type);
        invalidateCachedTypeKey(Type);
    }

    void SemaSession::invalidateDeclDetails(const InstantiatedDeclKey& Key) noexcept
    {
        FunctionDetails.erase(Key);
        VarDetails.erase(Key);
        TypeAliasDetails.erase(Key);
        EnumVariantDetails.erase(Key);
    }

    void SemaSession::invalidateGlobalDeclType(const InstantiatedDeclKey& Key) noexcept
    {
        if (const auto Found = VarDetails.find(Key); Found != VarDetails.end() && Found->second != nullptr)
        {
            Found->second->Type = hir::TypeId{};
        }
    }

    void SemaSession::invalidateDecodedAttrs(const InstantiatedDeclKey& Key) noexcept
    {
        if (Key.Instance == nullptr)
        {
            if (SemDeclHeader* Header = getMutableDeclHeader(Key.Def))
            {
                Header->DecodedAttrs = nullptr;
            }
        }
        InstantiatedAttrs.erase(Key);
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
        ReflectTypeInfoCache.erase(Type);
    }

    void SemaSession::invalidateCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) noexcept
    {
        CtorDelegationTargets.erase(CtorKey);
    }
} // namespace ink::sema
