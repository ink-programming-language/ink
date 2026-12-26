#include "ink/sema/session/sema_session.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/core_define.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/query_key.h"

#include <functional>
#include <initializer_list>
#include <utility>

namespace ink::sema
{
    namespace
    {
        template <typename LoadedType, typename LoadFn>
        std::expected<LoadedType, ModuleLoadError> loadFromExternalOrDefault(SemaSession& Session, std::uint32_t OwnerModuleIndex, LoadedType Loaded, LoadedType EmptyValue, LoadFn&& Load)
        {
            if (Loaded)
            {
                return Loaded;
            }
            const ModuleId Owner{OwnerModuleIndex};
            if (ModuleInterface* Mod = Session.getModule(Owner); Mod != nullptr && Session.getSourceModule(Owner) == nullptr)
            {
                return Load(*Mod);
            }
            return EmptyValue;
        }
    } // namespace

    struct VersionedCacheStore final
    {
            class IVersionedTable
            {
                public:
                    virtual ~IVersionedTable() = default;
                    virtual void finishVersion(std::size_t Version, bool Publish) = 0;
            };

            template <typename KeyType, typename ValueType, typename HashType = std::hash<KeyType>>
            class VersionedStagedSink final : public IVersionedTable
            {
                public:
                    using CommitCallback = std::function<void(const KeyType&, ValueType&&)>;

                    VersionedStagedSink(std::vector<IVersionedTable*>& Registry, CommitCallback OnCommit)
                        : OnCommit(std::move(OnCommit))
                    {
                        Registry.push_back(this);
                    }

                    void write(const SemaSession& Session, const KeyType& Key, ValueType Value)
                    {
                        const std::size_t Version = Session.runtimeCurrentWriteVersion();
                        if (Version != 0U)
                        {
                            Staged[Version][Key] = std::move(Value);
                            return;
                        }
                        OnCommit(Key, std::move(Value));
                    }

                    const ValueType* findStaged(const SemaSession& Session, const KeyType& Key, std::initializer_list<QueryKey> VisibilityKeys) const noexcept
                    {
                        if (Staged.empty())
                        {
                            return nullptr;
                        }
                        auto Probe = [&](std::size_t Ver) noexcept -> const ValueType*
                        {
                            if (Ver == 0U)
                            {
                                return nullptr;
                            }
                            if (const auto PendingIt = Staged.find(Ver); PendingIt != Staged.end())
                            {
                                if (const auto It = PendingIt->second.find(Key); It != PendingIt->second.end())
                                {
                                    return &It->second;
                                }
                            }
                            return nullptr;
                        };
                        const std::size_t ActiveVer = Session.runtimeCurrentWriteVersion();
                        if (const ValueType* ActiveHit = Probe(ActiveVer))
                        {
                            return ActiveHit;
                        }
                        for (const QueryKey& QKey : VisibilityKeys)
                        {
                            const std::size_t Ver = Session.runtimeVisibleVersion(QKey);
                            if (Ver != ActiveVer)
                            {
                                if (const ValueType* Hit = Probe(Ver))
                                {
                                    return Hit;
                                }
                            }
                        }
                        return nullptr;
                    }

                    void finishVersion(std::size_t Version, bool Publish) override
                    {
                        if (Staged.empty())
                        {
                            return;
                        }
                        const auto Found = Staged.find(Version);
                        if (Found == Staged.end())
                        {
                            return;
                        }
                        if (Publish)
                        {
                            for (auto& [Key, Val] : Found->second)
                            {
                                OnCommit(Key, std::move(Val));
                            }
                        }
                        Staged.erase(Found);
                    }

                private:
                    CommitCallback OnCommit;
                    std::unordered_map<std::size_t, std::unordered_map<KeyType, ValueType, HashType>> Staged;
            };

            template <typename KeyType, typename ValueType, typename HashType = std::hash<KeyType>>
            class VersionedMap final : public IVersionedTable
            {
                public:
                    using MapType = std::unordered_map<KeyType, ValueType, HashType>;
                    using CommitHook = std::function<void(const KeyType&, const ValueType&)>;

                    explicit VersionedMap(std::vector<IVersionedTable*>& Registry, CommitHook OnCommit = {})
                        : OnCommit(std::move(OnCommit))
                    {
                        Registry.push_back(this);
                    }

                    void write(const SemaSession& Session, const KeyType& Key, ValueType Value)
                    {
                        const std::size_t Version = Session.runtimeCurrentWriteVersion();
                        if (Version != 0U)
                        {
                            Staged[Version][Key] = std::move(Value);
                            return;
                        }
                        auto& Slot = Committed[Key];
                        Slot = std::move(Value);
                        if (OnCommit)
                        {
                            OnCommit(Key, Slot);
                        }
                    }

                    const ValueType* find(const SemaSession& Session, const KeyType& Key, std::initializer_list<QueryKey> VisibilityKeys) const noexcept
                    {
                        if (!Staged.empty())
                        {
                            auto Probe = [&](std::size_t Ver) noexcept -> const ValueType*
                            {
                                if (Ver == 0U)
                                {
                                    return nullptr;
                                }
                                if (const auto PendingIt = Staged.find(Ver); PendingIt != Staged.end())
                                {
                                    if (const auto It = PendingIt->second.find(Key); It != PendingIt->second.end())
                                    {
                                        return &It->second;
                                    }
                                }
                                return nullptr;
                            };
                            const std::size_t ActiveVer = Session.runtimeCurrentWriteVersion();
                            if (const ValueType* ActiveHit = Probe(ActiveVer))
                            {
                                return ActiveHit;
                            }
                            for (const QueryKey& QKey : VisibilityKeys)
                            {
                                const std::size_t Ver = Session.runtimeVisibleVersion(QKey);
                                if (Ver != ActiveVer)
                                {
                                    if (const ValueType* Hit = Probe(Ver))
                                    {
                                        return Hit;
                                    }
                                }
                            }
                        }
                        const auto Found = Committed.find(Key);
                        return Found != Committed.end() ? &Found->second : nullptr;
                    }

                    void finishVersion(std::size_t Version, bool Publish) override
                    {
                        if (Staged.empty())
                        {
                            return;
                        }
                        const auto Found = Staged.find(Version);
                        if (Found == Staged.end())
                        {
                            return;
                        }
                        if (Publish)
                        {
                            for (auto& [Key, Val] : Found->second)
                            {
                                auto& Slot = Committed[Key];
                                Slot = std::move(Val);
                                if (OnCommit)
                                {
                                    OnCommit(Key, Slot);
                                }
                            }
                        }
                        Staged.erase(Found);
                    }

                    void erase(const KeyType& Key) noexcept
                    {
                        Committed.erase(Key);
                    }

                    MapType& committed() noexcept
                    {
                        return Committed;
                    }

                    const MapType& committed() const noexcept
                    {
                        return Committed;
                    }

                private:
                    MapType Committed;
                    std::unordered_map<std::size_t, MapType> Staged;
                    CommitHook OnCommit;
            };

            template <typename ObjType, typename MapType, typename KeyType>
            static const ObjType* findOwnedPtr(const SemaSession& Session, const MapType& Table, const KeyType& Key, std::initializer_list<QueryKey> VisibilityKeys) noexcept
            {
                const auto* Entry = Table.find(Session, Key, VisibilityKeys);
                return Entry != nullptr ? Entry->get() : nullptr;
            }

            explicit VersionedCacheStore(SemaSession& Owner)
                : LoweredBodies(Tables),
                  ComptimeConstVals(Tables),
                  MaterializedGlobalInits(Tables),
                  FfiSafety(Tables, [&Owner](const hir::TypeId& Type, const FfiSafetyResult& Result)
                            {
                                Owner.typeTable().setFfiSafeFlag(Type, Result.Safe);
                            }),
                  Layouts(Tables, [&Owner](const hir::TypeId& Type, const hir::TypeLayout*&& LayoutPtr)
                          {
                              if (LayoutPtr != nullptr)
                              {
                                  Owner.layoutTable().storeLayout(Type, *LayoutPtr);
                              }
                          }),
                  DecodedHeaderAttrs(Tables, [&Owner](const hir::DefId& Def, const DeclAttrSummary*&& Summary)
                                     {
                                         if (SemDeclHeader* Header = Owner.getMutableDeclHeader(Def))
                                         {
                                             Header->DecodedAttrs = Summary;
                                         }
                                     }),
                  InstantiatedAttrs(Tables),
                  FunctionDetails(Tables),
                  VarDetails(Tables),
                  TypeAliasDetails(Tables),
                  EnumVariantDetails(Tables),
                  ExpandedContainers(Tables),
                  ValidatedExtends(Tables),
                  NominalHierarchies(Tables),
                  ReflectTypeInfos(Tables),
                  CtorDelegationTargets(Tables),
                  RegisteredAttributes(Tables),
                  RegisteredDecorators(Tables)
            {
            }

            std::vector<IVersionedTable*> Tables;
            VersionedMap<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash> LoweredBodies;
            VersionedMap<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> ComptimeConstVals;
            VersionedMap<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash> MaterializedGlobalInits;
            VersionedMap<hir::TypeId, FfiSafetyResult> FfiSafety;
            VersionedStagedSink<hir::TypeId, const hir::TypeLayout*> Layouts;
            VersionedStagedSink<hir::DefId, const DeclAttrSummary*, hir::DefIdHash> DecodedHeaderAttrs;
            VersionedMap<InstantiatedDeclKey, InstantiatedDeclAttrs, InstantiatedDeclKeyHash> InstantiatedAttrs;
            VersionedMap<InstantiatedDeclKey, std::unique_ptr<SemFunctionDetail>, InstantiatedDeclKeyHash> FunctionDetails;
            VersionedMap<InstantiatedDeclKey, std::unique_ptr<SemVarDetail>, InstantiatedDeclKeyHash> VarDetails;
            VersionedMap<InstantiatedDeclKey, std::unique_ptr<SemTypeAliasDetail>, InstantiatedDeclKeyHash> TypeAliasDetails;
            VersionedMap<InstantiatedDeclKey, std::unique_ptr<SemEnumVariantDetail>, InstantiatedDeclKeyHash> EnumVariantDetails;
            VersionedMap<InstantiatedDeclKey, std::unique_ptr<ExpandedContainer>, InstantiatedDeclKeyHash> ExpandedContainers;
            VersionedMap<hir::DefId, std::unique_ptr<ValidatedExtend>, hir::DefIdHash> ValidatedExtends;
            VersionedMap<hir::TypeId, std::unique_ptr<NominalHierarchyInfo>> NominalHierarchies;
            VersionedMap<hir::TypeId, std::unique_ptr<ComptimeValue>> ReflectTypeInfos;
            VersionedMap<InstantiatedDeclKey, std::optional<InstantiatedDeclKey>, InstantiatedDeclKeyHash> CtorDelegationTargets;
            VersionedMap<hir::DefId, std::unique_ptr<AttributeDef>, hir::DefIdHash> RegisteredAttributes;
            VersionedMap<hir::DefId, std::unique_ptr<DecoratorDef>, hir::DefIdHash> RegisteredDecorators;
    };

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
          Caches(std::make_unique<VersionedCacheStore>(*this)),
          Runtime(createRuntime())
    {
        // Reserve origin 0 as the sentinel default origin.
        HirOrigins.push_back(HirSourceOrigin{});
    }

    SemaSession::~SemaSession()
    {
        resetRuntimeQueries();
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

    std::size_t SemaSession::hirOriginCount() const noexcept
    {
        return HirOrigins.size();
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
        runtimeRegisterModuleInGraph(Id, PackageName);
        auto Provider = runtimeCreateSourceModule(Id, std::move(PackageName), std::move(CanonicalPath), std::move(PhysicalFileKey), IsDirectoryMod, Source, AstRoot);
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
        runtimeRegisterModuleInGraph(Id, std::string(DependencyProvider->packageName()));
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
        Caches->DecodedHeaderAttrs.write(*this, Def, Summary);
    }

    const DeclAttrSummary* SemaSession::findDecodedHeaderAttrs(hir::DefId Def) const noexcept
    {
        if (const auto* Staged = Caches->DecodedHeaderAttrs.findStaged(*this, Def, {QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Def, nullptr)}))
        {
            return *Staged;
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
        Caches->InstantiatedAttrs.write(*this, Key, Entry);
    }

    const InstantiatedDeclAttrs* SemaSession::findInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        return Caches->InstantiatedAttrs.find(*this, InstantiatedDeclKey{Def, Instance}, {QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Def, Instance)});
    }

    std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> SemaSession::getInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findInstantiatedAttrs(Def, Instance), static_cast<const InstantiatedDeclAttrs*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadInstantiatedAttrs(Def, Instance);
                                         });
    }

    void SemaSession::storeFunctionDetail(hir::DefId Def, SemFunctionDetail Detail, const hir::MonomorphKey* Instance)
    {
        Caches->FunctionDetails.write(*this, InstantiatedDeclKey{Def, Instance}, std::make_unique<SemFunctionDetail>(std::move(Detail)));
    }

    void SemaSession::storeVarDetail(hir::DefId Def, SemVarDetail Detail, const hir::MonomorphKey* Instance)
    {
        Caches->VarDetails.write(*this, InstantiatedDeclKey{Def, Instance}, std::make_unique<SemVarDetail>(std::move(Detail)));
    }

    void SemaSession::storeTypeAliasDetail(hir::DefId Def, SemTypeAliasDetail Detail, const hir::MonomorphKey* Instance)
    {
        Caches->TypeAliasDetails.write(*this, InstantiatedDeclKey{Def, Instance}, std::make_unique<SemTypeAliasDetail>(std::move(Detail)));
    }

    void SemaSession::storeEnumVariantDetail(hir::DefId Def, SemEnumVariantDetail Detail, const hir::MonomorphKey* Instance)
    {
        Caches->EnumVariantDetails.write(*this, InstantiatedDeclKey{Def, Instance}, std::make_unique<SemEnumVariantDetail>(std::move(Detail)));
    }

    const SemFunctionDetail* SemaSession::readFunctionSignature(hir::DefId Def, core::SourceId UseSource, core::SourceRange UseSpan, const hir::MonomorphKey* Instance) const
    {
        const SemFunctionDetail* Found = findFunctionDetail(Def, Instance);
        const auto Key = QueryKey::makeDecl(QueryKind::DeclSignature, Def, Instance);
        if (!runtimeIsActiveOnStack(Key))
        {
            runtimeRecordDependency(Key, UseSource, UseSpan, Found != nullptr);
        }
        return Found;
    }

    const SemFunctionDetail* SemaSession::findFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<SemFunctionDetail>(*this, Caches->FunctionDetails, InstantiatedDeclKey{Def, Instance}, {QueryKey::makeDecl(QueryKind::DeclSignature, Def, Instance)});
    }

    const SemVarDetail* SemaSession::findVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<SemVarDetail>(*this, Caches->VarDetails, InstantiatedDeclKey{Def, Instance}, {QueryKey::makeDecl(QueryKind::GlobalDeclType, Def, Instance), QueryKey::makeDecl(QueryKind::GlobalInitValue, Def, Instance), QueryKey::makeDecl(QueryKind::ComptimeConstEval, Def, Instance)});
    }

    const SemTypeAliasDetail* SemaSession::findTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<SemTypeAliasDetail>(*this, Caches->TypeAliasDetails, InstantiatedDeclKey{Def, Instance}, {QueryKey::makeDecl(QueryKind::TypeAliasExpand, Def, Instance)});
    }

    const SemEnumVariantDetail* SemaSession::findEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<SemEnumVariantDetail>(*this, Caches->EnumVariantDetails, InstantiatedDeclKey{Def, Instance}, {QueryKey::makeDecl(QueryKind::EnumDiscriminant, Def, Instance)});
    }

    std::expected<const SemFunctionDetail*, ModuleLoadError> SemaSession::getFunctionDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findFunctionDetail(Def, Instance), static_cast<const SemFunctionDetail*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadFunctionDetail(Def, Instance);
                                         });
    }

    std::expected<const SemVarDetail*, ModuleLoadError> SemaSession::getVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findVarDetail(Def, Instance), static_cast<const SemVarDetail*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadVarDetail(Def, Instance);
                                         });
    }

    std::expected<const SemTypeAliasDetail*, ModuleLoadError> SemaSession::getTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findTypeAliasDetail(Def, Instance), static_cast<const SemTypeAliasDetail*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadTypeAliasDetail(Def, Instance);
                                         });
    }

    std::expected<const SemEnumVariantDetail*, ModuleLoadError> SemaSession::getEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findEnumVariantDetail(Def, Instance), static_cast<const SemEnumVariantDetail*>(nullptr), [&](ModuleInterface& Mod)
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
        return loadFromExternalOrDefault(*this, TemplateDef.ModuleIndex, findTemplateSkeleton(TemplateDef), static_cast<const TemplateSkeleton*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadTemplateSkeleton(TemplateDef);
                                         });
    }

    void SemaSession::storeExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance, ExpandedContainer Container)
    {
        Caches->ExpandedContainers.write(*this, InstantiatedDeclKey{TargetDef, Instance}, std::make_unique<ExpandedContainer>(std::move(Container)));
    }

    const ExpandedContainer* SemaSession::findExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<ExpandedContainer>(*this, Caches->ExpandedContainers, InstantiatedDeclKey{TargetDef, Instance}, {QueryKey::makeDecl(QueryKind::ExpandDeclScope, TargetDef, Instance), QueryKey::makeDecl(QueryKind::DeclShapeView, TargetDef, Instance)});
    }

    std::expected<const ExpandedContainer*, ModuleLoadError> SemaSession::getExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, TargetDef.ModuleIndex, findExpandedContainer(TargetDef, Instance), static_cast<const ExpandedContainer*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadDeclShape(TargetDef, Instance);
                                         });
    }

    void SemaSession::storeValidatedExtend(hir::DefId ExtendDef, ValidatedExtend Extend)
    {
        Caches->ValidatedExtends.write(*this, ExtendDef, std::make_unique<ValidatedExtend>(std::move(Extend)));
    }

    const ValidatedExtend* SemaSession::findValidatedExtend(hir::DefId ExtendDef) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<ValidatedExtend>(*this, Caches->ValidatedExtends, ExtendDef, {QueryKey::makeDecl(QueryKind::ExtendValidate, ExtendDef)});
    }

    std::expected<const ValidatedExtend*, ModuleLoadError> SemaSession::getValidatedExtend(hir::DefId ExtendDef)
    {
        return loadFromExternalOrDefault(*this, ExtendDef.ModuleIndex, findValidatedExtend(ExtendDef), static_cast<const ValidatedExtend*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadExtendDetail(ExtendDef);
                                         });
    }

    void SemaSession::storeNominalHierarchy(hir::TypeId Type, NominalHierarchyInfo Hierarchy)
    {
        Caches->NominalHierarchies.write(*this, Type, std::make_unique<NominalHierarchyInfo>(std::move(Hierarchy)));
    }

    const NominalHierarchyInfo* SemaSession::findNominalHierarchy(hir::TypeId Type) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<NominalHierarchyInfo>(*this, Caches->NominalHierarchies, Type, {QueryKey::makeType(QueryKind::ClassOrInterfaceHierarchy, Type)});
    }

    const hir::TypeLayout* SemaSession::findComputedLayout(hir::TypeId Type) const noexcept
    {
        if (const auto* Staged = Caches->Layouts.findStaged(*this, Type, {QueryKey::makeType(QueryKind::TypeLayoutCompute, Type)}))
        {
            return *Staged;
        }
        return Layouts.findLayout(Type);
    }

    void SemaSession::storeComputedLayout(const hir::TypeLayout& Layout)
    {
        INK_CHECK(Layout.Type.valid());
        if (runtimeCurrentWriteVersion() == 0U)
        {
            Layouts.storeLayout(Layout.Type, Layout);
            return;
        }
        hir::TypeLayout Copy = Layout;
        Copy.Fields = Arena.copySlice(Layout.Fields);
        // Arena-allocated immutable copy ensures pointers returned by findComputedLayout never dangle on candidate rollback.
        const auto* Stable = Arena.create<hir::TypeLayout>(Copy);
        Caches->Layouts.write(*this, Copy.Type, Stable);
    }

    std::optional<FfiSafetyResult> SemaSession::findFfiSafetyResult(hir::TypeId Type) const noexcept
    {
        const FfiSafetyResult* Found = Caches->FfiSafety.find(*this, Type, {QueryKey::makeType(QueryKind::FfiSafetyCheck, Type)});
        return Found != nullptr ? std::optional<FfiSafetyResult>(*Found) : std::nullopt;
    }

    void SemaSession::storeFfiSafetyResult(hir::TypeId Type, const FfiSafetyResult& Result)
    {
        Caches->FfiSafety.write(*this, Type, Result);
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
        return VersionedCacheStore::findOwnedPtr<AttributeDef>(*this, Caches->RegisteredAttributes, AttrDef, {QueryKey::makeDecl(QueryKind::AttributeDefRegister, AttrDef)});
    }

    std::expected<const AttributeDef*, ModuleLoadError> SemaSession::getAttributeDef(hir::DefId AttrDef)
    {
        return loadFromExternalOrDefault(*this, AttrDef.ModuleIndex, findAttributeDef(AttrDef), static_cast<const AttributeDef*>(nullptr), [&](ModuleInterface& Mod)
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
        Caches->RegisteredAttributes.write(*this, Key, std::make_unique<AttributeDef>(Def));
        return true;
    }

    void SemaSession::registerDecoratorDef(hir::DefId DecDef, DecoratorDef Def)
    {
        Caches->RegisteredDecorators.write(*this, DecDef, std::make_unique<DecoratorDef>(std::move(Def)));
    }

    const DecoratorDef* SemaSession::findDecoratorDef(hir::DefId DecDef) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<DecoratorDef>(*this, Caches->RegisteredDecorators, DecDef, {QueryKey::makeDecl(QueryKind::DecoratorDefRegister, DecDef)});
    }

    std::expected<const DecoratorDef*, ModuleLoadError> SemaSession::getDecoratorDef(hir::DefId DecDef)
    {
        return loadFromExternalOrDefault(*this, DecDef.ModuleIndex, findDecoratorDef(DecDef), static_cast<const DecoratorDef*>(nullptr), [&](ModuleInterface& Mod)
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
        for (VersionedCacheStore::IVersionedTable* Table : Caches->Tables)
        {
            Table->finishVersion(Version, Publish);
        }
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
        Caches->LoweredBodies.write(*this, Key, Body);
    }

    const hir::HirFuncBody* SemaSession::findLoweredBody(const BodyLookupKey& Key) const noexcept
    {
        QueryKey QKey;
        QKey.Kind = QueryKind::LowerFuncBody;
        QKey.Body = Key;
        const auto* Found = Caches->LoweredBodies.find(*this, Key, {QKey});
        return Found != nullptr ? *Found : nullptr;
    }

    std::expected<const hir::HirFuncBody*, ModuleLoadError> SemaSession::getLoweredBody(const BodyLookupKey& Key)
    {
        return loadFromExternalOrDefault(*this, Key.OwnerDef.ModuleIndex, findLoweredBody(Key), static_cast<const hir::HirFuncBody*>(nullptr), [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadEvaluatableBody(Key);
                                         });
    }

    void SemaSession::recordCheckedDefaultArg(hir::DefId FuncDef, std::size_t ParamIndex, const hir::HirExpr* Expr, bool Failed)
    {
        DefaultArgRecord& Record = CheckedDefaultArgs[FuncDef];
        if (ParamIndex >= Record.Exprs.size())
        {
            Record.Exprs.resize(ParamIndex + 1U, nullptr);
            Record.Checked.resize(ParamIndex + 1U, false);
            Record.Failed.resize(ParamIndex + 1U, false);
        }
        Record.Exprs[ParamIndex] = Expr;
        Record.Checked[ParamIndex] = true;
        Record.Failed[ParamIndex] = Failed;
    }

    std::optional<bool> SemaSession::checkedDefaultArgFailed(hir::DefId FuncDef, std::size_t ParamIndex) const noexcept
    {
        const auto It = CheckedDefaultArgs.find(FuncDef);
        if (It == CheckedDefaultArgs.end() || ParamIndex >= It->second.Checked.size() || !It->second.Checked[ParamIndex])
        {
            return std::nullopt;
        }
        return It->second.Failed[ParamIndex];
    }

    std::span<const hir::HirExpr* const> SemaSession::checkedDefaultArgs(hir::DefId FuncDef) const noexcept
    {
        const auto It = CheckedDefaultArgs.find(FuncDef);
        if (It == CheckedDefaultArgs.end())
        {
            return {};
        }
        return It->second.Exprs;
    }

    void SemaSession::registerComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance, hir::ConstValId Value)
    {
        Caches->ComptimeConstVals.write(*this, InstantiatedDeclKey{ConstDef, Instance}, Value);
    }

    std::optional<hir::ConstValId> SemaSession::findComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const auto* Found = Caches->ComptimeConstVals.find(*this, InstantiatedDeclKey{ConstDef, Instance}, {QueryKey::makeDecl(QueryKind::ComptimeConstEval, ConstDef, Instance)});
        return Found != nullptr ? std::optional<hir::ConstValId>(*Found) : std::nullopt;
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SemaSession::getComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, ConstDef.ModuleIndex, findComptimeConstVal(ConstDef, Instance), std::optional<hir::ConstValId>{}, [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadComptimeConstVal(ConstDef, Instance);
                                         });
    }

    void SemaSession::registerMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance, hir::ConstValId Value)
    {
        Caches->MaterializedGlobalInits.write(*this, InstantiatedDeclKey{GlobalDef, Instance}, Value);
    }

    std::optional<hir::ConstValId> SemaSession::findMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const auto* Found = Caches->MaterializedGlobalInits.find(*this, InstantiatedDeclKey{GlobalDef, Instance}, {QueryKey::makeDecl(QueryKind::GlobalInitValue, GlobalDef, Instance)});
        return Found != nullptr ? std::optional<hir::ConstValId>(*Found) : std::nullopt;
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SemaSession::getMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, GlobalDef.ModuleIndex, findMaterializedGlobalInit(GlobalDef, Instance), std::optional<hir::ConstValId>{}, [&](ModuleInterface& Mod)
                                         {
                                             return Mod.loadMaterializedGlobalInit(GlobalDef, Instance);
                                         });
    }

    void SemaSession::storeReflectTypeInfo(hir::TypeId Type, ComptimeValue Value)
    {
        Caches->ReflectTypeInfos.write(*this, Type, std::make_unique<ComptimeValue>(std::move(Value)));
    }

    const ComptimeValue* SemaSession::findReflectTypeInfo(hir::TypeId Type) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<ComptimeValue>(*this, Caches->ReflectTypeInfos, Type, {QueryKey::makeType(QueryKind::ReflectTypeInfo, Type)});
    }

    void SemaSession::storeCtorDelegationTarget(const InstantiatedDeclKey& CtorKey, std::optional<InstantiatedDeclKey> TargetKey)
    {
        Caches->CtorDelegationTargets.write(*this, CtorKey, TargetKey);
    }

    const std::optional<InstantiatedDeclKey>* SemaSession::findCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) const noexcept
    {
        return Caches->CtorDelegationTargets.find(*this, CtorKey, {QueryKey::makeDecl(QueryKind::CtorDelegationTarget, CtorKey.Def, CtorKey.Instance)});
    }

    const std::deque<SemDeclHeader>& SemaSession::declHeadersInModule(ModuleId Module) const noexcept
    {
        INK_CHECK(Module.valid() && Module.Index < DeclHeadersByModule.size());
        return DeclHeadersByModule[Module.Index];
    }

    const std::unordered_map<InstantiatedDeclKey, InstantiatedDeclAttrs, InstantiatedDeclKeyHash>& SemaSession::allInstantiatedAttrs() const noexcept
    {
        return Caches->InstantiatedAttrs.committed();
    }

    const std::unordered_map<hir::MonomorphKey, const hir::MonomorphKey*, hir::MonomorphKeyHash>& SemaSession::allInternedMonomorphKeys() const noexcept
    {
        return Types.allInternedMonomorphKeys();
    }

    const std::unordered_map<BodyLookupKey, const hir::HirFuncBody*, BodyLookupKeyHash>& SemaSession::allLoweredBodies() const noexcept
    {
        return Caches->LoweredBodies.committed();
    }

    const std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash>& SemaSession::allComptimeConstVals() const noexcept
    {
        return Caches->ComptimeConstVals.committed();
    }

    const std::unordered_map<InstantiatedDeclKey, hir::ConstValId, InstantiatedDeclKeyHash>& SemaSession::allMaterializedGlobalInits() const noexcept
    {
        return Caches->MaterializedGlobalInits.committed();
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
        Caches->FfiSafety.erase(Type);
        if (Type.valid() && Type.Index < Types.typeCount())
        {
            Types.setFfiSafeFlag(Type, false);
        }
    }

    void SemaSession::invalidateHierarchy(hir::TypeId Type)
    {
        Caches->NominalHierarchies.erase(Type);
        Layouts.invalidateTypeAndDependents(Type);
        invalidateCachedTypeKey(Type);
    }

    void SemaSession::invalidateDeclDetails(const InstantiatedDeclKey& Key) noexcept
    {
        Caches->FunctionDetails.erase(Key);
        Caches->VarDetails.erase(Key);
        Caches->TypeAliasDetails.erase(Key);
        Caches->EnumVariantDetails.erase(Key);
    }

    void SemaSession::invalidateGlobalDeclType(const InstantiatedDeclKey& Key) noexcept
    {
        auto& CommittedVars = Caches->VarDetails.committed();
        if (const auto Found = CommittedVars.find(Key); Found != CommittedVars.end() && Found->second != nullptr)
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
        Caches->InstantiatedAttrs.erase(Key);
    }

    void SemaSession::invalidateInstantiatedAttrs(const InstantiatedDeclKey& Key) noexcept
    {
        Caches->InstantiatedAttrs.erase(Key);
    }

    void SemaSession::invalidateValidatedExtend(hir::DefId ExtendDef) noexcept
    {
        Caches->ValidatedExtends.erase(ExtendDef);
    }

    void SemaSession::invalidateAttributeOrDecoratorDef(hir::DefId Def) noexcept
    {
        Caches->RegisteredAttributes.erase(Def);
        Caches->RegisteredDecorators.erase(Def);
    }

    void SemaSession::invalidateExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) noexcept
    {
        Caches->ExpandedContainers.erase(InstantiatedDeclKey{TargetDef, Instance});
    }

    void SemaSession::invalidateLoweredBody(const BodyLookupKey& Key) noexcept
    {
        Caches->LoweredBodies.erase(Key);
    }

    void SemaSession::invalidateComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) noexcept
    {
        Caches->ComptimeConstVals.erase(InstantiatedDeclKey{ConstDef, Instance});
    }

    void SemaSession::invalidateMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) noexcept
    {
        Caches->MaterializedGlobalInits.erase(InstantiatedDeclKey{GlobalDef, Instance});
    }

    void SemaSession::invalidateReflectTypeInfo(hir::TypeId Type) noexcept
    {
        Caches->ReflectTypeInfos.erase(Type);
    }

    void SemaSession::invalidateCtorDelegationTarget(const InstantiatedDeclKey& CtorKey) noexcept
    {
        Caches->CtorDelegationTargets.erase(CtorKey);
    }
} // namespace ink::sema
