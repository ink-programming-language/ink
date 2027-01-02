#include "ink/sema/session/sema_session.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/constant_reader.h"
#include "ink/sema/session/query_key.h"

#include <functional>
#include <initializer_list>
#include <unordered_set>
#include <utility>

namespace ink::sema
{
    namespace
    {
        template <typename LoadedType, typename LoadFn, typename... ArgumentTypes>
        std::expected<LoadedType, ModuleLoadError> loadFromExternalOrDefault(SemaSession& Session, std::uint32_t OwnerModuleIndex, LoadedType Loaded, LoadFn Load, ArgumentTypes&&... Args)
        {
            INK_RETURN_IF(Loaded, Loaded);
            const ModuleId Owner{OwnerModuleIndex};
            if (ModuleInterface* Mod = Session.getModule(Owner); Mod != nullptr && Session.getSourceModule(Owner) == nullptr)
            {
                return std::invoke(Load, *Mod, std::forward<ArgumentTypes>(Args)...);
            }
            return LoadedType{};
        }
    } // namespace

    std::vector<hir::TypeId> SemaSession::nominalFlagInputs(hir::TypeId Type) const
    {
        using hir::SemTypeKind;
        using hir::TypeId;
        std::vector<TypeId> Inputs;
        std::vector<TypeId> Work{Type};
        std::unordered_set<TypeId> Seen;
        while (!Work.empty())
        {
            const auto Id = Work.back();
            Work.pop_back();
            if (!typeTable().contains(Id) || !Seen.insert(Id).second)
            {
                continue;
            }
            const auto& T = typeTable().get(Id);
            if (T.Kind == SemTypeKind::Nominal || T.Kind == SemTypeKind::NominalInstance)
            {
                Inputs.push_back(Id);
                if (const auto* Info = layoutTable().findNominalInfo(Id))
                {
                    for (const auto& Field : Info->Fields)
                    {
                        Work.push_back(Field.FieldType);
                    }
                }
            }
            if (T.ElementType.valid())
            {
                Work.push_back(T.ElementType);
            }
            Work.insert(Work.end(), T.TupleElements.begin(), T.TupleElements.end());
            for (const auto& Capture : T.ClosureCaptures)
            {
                Work.push_back(Capture.FieldType);
            }
            if (T.FuncSig)
            {
                if (T.FuncSig->ReceiverType.valid())
                {
                    Work.push_back(T.FuncSig->ReceiverType);
                }
                if (T.FuncSig->ReturnType.valid())
                {
                    Work.push_back(T.FuncSig->ReturnType);
                }
                for (const auto& Param : T.FuncSig->Params)
                {
                    Work.push_back(Param.Type);
                }
            }
        }
        return Inputs;
    }

    std::optional<std::uint64_t> readConstantIndex(const SemaSession& Session, hir::ConstValId Id) noexcept
    {
        INK_RETURN_IF(!Id.valid() || Id.Index >= Session.constValPool().size(), std::nullopt);
        const auto& Value = Session.constValPool().get(Id);
        INK_RETURN_IF(Value.Kind != ComptimeValueKind::UnsignedInt && Value.Kind != ComptimeValueKind::SignedInt, std::nullopt);
        return Value.intValue().tryGetUInt64();
    }

    std::optional<bool> readConstantBool(const SemaSession& Session, hir::ConstValId Id) noexcept
    {
        INK_RETURN_IF(!Id.valid() || Id.Index >= Session.constValPool().size(), std::nullopt);
        const auto& Value = Session.constValPool().get(Id);
        INK_RETURN_IF(Value.Kind != ComptimeValueKind::Bool, std::nullopt);
        return Value.boolValue();
    }

    struct VersionedCacheStore final
    {
            class IVersionedTable
            {
                public:
                    virtual ~IVersionedTable() = default;
                    virtual void finishVersion(std::size_t Version, bool Publish) = 0;
            };

            template <typename KeyType, typename ValueType, typename HashType>
            class VersionedTable : public IVersionedTable
            {
                public:
                    // The registry keeps this address until the session's query engine has shut down.
                    VersionedTable(const VersionedTable&) = delete;
                    VersionedTable& operator=(const VersionedTable&) = delete;

                    void write(const SemaSession& Session, const KeyType& Key, ValueType Value)
                    {
                        const std::size_t Version = Session.runtimeCurrentWriteVersion();
                        if (Version == 0U)
                        {
                            commit(Key, std::move(Value));
                            return;
                        }
                        Staged[Version][Key] = std::move(Value);
                    }

                    void discardStaged(const KeyType& Key)
                    {
                        for (auto& [Version, Writes] : Staged)
                        {
                            Writes.erase(Key);
                        }
                    }

                    void finishVersion(std::size_t Version, bool Publish) final
                    {
                        INK_RETURN_IF(Staged.empty());
                        const auto Found = Staged.find(Version);
                        INK_RETURN_IF(Found == Staged.end());
                        if (Publish)
                        {
                            for (auto& [Key, Value] : Found->second)
                            {
                                commit(Key, std::move(Value));
                            }
                        }
                        Staged.erase(Found);
                    }

                protected:
                    using MapType = std::unordered_map<KeyType, ValueType, HashType>;

                    explicit VersionedTable(std::vector<IVersionedTable*>& Registry)
                    {
                        Registry.push_back(this);
                    }

                    const ValueType* findStaged(const SemaSession& Session, const KeyType& Key, std::initializer_list<QueryKey> VisibilityKeys) const noexcept
                    {
                        INK_RETURN_IF(Staged.empty(), nullptr);
                        // A query reads its own writes before consulting other producers in the caller's order.
                        const std::size_t ActiveVersion = Session.runtimeCurrentWriteVersion();
                        if (const ValueType* Value = probe(ActiveVersion, Key))
                        {
                            return Value;
                        }
                        for (const QueryKey& Producer : VisibilityKeys)
                        {
                            const std::size_t Version = Session.runtimeVisibleVersion(Producer);
                            if (Version == ActiveVersion)
                            {
                                continue;
                            }
                            if (const ValueType* Value = probe(Version, Key))
                            {
                                return Value;
                            }
                        }
                        return nullptr;
                    }

                private:
                    virtual void commit(const KeyType& Key, ValueType&& Value) = 0;

                    const ValueType* probe(std::size_t Version, const KeyType& Key) const noexcept
                    {
                        INK_RETURN_IF(Version == 0U, nullptr);
                        const auto Pending = Staged.find(Version);
                        INK_RETURN_IF(Pending == Staged.end(), nullptr);
                        const auto Found = Pending->second.find(Key);
                        return Found != Pending->second.end() ? &Found->second : nullptr;
                    }

                    std::unordered_map<std::size_t, MapType> Staged;
            };

            template <typename KeyType, typename ValueType, typename HashType = std::hash<KeyType>>
            class VersionedStagedSink final : public VersionedTable<KeyType, ValueType, HashType>
            {
                    using Base = VersionedTable<KeyType, ValueType, HashType>;

                public:
                    using Base::findStaged;
                    using CommitCallback = std::function<void(const KeyType&, ValueType&&)>;

                    VersionedStagedSink(std::vector<IVersionedTable*>& Registry, CommitCallback OnCommit)
                        : Base(Registry),
                          OnCommit(std::move(OnCommit))
                    {
                    }

                private:
                    void commit(const KeyType& Key, ValueType&& Value) override
                    {
                        OnCommit(Key, std::move(Value));
                    }

                    CommitCallback OnCommit;
            };

            template <typename KeyType, typename ValueType, typename HashType = std::hash<KeyType>>
            class VersionedMap final : public VersionedTable<KeyType, ValueType, HashType>
            {
                    using Base = VersionedTable<KeyType, ValueType, HashType>;
                    using MapType = typename Base::MapType;

                public:
                    using CommitHook = std::function<void(const KeyType&, const ValueType&)>;

                    explicit VersionedMap(std::vector<IVersionedTable*>& Registry, CommitHook OnCommit = {})
                        : Base(Registry),
                          OnCommit(std::move(OnCommit))
                    {
                    }

                    const ValueType* find(const SemaSession& Session, const KeyType& Key, std::initializer_list<QueryKey> VisibilityKeys) const noexcept
                    {
                        if (const ValueType* Value = this->findStaged(Session, Key, VisibilityKeys))
                        {
                            return Value;
                        }
                        const auto Found = Committed.find(Key);
                        return Found != Committed.end() ? &Found->second : nullptr;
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
                    void commit(const KeyType& Key, ValueType&& Value) override
                    {
                        auto& Slot = Committed[Key];
                        Slot = std::move(Value);
                        if (OnCommit)
                        {
                            OnCommit(Key, Slot);
                        }
                    }

                    MapType Committed;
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
                  MaterializeTypes(Tables),
                  ProtocolCapabilities(Tables),
                  FfiSafety(Tables, [&Owner](const hir::TypeId& Type, const FfiSafetyResult& Result)
                            {
                                Owner.typeTable().setFfiSafeFlag(Type, Result.Safe);
                            }),
                  Layouts(Tables, [&Owner](const hir::TypeId& Type, const hir::TypeLayout*&& LayoutPtr)
                          {
                              if (LayoutPtr != nullptr)
                              {
                                  INK_CHECK(LayoutPtr->Type == Type);
                                  Owner.commitComputedLayout(*LayoutPtr);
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
            VersionedMap<QueryKey, MaterializeTypeResult, QueryKeyHash> MaterializeTypes;
            using ProtocolQueryCache = VersionedMap<QueryKey, bool, QueryKeyHash>;
            ProtocolQueryCache ProtocolCapabilities;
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

    std::uint64_t SemaSession::allActiveLintBitsMask() const noexcept
    {
        return Context.lintRegistry().allActiveBitsMask();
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

    std::uint32_t SemaSession::allocateClosureExpandedOrder(ModuleId Module)
    {
        auto& Next = NextClosureOrderByModule[Module.Index];
        return ++Next;
    }

    void SemaSession::recordClosureBody(ModuleId Module, const hir::HirFuncBody* Body)
    {
        INK_RETURN_IF(Body == nullptr);
        auto& List = ClosureBodiesByModule[Module.Index];
        if (!std::ranges::contains(List, Body))
        {
            List.push_back(Body);
        }
    }

    std::span<const hir::HirFuncBody* const> SemaSession::closureBodiesInModule(ModuleId Module) const noexcept
    {
        const auto It = ClosureBodiesByModule.find(Module.Index);
        return It != ClosureBodiesByModule.end() ? std::span<const hir::HirFuncBody* const>(It->second) : std::span<const hir::HirFuncBody* const>{};
    }

    std::size_t SemaSession::hirOriginCount() const noexcept
    {
        return HirOrigins.size();
    }

    std::expected<ModuleId, core::Diagnostic> SemaSession::registerSourceModule(std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot)
    {
        INK_RETURN_UNEXPECTED_IF(!PhysicalFileKey.empty() && PhysicalKeyToModule.contains(PhysicalFileKey), core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModulePhysicalFileAlias>(core::SourceRange{}, CanonicalPath, PhysicalFileKey).source(Source).build());
        if (const auto ExistingIt = PathToModule.find(CanonicalPath); ExistingIt != PathToModule.end())
        {
            const ModuleInterface* Existing = getModule(ExistingIt->second);
            if (Existing != nullptr && Existing->isDirectoryModule() != IsDirectoryMod)
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaModuleLeafDirConflict>(core::SourceRange{}, CanonicalPath).source(Source).build());
            }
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
        INK_RETURN_UNEXPECTED_IF(PathToModule.contains(CanonicalPath), core::makeDiagnostic<core::DiagnosticKind::SemaModulePhysicalFileAlias>(core::SourceRange{}, CanonicalPath, CanonicalPath));
        const ModuleId Id{static_cast<std::uint32_t>(Modules.size())};
        INK_RETURN_UNEXPECTED_IF(DependencyProvider->moduleId().valid() && DependencyProvider->moduleId() != Id, core::makeDiagnostic<core::DiagnosticKind::SemaModulePhysicalFileAlias>(core::SourceRange{}, CanonicalPath, "metadata ModuleId mismatch"));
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

    std::size_t SemaSession::moduleCount() const noexcept
    {
        return Modules.size();
    }

    SourceModuleProvider* SemaSession::getSourceModule(ModuleId Id) const noexcept
    {
        const auto Found = SourceModules.find(Id);
        return Found != SourceModules.end() ? Found->second : nullptr;
    }

    std::optional<ModuleId> SemaSession::findModuleByPath(std::string_view CanonicalPath) const noexcept
    {
        const auto Found = PathToModule.find(CanonicalPath);
        INK_RETURN_IF(Found == PathToModule.end(), std::nullopt);
        return Found->second;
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

    std::size_t SemaSession::declHeaderCount(ModuleId OwnerModule) const noexcept
    {
        INK_RETURN_IF(!OwnerModule.valid() || OwnerModule.Index >= DeclHeadersByModule.size(), 0U);
        return DeclHeadersByModule[OwnerModule.Index].size();
    }

    void SemaSession::rollbackDeclHeaders(ModuleId OwnerModule, std::size_t PreviousCount)
    {
        INK_RETURN_IF(!OwnerModule.valid() || OwnerModule.Index >= DeclHeadersByModule.size());
        auto& Bucket = DeclHeadersByModule[OwnerModule.Index];
        while (Bucket.size() > PreviousCount)
        {
            const hir::DefId RemovedDef = Bucket.back().Def;
            const InstantiatedDeclKey Key{RemovedDef, nullptr};
            // Rollback can reuse a DefId before the enclosing query commits.
            // Discard the old iteration's bindings, including staged snapshots.
            Caches->VarDetails.discardStaged(Key);
            Caches->ComptimeConstVals.discardStaged(Key);
            Caches->EnumVariantDetails.discardStaged(Key);
            Caches->EnumVariantDetails.erase(Key);
            invalidateDeclDetails(Key);
            invalidateGlobalDeclType(Key);
            invalidateDecodedAttrs(Key);
            invalidateInstantiatedAttrs(Key);
            invalidateValidatedExtend(RemovedDef);
            invalidateAttributeOrDecoratorDef(RemovedDef);
            invalidateExpandedContainer(RemovedDef, nullptr);
            invalidateLoweredBody(BodyLookupKey{RemovedDef});
            invalidateComptimeConstVal(RemovedDef, nullptr);
            invalidateGlobalInit(RemovedDef, nullptr);
            Bucket.pop_back();
        }
    }

    const SemDeclHeader* SemaSession::findLoadedDeclHeader(hir::DefId Id) const noexcept
    {
        INK_RETURN_IF(!Id.valid() || Id.ModuleIndex >= DeclHeadersByModule.size(), nullptr);
        const auto& Bucket = DeclHeadersByModule[Id.ModuleIndex];
        return Id.LocalDefIndex < Bucket.size() && Bucket[Id.LocalDefIndex].Def.valid() ? &Bucket[Id.LocalDefIndex] : nullptr;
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
        INK_RETURN_IF(!Id.valid() || Id.ModuleIndex >= DeclHeadersByModule.size(), nullptr);
        auto& Bucket = DeclHeadersByModule[Id.ModuleIndex];
        return Id.LocalDefIndex < Bucket.size() && Bucket[Id.LocalDefIndex].Def.valid() ? &Bucket[Id.LocalDefIndex] : nullptr;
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

    const DeclAttrSummary* SemaSession::readDecodedHeaderAttrs(hir::DefId Def, core::SourceId UseSource, core::SourceRange UseSpan) const
    {
        const auto* Summary = findDecodedHeaderAttrs(Def);
        const auto* Header = findLoadedDeclHeader(Def);
        // Attribute-free declarations have no decode query.
        const auto Key = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Def);
        if ((Summary != nullptr || (Header != nullptr && Header->requiresAttributeDecode())) && !runtimeIsActiveOnStack(Key))
        {
            runtimeRecordDependency(Key, UseSource, UseSpan, Summary != nullptr);
        }
        return Summary;
    }

    const DeclAttrSummary* SemaSession::readEffectiveDecodedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance, core::SourceId UseSource, core::SourceRange UseSpan) const
    {
        if (Instance != nullptr)
        {
            if (const auto* InstAttrs = findInstantiatedAttrs(Def, Instance); InstAttrs != nullptr && InstAttrs->DecodedAttrs != nullptr)
            {
                return InstAttrs->DecodedAttrs;
            }
        }
        return readDecodedHeaderAttrs(Def, UseSource, UseSpan);
    }

    bool SemaSession::typeHasReflectMetadata(hir::TypeId Type) const noexcept
    {
        INK_RETURN_IF(!Type.valid() || !typeTable().contains(Type), false);
        const hir::SemType& T = typeTable().get(Type);
        if (T.Kind != hir::SemTypeKind::Nominal && T.Kind != hir::SemTypeKind::NominalInstance)
        {
            return false;
        }
        if (!T.NominalDef.valid() || hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsComptimeOnly | hir::TypeFlags::IsOpaqueFfi))
        {
            return false;
        }
        const DeclAttrSummary* Attrs = effectiveDecodedAttrs(T.NominalDef, T.InstanceKey);
        return Attrs != nullptr && Attrs->IsReflect;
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

    const DeclAttrSummary* SemaSession::effectiveDecodedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        if (Instance != nullptr)
        {
            if (const auto* InstAttrs = findInstantiatedAttrs(Def, Instance); InstAttrs != nullptr && InstAttrs->DecodedAttrs != nullptr)
            {
                return InstAttrs->DecodedAttrs;
            }
        }
        return findDecodedHeaderAttrs(Def);
    }

    std::span<const AppliedAttribute> SemaSession::effectiveAppliedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) const noexcept
    {
        if (Instance != nullptr)
        {
            if (const auto* InstAttrs = findInstantiatedAttrs(Def, Instance); InstAttrs != nullptr && !InstAttrs->AppliedAttrs.empty())
            {
                return InstAttrs->AppliedAttrs;
            }
        }
        const SemDeclHeader* Header = findLoadedDeclHeader(Def);
        return Header != nullptr ? Header->AppliedAttrs : std::span<const AppliedAttribute>{};
    }

    bool SemaSession::isDerivedOrSameClass(hir::TypeId Candidate, hir::TypeId Base) const noexcept
    {
        return Layouts.isDerivedOrSameClass(Candidate, Base);
    }

    bool SemaSession::implementsInterface(hir::TypeId Type, hir::TypeId Iface) const noexcept
    {
        INK_RETURN_IF(!Type.valid() || !Iface.valid() || Type == Iface, false);
        if (const auto* Hier = findNominalHierarchy(Type))
        {
            return std::ranges::contains(Hier->AllInterfaces, Iface);
        }
        return Layouts.findInterfaceTable(Type, Iface) != nullptr;
    }

    hir::TypeId SemaSession::wellKnownNominalType(WellKnownItemKind Kind)
    {
        const auto Def = wellKnownItems().tryGet(Kind);
        INK_RETURN_IF(!Def, hir::TypeId{});
        return Types.findNominal(*Def).value_or(Types.internNominal(*Def, hir::TypeFlags::None));
    }

    hir::TypeId SemaSession::requireWellKnownNominalType(WellKnownItemKind Kind)
    {
        const hir::DefId Def = wellKnownItems().require(Kind);
        return Types.findNominal(Def).value_or(Types.internNominal(Def, hir::TypeFlags::None));
    }

    const hir::NominalTypeInfo* SemaSession::ensureSliceNominalInfo(hir::TypeId SliceType)
    {
        if (const auto* Existing = Layouts.findNominalInfo(SliceType))
        {
            return Existing;
        }
        INK_RETURN_IF(!Types.contains(SliceType), nullptr);
        const auto& Value = Types.get(SliceType);
        INK_RETURN_IF(Value.Kind != hir::SemTypeKind::Slice || !Value.NominalDef.valid(), nullptr);
        const auto SliceContRes = unwrapModuleLoad(getExpandedContainer(Value.NominalDef, nullptr));
        const auto* SliceCont = SliceContRes ? *SliceContRes : nullptr;
        INK_RETURN_IF(SliceCont == nullptr, nullptr);
        hir::NominalTypeInfo SliceInfo;
        SliceInfo.Type = SliceType;
        std::vector<hir::FieldMeta> SliceFields;
        const auto PtrTy = Types.internPointer(Value.ElementType, Value.IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut);
        const auto USizeTy = Types.builtinSizeInt(hir::Signedness::Unsigned);
        for (const hir::DefId MDef : SliceCont->OrderedDecls)
        {
            const auto* MHdr = findLoadedDeclHeader(MDef);
            if (MHdr != nullptr && MHdr->Kind == SemDeclKind::Field)
            {
                const std::string_view FName = core::NamePool::instance().text(MHdr->Name);
                const hir::TypeId FTy = FName == "data" ? PtrTy : USizeTy;
                SliceFields.push_back({MDef, SliceType, MHdr->Name, FTy, 0U, false, false, false});
            }
        }
        if (SliceFields.size() == 2U)
        {
            SliceInfo.Fields = SliceFields;
            storeNominalInfo(SliceType, SliceInfo);
            return Layouts.findNominalInfo(SliceType);
        }
        return nullptr;
    }

    void SemaSession::recordUnitTest(UnitTestEntry Entry)
    {
        UnitTests.push_back(std::move(Entry));
    }

    std::span<const UnitTestEntry> SemaSession::unitTests() const noexcept
    {
        return UnitTests;
    }

    std::size_t ExtensionLintSiteHash::operator()(const ExtensionLintSite& Site) const noexcept
    {
        const std::size_t Tag = Site.index();
        std::size_t Inner = 0U;
        if (const auto* Decl = std::get_if<InstantiatedDeclKey>(&Site))
        {
            Inner = InstantiatedDeclKeyHash{}(*Decl);
        }
        else if (const auto* Body = std::get_if<const hir::HirFuncBody*>(&Site))
        {
            Inner = std::hash<const hir::HirFuncBody*>{}(*Body);
        }
        else if (const auto* Stmt = std::get_if<const hir::HirStmt*>(&Site))
        {
            Inner = std::hash<const hir::HirStmt*>{}(*Stmt);
        }
        else if (const auto* Expr = std::get_if<const hir::HirExpr*>(&Site))
        {
            Inner = std::hash<const hir::HirExpr*>{}(*Expr);
        }
        return core::hashCombine(std::hash<std::size_t>{}(Tag), Inner);
    }

    void SemaSession::recordInstanceWrapState(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, InstanceWrapState State)
    {
        InstanceWrapStates[InstantiatedDeclKey{TargetDecl, InstanceKey}] = State;
    }

    const SemaSession::InstanceWrapState* SemaSession::findInstanceWrapState(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey) const noexcept
    {
        const auto It = InstanceWrapStates.find(InstantiatedDeclKey{TargetDecl, InstanceKey});
        return It != InstanceWrapStates.end() ? &It->second : nullptr;
    }

    void SemaSession::recordExtensionLintScope(ExtensionLintSite Site, std::span<const core::Name> Names, bool AllowAll)
    {
        auto& Rec = ExtensionLintScopes[Site];
        if (AllowAll)
        {
            Rec.AllowAll = true;
        }
        for (const core::Name Name : Names)
        {
            if (Name != core::NAME_None)
            {
                Rec.Names.insert(Name);
            }
        }
    }

    ExtensionAllowState SemaSession::findExtensionLintScope(ExtensionLintSite Site) const
    {
        ExtensionAllowState Out;
        const auto It = ExtensionLintScopes.find(Site);
        if (It == ExtensionLintScopes.end())
        {
            return Out;
        }
        Out.AllowAll = It->second.AllowAll;
        Out.Names.assign(It->second.Names.begin(), It->second.Names.end());
        return Out;
    }

    std::optional<bool> SemaSession::isExtensionSuppressed(ExtensionLintSite Site, std::string_view RuleName) const
    {
        const auto It = ExtensionLintScopes.find(Site);
        if (It == ExtensionLintScopes.end())
        {
            return std::nullopt;
        }
        if (It->second.AllowAll)
        {
            return true;
        }
        const core::Name Name = core::NamePool::instance().intern(RuleName);
        return It->second.Names.contains(Name);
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
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findInstantiatedAttrs(Def, Instance), &ModuleInterface::loadInstantiatedAttrs, Def, Instance);
    }

    void SemaSession::storeFunctionDetail(hir::DefId Def, SemFunctionDetail Detail, const hir::MonomorphKey* Instance)
    {
        auto& Signature = Detail.Signature.CanonicalSig;
        Signature.Params = Arena.copySlice(Signature.Params);
        Caches->FunctionDetails.write(*this, InstantiatedDeclKey{Def, Instance}, std::make_unique<SemFunctionDetail>(std::move(Detail)));
    }

    void SemaSession::registerVarSyntax(hir::DefId Def, SemVarDetail Syntax)
    {
        // Binding syntax belongs to the newly allocated header and is rolled
        // back with it. Child queries need to see it during expansion. A
        // versioned parent write here would overwrite the resolved child type.
        INK_CHECK(!Syntax.Type.valid());
        Caches->VarDetails.committed()[InstantiatedDeclKey{Def, nullptr}] = std::make_unique<SemVarDetail>(std::move(Syntax));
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

    const SemVarDetail* SemaSession::readGlobalDeclType(hir::DefId Def, core::SourceId UseSource, core::SourceRange UseSpan, const hir::MonomorphKey* Instance) const
    {
        const auto* Detail = findVarDetail(Def, Instance);
        const auto Key = QueryKey::makeDecl(QueryKind::GlobalDeclType, Def, Instance);
        if (!runtimeIsActiveOnStack(Key))
        {
            // Absence of an annotation is a complete input to type inference.
            runtimeRecordDependency(Key, UseSource, UseSpan, Detail != nullptr && (Detail->TypeSyntax == nullptr || Detail->Type.valid()));
        }
        return Detail;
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
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findFunctionDetail(Def, Instance), &ModuleInterface::loadFunctionDetail, Def, Instance);
    }

    std::expected<const SemVarDetail*, ModuleLoadError> SemaSession::getVarDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findVarDetail(Def, Instance), &ModuleInterface::loadVarDetail, Def, Instance);
    }

    std::expected<const SemTypeAliasDetail*, ModuleLoadError> SemaSession::getTypeAliasDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findTypeAliasDetail(Def, Instance), &ModuleInterface::loadTypeAliasDetail, Def, Instance);
    }

    std::expected<const SemEnumVariantDetail*, ModuleLoadError> SemaSession::getEnumVariantDetail(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, Def.ModuleIndex, findEnumVariantDetail(Def, Instance), &ModuleInterface::loadEnumVariantDetail, Def, Instance);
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
        INK_RETURN_IF(!Id.valid() || Id.Index >= CodeFragments.size() || Owner == frontend::ast::QuoteSubstitution::InvalidOwner || OwnerToFragment.contains(Owner), false);
        OwnerToFragment[Owner] = Id;
        return true;
    }

    bool SemaSession::finishCodeFragment(CodeFragmentId Id, CodeFragmentRecord Fragment)
    {
        INK_RETURN_IF(!Id.valid() || Id.Index >= CodeFragments.size() || CompletedFragments[Id.Index], false);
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
        INK_RETURN_IF(!SessionFragmentId.valid() || SessionFragmentId.Index >= CodeFragments.size() || !CompletedFragments[SessionFragmentId.Index], nullptr);
        return &CodeFragments[SessionFragmentId.Index];
    }

    void SemaSession::bindBorrowedQuoteContext(const frontend::ast::ASTContext& Owner, BorrowedQuoteLoader Load)
    {
        BorrowedQuoteContexts.emplace(&Owner, std::move(Load));
    }

    const CodeSubstitutionSlot* SemaSession::findCodeSubstitution(const frontend::ast::QuoteSubstitution& Substitution, bool IsDynamicIdent)
    {
        INK_RETURN_IF(!Substitution.isBound(), nullptr);
        CodeFragmentId Id;
        if (Substitution.OwnerContext && Substitution.OwnerContext != &SyntheticAst)
        {
            const auto Lookup = BorrowedQuoteContexts.find(Substitution.OwnerContext);
            if (Lookup == BorrowedQuoteContexts.end())
            {
                recordModuleLoadFailure({ModuleLoadErrorKind::InvalidRecordPayload, "unmounted quote substitution owner"});
                return nullptr;
            }
            const auto Loaded = unwrapModuleLoad(Lookup->second(Substitution, IsDynamicIdent));
            INK_RETURN_IF(!Loaded, nullptr);
            Id = *Loaded;
        }
        else
        {
            Id = findFragmentByOwner(Substitution.Owner);
        }
        const CodeFragmentRecord* Fragment = findCodeFragment(Id);
        INK_RETURN_IF(!Fragment || Substitution.Index >= Fragment->Substitutions.size(), nullptr);
        const auto& Slot = Fragment->Substitutions[Substitution.Index];
        return Slot.IsDynamicIdent == IsDynamicIdent ? &Slot : nullptr;
    }

    std::optional<hir::ConstValId> SemaSession::findBoundSplicePayload(const frontend::ast::QuoteSubstitution& Substitution, bool IsDynamicIdent)
    {
        const CodeSubstitutionSlot* Slot = findCodeSubstitution(Substitution, IsDynamicIdent);
        INK_RETURN_IF(Slot == nullptr || !Slot->CapturedPayload.valid(), std::nullopt);
        return Slot->CapturedPayload;
    }

    std::optional<ComptimeValue> SemaSession::findBoundSpliceValue(const frontend::ast::QuoteSubstitution& Substitution, bool IsDynamicIdent)
    {
        const auto Payload = findBoundSplicePayload(Substitution, IsDynamicIdent);
        INK_RETURN_IF(!Payload.has_value(), std::nullopt);
        return constValPool().get(*Payload);
    }

    void SemaSession::setOnDemandTemplateSkeletonBuilder(std::function<const TemplateSkeleton*(hir::DefId)> Builder)
    {
        driverCallbacks().OnDemandSkeletonBuilder = std::move(Builder);
    }

    void SemaSession::setOnDemandNominalInstantiator(std::function<void(hir::TypeId, core::SourceId, core::SourceRange)> Instantiator)
    {
        driverCallbacks().OnDemandNominalInstantiator = std::move(Instantiator);
    }

    void SemaSession::ensureNominalInstanceHydrated(hir::TypeId Type, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        if (driverCallbacks().OnDemandNominalInstantiator)
        {
            driverCallbacks().OnDemandNominalInstantiator(Type, UseSource, UseSpan);
        }
    }

    void SemaSession::setOnDemandHostInstanceResolver(OnDemandHostInstanceResolver Resolver)
    {
        driverCallbacks().HostInstanceResolver = std::move(Resolver);
    }

    std::optional<hir::DefId> SemaSession::findInstantiatedDeclByStableKey(ModuleId OwnerModule, std::span<const std::uint8_t> StableDeclKey) const noexcept
    {
        INK_RETURN_IF(!OwnerModule.valid() || StableDeclKey.empty(), std::nullopt);
        const auto ModIt = InstantiatedDeclByStableKey.find(OwnerModule.Index);
        INK_RETURN_IF(ModIt == InstantiatedDeclByStableKey.end(), std::nullopt);
        const std::string_view KeyView(reinterpret_cast<const char*>(StableDeclKey.data()), StableDeclKey.size());
        const auto KeyIt = ModIt->second.find(KeyView);
        return KeyIt != ModIt->second.end() ? std::optional<hir::DefId>{KeyIt->second} : std::nullopt;
    }

    void SemaSession::registerInstantiatedDeclStableKey(ModuleId OwnerModule, std::span<const std::uint8_t> StableDeclKey, hir::DefId Def)
    {
        INK_RETURN_IF(!OwnerModule.valid() || StableDeclKey.empty() || !Def.valid());
        InstantiatedDeclByStableKey[OwnerModule.Index].emplace(std::string(reinterpret_cast<const char*>(StableDeclKey.data()), StableDeclKey.size()), Def);
    }

    std::optional<hir::DefId> SemaSession::resolveInstantiatedMemberByStableKey(hir::DefId HostDeclDef, const hir::MonomorphKey* HostInstanceKey, ModuleId OwnerModule, std::span<const std::uint8_t> StableDeclKey)
    {
        if (const auto Existing = findInstantiatedDeclByStableKey(OwnerModule, StableDeclKey))
        {
            return Existing;
        }
        if (!driverCallbacks().HostInstanceResolver || !HostDeclDef.valid() || HostInstanceKey == nullptr || !OwnerModule.valid() || StableDeclKey.empty())
        {
            return std::nullopt;
        }
        const auto Resolved = driverCallbacks().HostInstanceResolver(HostDeclDef, HostInstanceKey, OwnerModule, StableDeclKey);
        if (Resolved && Resolved->valid())
        {
            registerInstantiatedDeclStableKey(OwnerModule, StableDeclKey, *Resolved);
        }
        return Resolved;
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
        if (const TemplateSkeleton* Existing = findTemplateSkeleton(TemplateDef))
        {
            return Existing;
        }
        const SemDeclHeader* Header = findLoadedDeclHeader(TemplateDef);
        const bool CanBuildOnDemand = getSourceModule(ModuleId{TemplateDef.ModuleIndex}) != nullptr || (Header != nullptr && Header->Origin.HostInstanceKey != nullptr && Header->AstDecl != nullptr);
        if (driverCallbacks().OnDemandSkeletonBuilder && CanBuildOnDemand)
        {
            if (const TemplateSkeleton* Built = driverCallbacks().OnDemandSkeletonBuilder(TemplateDef))
            {
                return Built;
            }
        }
        return loadFromExternalOrDefault(*this, TemplateDef.ModuleIndex, findTemplateSkeleton(TemplateDef), &ModuleInterface::loadTemplateSkeleton, TemplateDef);
    }

    void SemaSession::storeExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance, ExpandedContainer Container)
    {
        Caches->ExpandedContainers.write(*this, InstantiatedDeclKey{TargetDef, Instance}, std::make_unique<ExpandedContainer>(std::move(Container)));
    }

    const StaticValidationItem* SemaSession::allocateValidationItem(StaticValidationItem Item)
    {
        OwnedValidationItems.push_back(std::move(Item));
        return &OwnedValidationItems.back();
    }

    const ExpandedDeclPosition* SemaSession::allocateDeclPosition(ExpandedDeclPosition Pos)
    {
        OwnedDeclPositions.push_back(Pos);
        return &OwnedDeclPositions.back();
    }

    const ExpandedContainer* SemaSession::findExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<ExpandedContainer>(*this, Caches->ExpandedContainers, InstantiatedDeclKey{TargetDef, Instance}, {QueryKey::makeDecl(QueryKind::ExpandDeclScope, TargetDef, Instance), QueryKey::makeDecl(QueryKind::DeclShapeView, TargetDef, Instance)});
    }

    std::expected<const ExpandedContainer*, ModuleLoadError> SemaSession::getExpandedContainer(hir::DefId TargetDef, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, TargetDef.ModuleIndex, findExpandedContainer(TargetDef, Instance), &ModuleInterface::loadDeclShape, TargetDef, Instance);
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
        return loadFromExternalOrDefault(*this, ExtendDef.ModuleIndex, findValidatedExtend(ExtendDef), &ModuleInterface::loadExtendDetail, ExtendDef);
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

    void SemaSession::storeNominalInfo(hir::TypeId Type, hir::NominalTypeInfo Info)
    {
        const bool IsFixedBuiltinSlice = Types.contains(Type) && Types.get(Type).Kind == hir::SemTypeKind::Slice;
        const bool HadNominalInfo = Layouts.findNominalInfo(Type) != nullptr;
        const bool HadPrehydratedLayout = !HadNominalInfo && Layouts.findLayout(Type) != nullptr;
        if (MetadataHydrationDepth == 0U)
        {
            if (HadNominalInfo)
            {
                runtimeInvalidateSubgraph(QueryKey::makeType(QueryKind::NominalInfoBuild, Type));
            }
            else if (!IsFixedBuiltinSlice && !HadPrehydratedLayout && !runtimeIsActiveOnStack(QueryKey::makeType(QueryKind::NominalInfoBuild, Type)))
            {
                // Pre-existing layout queries may have failed on an incomplete declaration.
                // Preserve the logical fields of other declarations referring to this one.
                runtimeInvalidateSubgraph(QueryKey::makeType(QueryKind::TypeLayoutCompute, Type));
            }
        }
        if (!CachedTypeKeys.empty())
        {
            invalidateCachedTypeKey(Type);
        }
        const bool PreserveLayouts = (MetadataHydrationDepth > 0U) || HadPrehydratedLayout || (IsFixedBuiltinSlice && !HadNominalInfo);
        Layouts.storeNominalInfo(Type, Info, PreserveLayouts);
    }

    void SemaSession::storeClassVTable(hir::TypeId ClassType, hir::VTableLayout Layout)
    {
        Layouts.storeClassVTable(ClassType, Layout);
    }

    void SemaSession::storeInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::InterfaceTableLayout Layout)
    {
        Layouts.storeInterfaceTable(ImplType, InterfaceType, Layout);
    }

    void SemaSession::commitComputedLayout(hir::TypeLayout Layout)
    {
        if (const auto* Existing = Layouts.findLayout(Layout.Type))
        {
            const bool SameFields = Existing->Fields.size() == Layout.Fields.size() && std::equal(Existing->Fields.begin(), Existing->Fields.end(), Layout.Fields.begin(), [](const hir::FieldLayout& A, const hir::FieldLayout& B)
                                                                                                  {
                                                                                                      return A.FieldType == B.FieldType && A.ByteOffset == B.ByteOffset && A.ByteSize == B.ByteSize && A.EffectiveAlign == B.EffectiveAlign;
                                                                                                  });
            const bool SameLayout = Existing->ByteSize == Layout.ByteSize && Existing->ByteAlign == Layout.ByteAlign && Existing->RequiredAlign == Layout.RequiredAlign && Existing->IsUnion == Layout.IsUnion && Existing->IsPacked == Layout.IsPacked && Existing->IsReprC == Layout.IsReprC && Existing->EnumStorageType == Layout.EnumStorageType && SameFields;
            if (!SameLayout)
            {
                // A replacement can affect fixed layouts supplied without query edges.
                runtimeInvalidateSubgraph(QueryKey::makeType(QueryKind::TypeLayoutCompute, Layout.Type));
            }
        }
        Layouts.storeLayout(Layout.Type, Layout);
    }

    void SemaSession::storeComputedLayout(const hir::TypeLayout& Layout)
    {
        INK_CHECK(Layout.Type.valid());
        if (runtimeCurrentWriteVersion() == 0U)
        {
            // External fixed layouts also supersede any earlier failed query.
            const auto Copy = Layout;
            if (MetadataHydrationDepth == 0U)
            {
                runtimeInvalidateSubgraph(QueryKey::makeType(QueryKind::TypeLayoutCompute, Copy.Type));
            }
            Layouts.storeLayout(Copy.Type, Copy);
            return;
        }
        hir::TypeLayout Copy = Layout;
        Copy.Fields = Arena.copySlice(Layout.Fields);
        // Arena-allocated immutable copy ensures pointers returned by findComputedLayout never dangle on candidate rollback.
        const auto* Stable = Arena.create<hir::TypeLayout>(Copy);
        Caches->Layouts.write(*this, Copy.Type, Stable);
    }

    std::optional<bool> SemaSession::findProtocolCapability(const QueryKey& Key) const noexcept
    {
        const auto* Found = Caches->ProtocolCapabilities.find(*this, Key, {Key});
        INK_RETURN_IF(!Found, std::nullopt);
        return *Found;
    }

    void SemaSession::storeProtocolCapability(const QueryKey& Key, bool Satisfied)
    {
        INK_CHECK(Key.Kind == QueryKind::ProtocolCapability);
        Caches->ProtocolCapabilities.write(*this, Key, Satisfied);
    }

    void SemaSession::invalidateProtocolCapability(const QueryKey& Key) noexcept
    {
        Caches->ProtocolCapabilities.erase(Key);
    }

    std::optional<MaterializeTypeResult> SemaSession::findMaterializeTypeResult(const QueryKey& Key) const noexcept
    {
        const auto* Found = Caches->MaterializeTypes.find(*this, Key, {Key});
        INK_RETURN_IF(!Found, std::nullopt);
        return *Found;
    }

    void SemaSession::storeMaterializeTypeResult(const QueryKey& Key, MaterializeTypeResult Result)
    {
        INK_CHECK(Key.Kind == QueryKind::MaterializeSharedType || Key.Kind == QueryKind::MaterializeOwnedType);
        Caches->MaterializeTypes.write(*this, Key, Result);
    }

    void SemaSession::invalidateMaterializeType(const QueryKey& Key) noexcept
    {
        Caches->MaterializeTypes.erase(Key);
    }

    std::optional<FfiSafetyResult> SemaSession::findFfiSafetyResult(hir::TypeId Type) const noexcept
    {
        const FfiSafetyResult* Found = Caches->FfiSafety.find(*this, Type, {QueryKey::makeType(QueryKind::FfiSafetyCheck, Type)});
        INK_RETURN_IF(!Found, std::nullopt);
        return *Found;
    }

    void SemaSession::storeFfiSafetyResult(hir::TypeId Type, const FfiSafetyResult& Result)
    {
        Caches->FfiSafety.write(*this, Type, Result);
    }

    std::optional<bool> SemaSession::findFfiSafety(hir::TypeId Type) const noexcept
    {
        INK_TRY_OPTIONAL_ASSIGN(const auto Result, findFfiSafetyResult(Type));
        return Result.Safe;
    }

    void SemaSession::storeFfiSafety(hir::TypeId Type, bool IsSafe)
    {
        storeFfiSafetyResult(Type, FfiSafetyResult{IsSafe, IsSafe ? FfiUnsafeReason::None : FfiUnsafeReason::NotCAbiCompatible, Type, hir::AbiKind::Ink});
    }

    std::size_t SemaSession::AttrRecordMountKeyHash::operator()(const AttrRecordMountKey& Key) const noexcept
    {
        std::size_t Seed = std::hash<bool>{}(Key.IsDecl);
        Seed ^= hir::DefIdHash{}(Key.DeclDef) + 0x9E3779B97F4A7C15ULL + (Seed << 6U) + (Seed >> 2U);
        Seed ^= std::hash<const hir::MonomorphKey*>{}(Key.InstanceKey) + 0x9E3779B97F4A7C15ULL + (Seed << 6U) + (Seed >> 2U);
        Seed ^= std::hash<std::uint32_t>{}(Key.SyntaxRoot.Index) + 0x9E3779B97F4A7C15ULL + (Seed << 6U) + (Seed >> 2U);
        Seed ^= std::hash<std::uint32_t>{}(Key.AstNodeOrdinal) + 0x9E3779B97F4A7C15ULL + (Seed << 6U) + (Seed >> 2U);
        Seed ^= std::hash<std::uint32_t>{}(Key.MountOrdinal) + 0x9E3779B97F4A7C15ULL + (Seed << 6U) + (Seed >> 2U);
        return Seed;
    }

    const AttributeDef* SemaSession::findAttributeDef(hir::DefId AttrDef) const noexcept
    {
        return VersionedCacheStore::findOwnedPtr<AttributeDef>(*this, Caches->RegisteredAttributes, AttrDef, {QueryKey::makeDecl(QueryKind::AttributeDefRegister, AttrDef)});
    }

    const AttributeDef* SemaSession::findAttributeDefByCompanion(hir::DefId CompanionStructDef) const noexcept
    {
        const auto It = CompanionToAttrDef.find(CompanionStructDef);
        return It != CompanionToAttrDef.end() ? findAttributeDef(It->second) : nullptr;
    }

    void SemaSession::setOnDemandAttributeRegistrar(std::function<const AttributeDef*(hir::DefId)> Registrar)
    {
        driverCallbacks().OnDemandAttributeRegistrar = std::move(Registrar);
    }

    std::expected<const AttributeDef*, ModuleLoadError> SemaSession::getAttributeDef(hir::DefId AttrDef)
    {
        if (const AttributeDef* Existing = findAttributeDef(AttrDef))
        {
            return Existing;
        }
        if (driverCallbacks().OnDemandAttributeRegistrar && getSourceModule(ModuleId{AttrDef.ModuleIndex}) != nullptr)
        {
            if (const AttributeDef* Built = driverCallbacks().OnDemandAttributeRegistrar(AttrDef))
            {
                return Built;
            }
        }
        return loadFromExternalOrDefault(*this, AttrDef.ModuleIndex, findAttributeDef(AttrDef), &ModuleInterface::loadAttributeDef, AttrDef);
    }

    bool SemaSession::registerCustomAttribute(const AttributeDef& Def)
    {
        const hir::DefId Key = Def.AttrDefId;
        INK_RETURN_IF(findAttributeDef(Key) != nullptr, false);
        Caches->RegisteredAttributes.write(*this, Key, std::make_unique<AttributeDef>(Def));
        if (Def.CompanionRecordStructDef.valid())
        {
            CompanionToAttrDef[Def.CompanionRecordStructDef] = Key;
        }
        return true;
    }

    std::uint32_t SemaSession::findOrAllocateAttrRecordSlot(const MountTarget& TargetMount, std::uint32_t MountOrdinal, const ComptimeValue& RecordVal)
    {
        AttrRecordMountKey Key;
        Key.MountOrdinal = MountOrdinal;
        if (const auto* DeclT = std::get_if<InstantiatedDeclKey>(&TargetMount))
        {
            Key.IsDecl = true;
            Key.DeclDef = DeclT->Def;
            Key.InstanceKey = DeclT->Instance;
        }
        else if (const auto* SynT = std::get_if<SyntaxMountTarget>(&TargetMount))
        {
            Key.IsDecl = false;
            Key.SyntaxRoot = SynT->Root;
            Key.AstNodeOrdinal = SynT->AstNodeOrdinal;
            Key.InstanceKey = SynT->HostInstance;
        }
        if (const auto It = MountAttrRecordSlots.find(Key); It != MountAttrRecordSlots.end())
        {
            return It->second;
        }
        const std::uint32_t SlotId = ConstPool->allocateAttrRecordSlot(RecordVal);
        MountAttrRecordSlots.emplace(Key, SlotId);
        return SlotId;
    }

    InstanceOutputPlan& InstanceOutputRegistry::internPlan(const hir::MonomorphKey* HostKey, ModuleId HostDefModule, hir::DefId HostDeclDef)
    {
        if (const auto It = Plans.find(HostKey); It != Plans.end() && It->second != nullptr && !It->second->Invalidated)
        {
            return *It->second;
        }
        const std::size_t Gen = ++NextGenerationByHost[HostKey];
        InstanceOutputPlan& Created = History.emplace_back();
        Created.HostDefModule = HostDefModule;
        Created.HostDeclDef = HostDeclDef;
        Created.HostKey = HostKey;
        Created.Generation = Gen;
        Plans[HostKey] = &Created;
        return Created;
    }

    InstanceOutputPlan* InstanceOutputRegistry::findMutablePlan(const hir::MonomorphKey* HostKey) noexcept
    {
        const auto It = Plans.find(HostKey);
        return (It != Plans.end() && It->second != nullptr && !It->second->Invalidated) ? It->second : nullptr;
    }

    const InstanceOutputPlan* InstanceOutputRegistry::findPlan(const hir::MonomorphKey* HostKey) const noexcept
    {
        const auto It = Plans.find(HostKey);
        return (It != Plans.end() && It->second != nullptr && !It->second->Invalidated) ? It->second : nullptr;
    }

    void InstanceOutputRegistry::commitPlan(const hir::MonomorphKey* HostKey, std::size_t Generation)
    {
        const auto It = Plans.find(HostKey);
        if (It == Plans.end() || It->second == nullptr || It->second->Invalidated || It->second->Generation != Generation)
        {
            return;
        }
        if (!It->second->Committed)
        {
            It->second->Committed = true;
            Committed.push_back(It->second);
        }
    }

    void InstanceOutputRegistry::invalidatePlan(const hir::MonomorphKey* HostKey, std::size_t Generation)
    {
        if (const auto It = Plans.find(HostKey); It != Plans.end() && It->second != nullptr && It->second->Generation == Generation)
        {
            It->second->Invalidated = true;
            It->second->Committed = false;
            Plans.erase(It);
        }
        std::erase_if(Committed, [&](const InstanceOutputPlan* Plan)
                      {
                          return Plan == nullptr || (Plan->HostKey == HostKey && Plan->Generation == Generation);
                      });
    }

    void InstanceOutputRegistry::invalidatePlansForHostDecl(hir::DefId HostDeclDef, const std::function<void(const hir::MonomorphKey*, std::size_t)>& Invalidate)
    {
        for (auto It = Plans.begin(); It != Plans.end();)
        {
            if (It->second != nullptr && It->second->HostDeclDef == HostDeclDef)
            {
                if (Invalidate)
                {
                    Invalidate(It->first, It->second->Generation);
                }
                It->second->Invalidated = true;
                It->second->Committed = false;
                It = Plans.erase(It);
            }
            else
            {
                ++It;
            }
        }
        std::erase_if(Committed, [&](const InstanceOutputPlan* Plan)
                      {
                          return Plan == nullptr || Plan->HostDeclDef == HostDeclDef;
                      });
    }

    std::span<const InstanceOutputPlan* const> InstanceOutputRegistry::committedPlans() const noexcept
    {
        return Committed;
    }

    void SemaSession::pushActiveStageView(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, StageViewId ViewId)
    {
        ActiveStageViews.emplace_back(InstantiatedDeclKey{TargetDecl, InstanceKey}, ViewId);
    }

    void SemaSession::popActiveStageView(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey)
    {
        for (auto It = ActiveStageViews.rbegin(); It != ActiveStageViews.rend(); ++It)
        {
            if (It->first.Def == TargetDecl && It->first.Instance == InstanceKey)
            {
                ActiveStageViews.erase(std::next(It).base());
                return;
            }
        }
    }

    const StageViewRecord* SemaSession::findActiveStageView(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey) const noexcept
    {
        for (auto It = ActiveStageViews.rbegin(); It != ActiveStageViews.rend(); ++It)
        {
            if (It->first.Def == TargetDecl && It->first.Instance == InstanceKey)
            {
                return findStageView(It->second);
            }
        }
        return nullptr;
    }

    void SemaSession::recordLoweredOriginalImplChain(hir::DefId WrapperDef, std::vector<hir::DefId> Chain)
    {
        LoweredWrapChains[WrapperDef] = std::move(Chain);
    }

    std::span<const hir::DefId> SemaSession::findLoweredOriginalImplChain(hir::DefId WrapperDef) const noexcept
    {
        const auto It = LoweredWrapChains.find(WrapperDef);
        return It != LoweredWrapChains.end() ? std::span<const hir::DefId>(It->second) : std::span<const hir::DefId>{};
    }

    void SemaSession::setWrapLayerDepth(hir::DefId OrigDef, std::uint32_t Depth)
    {
        WrapLayerDepths[OrigDef] = Depth;
    }

    std::uint32_t SemaSession::findWrapLayerDepth(hir::DefId OrigDef) const noexcept
    {
        const auto It = WrapLayerDepths.find(OrigDef);
        return It != WrapLayerDepths.end() ? It->second : 0U;
    }

    InstanceOutputRegistry& SemaSession::instanceOutputRegistry() noexcept
    {
        return InstanceOutputs;
    }

    const InstanceOutputRegistry& SemaSession::instanceOutputRegistry() const noexcept
    {
        return InstanceOutputs;
    }

    void SemaSession::setPlanInvalidationCallback(std::function<void(const hir::MonomorphKey*, std::size_t)> Callback)
    {
        driverCallbacks().PlanInvalidationCallback = std::move(Callback);
    }

    void SemaSession::setOnDemandDecoratorRegistrar(std::function<const DecoratorDef*(hir::DefId)> Registrar)
    {
        driverCallbacks().OnDemandDecoratorRegistrar = std::move(Registrar);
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
        if (const DecoratorDef* Existing = findDecoratorDef(DecDef))
        {
            return Existing;
        }
        if (DecDef.ModuleIndex < Modules.size() && Modules[DecDef.ModuleIndex] != nullptr && !Modules[DecDef.ModuleIndex]->isLoadedFromMetadata())
        {
            if (driverCallbacks().OnDemandDecoratorRegistrar)
            {
                if (const DecoratorDef* Built = driverCallbacks().OnDemandDecoratorRegistrar(DecDef))
                {
                    return Built;
                }
            }
        }
        return loadFromExternalOrDefault(*this, DecDef.ModuleIndex, findDecoratorDef(DecDef), &ModuleInterface::loadDecoratorDef, DecDef);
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

    BodyLookupKey SemaSession::functionBodyKey(hir::DefId FuncDef, const hir::MonomorphKey* Instance) const noexcept
    {
        return {FuncDef, Instance, findWrapLayerDepth(FuncDef), hir::SynthLifecycleTag::None};
    }

    const hir::HirFuncBody* SemaSession::readFunctionBody(hir::ResolvedMethodRef Method, core::SourceId UseSource, core::SourceRange UseSpan) const
    {
        const auto Key = QueryKey::makeBody(functionBodyKey(Method.MethodDef, Method.InstanceKey));
        const auto* Found = findLoweredBody(Key.Body);
        if (!runtimeIsActiveOnStack(Key))
        {
            const SemDeclHeader* Header = findLoadedDeclHeader(Method.MethodDef);
            const SemFunctionDetail* Detail = findFunctionDetail(Method.MethodDef, Method.InstanceKey);
            const bool IsExternalConcrete = Method.InstanceKey == nullptr && getSourceModule(ModuleId{Method.MethodDef.ModuleIndex}) == nullptr;
            const bool NoBodyDecl = IsExternalConcrete || (Header != nullptr && Header->Kind == SemDeclKind::BuiltinIntrinsic) || (Detail != nullptr && !Detail->HasBody);
            runtimeRecordDependency(Key, UseSource, UseSpan, Found != nullptr || NoBodyDecl);
        }
        return Found;
    }

    const hir::HirFuncBody* SemaSession::findLoweredBody(const BodyLookupKey& Key) const noexcept
    {
        const auto Producer = Key.SynthTag == hir::SynthLifecycleTag::DynamicGlobalInit ? QueryKey::makeDecl(QueryKind::GlobalInitValue, Key.OwnerDef, Key.InstanceKey) : QueryKey::makeBody(Key);
        const auto* Found = Caches->LoweredBodies.find(*this, Key, {Producer});
        return Found != nullptr ? *Found : nullptr;
    }

    std::expected<const hir::HirFuncBody*, ModuleLoadError> SemaSession::getLoweredBody(const BodyLookupKey& Key)
    {
        return loadFromExternalOrDefault(*this, Key.OwnerDef.ModuleIndex, findLoweredBody(Key), &ModuleInterface::loadEvaluatableBody, Key);
    }

    void SemaSession::recordCheckedDefaultArg(hir::DefId FuncDef, std::size_t ParamIndex, const hir::HirExpr* Expr)
    {
        auto& Records = CheckedDefaultArgs[FuncDef];
        if (ParamIndex >= Records.size())
        {
            Records.resize(ParamIndex + 1U);
        }
        Records[ParamIndex] = DefaultArgRecord(Expr);
    }

    DefaultArgRecord SemaSession::checkedDefaultArg(hir::DefId FuncDef, std::size_t ParamIndex) const noexcept
    {
        const auto Records = checkedDefaultArgs(FuncDef);
        return ParamIndex < Records.size() ? Records[ParamIndex] : DefaultArgRecord{};
    }

    std::span<const DefaultArgRecord> SemaSession::checkedDefaultArgs(hir::DefId FuncDef) const noexcept
    {
        const auto It = CheckedDefaultArgs.find(FuncDef);
        INK_RETURN_IF(It == CheckedDefaultArgs.end(), {});
        return It->second;
    }

    void SemaSession::registerComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance, hir::ConstValId Value)
    {
        Caches->ComptimeConstVals.write(*this, InstantiatedDeclKey{ConstDef, Instance}, Value);
    }

    std::optional<hir::ConstValId> SemaSession::findComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const auto* Found = Caches->ComptimeConstVals.find(*this, InstantiatedDeclKey{ConstDef, Instance}, {QueryKey::makeDecl(QueryKind::ComptimeConstEval, ConstDef, Instance)});
        INK_RETURN_IF(!Found, std::nullopt);
        return *Found;
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SemaSession::getComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, ConstDef.ModuleIndex, findComptimeConstVal(ConstDef, Instance), &ModuleInterface::loadComptimeConstVal, ConstDef, Instance);
    }

    void SemaSession::registerMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance, hir::ConstValId Value)
    {
        Caches->MaterializedGlobalInits.write(*this, InstantiatedDeclKey{GlobalDef, Instance}, Value);
    }

    std::optional<hir::ConstValId> SemaSession::findMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) const noexcept
    {
        const auto* Found = Caches->MaterializedGlobalInits.find(*this, InstantiatedDeclKey{GlobalDef, Instance}, {QueryKey::makeDecl(QueryKind::GlobalInitValue, GlobalDef, Instance)});
        INK_RETURN_IF(!Found, std::nullopt);
        return *Found;
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SemaSession::getMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance)
    {
        return loadFromExternalOrDefault(*this, GlobalDef.ModuleIndex, findMaterializedGlobalInit(GlobalDef, Instance), &ModuleInterface::loadMaterializedGlobalInit, GlobalDef, Instance);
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

    std::vector<InstantiatedDeclKey> SemaSession::allCtorDelegationKeys() const
    {
        std::vector<InstantiatedDeclKey> Result;
        const auto& Map = Caches->CtorDelegationTargets.committed();
        Result.reserve(Map.size());
        for (const auto& [Key, TargetKey] : Map)
        {
            if (TargetKey.has_value())
            {
                Result.push_back(Key);
            }
        }
        return Result;
    }

    const std::deque<SemDeclHeader>& SemaSession::allDeclHeaders(ModuleId Module) const noexcept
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
        INK_CHECK(Types.contains(Type));
        CachedTypeKeys[Type] = CachedTypeKey{std::move(KeyBytes), Hash64};
    }

    const CachedTypeKey* SemaSession::findCachedTypeKey(hir::TypeId Type) const noexcept
    {
        INK_RETURN_IF(!Type.valid(), nullptr);
        const auto Found = CachedTypeKeys.find(Type);
        return Found != CachedTypeKeys.end() ? &Found->second : nullptr;
    }

    void SemaSession::invalidateCachedTypeKey(hir::TypeId Type)
    {
        INK_RETURN_IF(!Type.valid());
        for (const hir::TypeId Dependent : Types.collectDependentTypes(Type))
        {
            CachedTypeKeys.erase(Dependent);
        }
    }

    std::vector<hir::TypeId> SemaSession::invalidateLayout(hir::TypeId Type)
    {
        return Layouts.invalidateLayout(Type);
    }

    void SemaSession::invalidateFfiSafety(hir::TypeId Type) noexcept
    {
        Caches->FfiSafety.erase(Type);
        if (Types.contains(Type))
        {
            Types.setFfiSafeFlag(Type, false);
        }
    }

    std::vector<hir::TypeId> SemaSession::invalidateHierarchy(hir::TypeId Type)
    {
        auto Affected = Layouts.invalidateTypeAndDependents(Type);
        for (const auto Dependent : Affected)
        {
            Caches->NominalHierarchies.erase(Dependent);
        }
        invalidateCachedTypeKey(Type);
        return Affected;
    }

    void SemaSession::invalidateDeclDetails(const InstantiatedDeclKey& Key) noexcept
    {
        if (Key.Instance == nullptr)
        {
            CheckedDefaultArgs.erase(Key.Def);
        }
        Caches->FunctionDetails.erase(Key);
        Caches->VarDetails.erase(Key);
        Caches->TypeAliasDetails.erase(Key);
        // Enum syntax and the predecessor edge belong to member registration.
        // Invalidation discards just the value produced by EnumDiscriminant.
        auto& Variants = Caches->EnumVariantDetails.committed();
        if (const auto It = Variants.find(Key); It != Variants.end())
        {
            It->second->Discriminant = {};
        }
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
        invalidateInstantiatedAttrs(Key);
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
        if (Instance != nullptr)
        {
            // Retire only products of this specialization. Preserve DefId slots
            // for old dependency edges and keep shared template headers live.
            // Owners precede their members, so the same pass retires nested
            // declarations without scanning every other instance separately.
            if (Instance->TemplateDef == TargetDef && TargetDef.ModuleIndex < DeclHeadersByModule.size())
            {
                auto& Headers = DeclHeadersByModule[TargetDef.ModuleIndex];
                for (auto& Header : Headers)
                {
                    if (Header.Def.valid() && (Header.Origin.HostInstanceKey == Instance || (Header.OwnerDef.valid() && Header.OwnerDef.ModuleIndex == TargetDef.ModuleIndex && Header.OwnerDef.LocalDefIndex < Headers.size() && !Headers[Header.OwnerDef.LocalDefIndex].Def.valid())))
                    {
                        Header.Def = {};
                    }
                }
            }
            const auto* Plan = InstanceOutputs.findPlan(Instance);
            const auto Generation = Plan ? Plan->Generation : 0U;
            if (Plan)
            {
                InstanceOutputs.invalidatePlan(Instance, Generation);
            }
            if (driverCallbacks().PlanInvalidationCallback)
            {
                driverCallbacks().PlanInvalidationCallback(Instance, Generation);
            }
        }
        else
        {
            InstanceOutputs.invalidatePlansForHostDecl(TargetDef, driverCallbacks().PlanInvalidationCallback);
        }
    }

    void SemaSession::invalidateLoweredBody(const BodyLookupKey& Key) noexcept
    {
        Caches->LoweredBodies.erase(Key);
    }

    void SemaSession::invalidateComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* Instance) noexcept
    {
        Caches->ComptimeConstVals.erase(InstantiatedDeclKey{ConstDef, Instance});
    }

    void SemaSession::invalidateGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* Instance) noexcept
    {
        const InstantiatedDeclKey Key{GlobalDef, Instance};
        Caches->MaterializedGlobalInits.erase(Key);
        Caches->LoweredBodies.erase(BodyLookupKey{GlobalDef, Instance, 0U, hir::SynthLifecycleTag::DynamicGlobalInit});
        // A comptime declaration's inferred type belongs to ComptimeConstEval.
        // Its optional runtime storage can be invalidated independently.
        if (const auto* Header = findLoadedDeclHeader(GlobalDef); Header && Header->IsComptime)
        {
            return;
        }
        auto& Vars = Caches->VarDetails.committed();
        if (const auto Found = Vars.find(Key); Found != Vars.end() && Found->second != nullptr && Found->second->TypeSyntax == nullptr)
        {
            // Inferred types belong to this initializer, explicit types do not.
            Found->second->Type = {};
        }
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
