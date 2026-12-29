#include "ink/toolchain/workspace/workspace_check.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace ink::toolchain::workspace
{
    namespace
    {
        std::atomic<std::uint64_t> NextSnapshotId{1U};

        sema::BootstrapMode toSemaBootstrapMode(driver::DriverBootstrapMode Mode) noexcept
        {
            switch (Mode)
            {
            case driver::DriverBootstrapMode::Normal:
                return sema::BootstrapMode::Normal;
            case driver::DriverBootstrapMode::NoCore:
                return sema::BootstrapMode::NoCore;
            case driver::DriverBootstrapMode::BuildingBuiltin:
                return sema::BootstrapMode::BuildingBuiltin;
            case driver::DriverBootstrapMode::BuildingCore:
                return sema::BootstrapMode::BuildingCore;
            case driver::DriverBootstrapMode::BuildingStdConcurrency:
                return sema::BootstrapMode::BuildingStdConcurrency;
            }
            return sema::BootstrapMode::Normal;
        }

        std::string pathToUtf8(const std::filesystem::path& Path)
        {
            const auto U8 = Path.u8string();
            return std::string(reinterpret_cast<const char*>(U8.data()), U8.size());
        }

        std::expected<std::string, core::Diagnostic> readFileText(const std::filesystem::path& Path)
        {
            std::error_code Ec;
            const auto Size = std::filesystem::file_size(Path, Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, pathToUtf8(Path), Ec.message()));
            INK_RETURN_UNEXPECTED_IF(!core::SourceManager::checkSourceLength(static_cast<std::size_t>(Size)), core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, pathToUtf8(Path), "source file exceeds maximum length"));
            std::ifstream In(Path, std::ios::binary);
            INK_RETURN_UNEXPECTED_IF(!In.is_open(), core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, pathToUtf8(Path), "unable to open source file"));
            std::string Content(static_cast<std::size_t>(Size), '\0');
            if (Size > 0U)
            {
                In.read(Content.data(), static_cast<std::streamsize>(Size));
                INK_RETURN_UNEXPECTED_IF(!In.good() || static_cast<std::uintmax_t>(In.gcount()) != Size, core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, pathToUtf8(Path), "incomplete source file read"));
            }
            return Content;
        }

        std::string canonicalPhysicalKey(const std::filesystem::path& Path, std::string_view FallbackPath)
        {
            if (Path.empty())
            {
                return std::string(FallbackPath);
            }
            std::error_code Ec;
            const auto Weak = std::filesystem::weakly_canonical(Path, Ec);
            return Ec ? pathToUtf8(Path) : pathToUtf8(Weak);
        }

        sema::ModuleLoadError makeMissingOriginError(std::uint64_t SnapshotId, std::string_view KindName)
        {
            sema::ModuleLoadError Err;
            Err.Kind = sema::ModuleLoadErrorKind::IncompatibleDependency;
            Err.Message = "missing mounted dependency snapshot #" + std::to_string(SnapshotId) + " for forwarded " + std::string(KindName);
            return Err;
        }

        struct PairU64U64Hash
        {
                std::size_t operator()(const std::pair<std::uint64_t, std::uint64_t>& Key) const noexcept
                {
                    return core::hashCombine(std::hash<std::uint64_t>{}(Key.first), std::hash<std::uint64_t>{}(Key.second));
                }
        };

        struct TypeCacheKey
        {
                std::uint64_t SnapshotId = 0;
                hir::TypeId UpstreamType;

                bool operator==(const TypeCacheKey&) const noexcept = default;
        };

        struct TypeCacheKeyHash
        {
                std::size_t operator()(const TypeCacheKey& Key) const noexcept
                {
                    return core::hashCombine(std::hash<std::uint64_t>{}(Key.SnapshotId), std::hash<std::uint32_t>{}(Key.UpstreamType.Index));
                }
        };

        struct ConstCacheKey
        {
                std::uint64_t SnapshotId = 0;
                hir::ConstValId UpstreamConst;

                bool operator==(const ConstCacheKey&) const noexcept = default;
        };

        struct ConstCacheKeyHash
        {
                std::size_t operator()(const ConstCacheKey& Key) const noexcept
                {
                    return core::hashCombine(std::hash<std::uint64_t>{}(Key.SnapshotId), std::hash<std::uint32_t>{}(Key.UpstreamConst.Index));
                }
        };

        struct BodyCacheKey
        {
                std::uint64_t SnapshotId = 0;
                const hir::HirFuncBody* UpstreamBody = nullptr;

                bool operator==(const BodyCacheKey&) const noexcept = default;
        };

        struct BodyCacheKeyHash
        {
                std::size_t operator()(const BodyCacheKey& Key) const noexcept
                {
                    return core::hashCombine(std::hash<std::uint64_t>{}(Key.SnapshotId), std::hash<const hir::HirFuncBody*>{}(Key.UpstreamBody));
                }
        };

        struct MonomorphCacheKey
        {
                std::uint64_t SnapshotId = 0;
                const hir::MonomorphKey* UpstreamKey = nullptr;

                bool operator==(const MonomorphCacheKey&) const noexcept = default;
        };

        struct MonomorphCacheKeyHash
        {
                std::size_t operator()(const MonomorphCacheKey& Key) const noexcept
                {
                    return core::hashCombine(std::hash<std::uint64_t>{}(Key.SnapshotId), std::hash<const hir::MonomorphKey*>{}(Key.UpstreamKey));
                }
        };
    } // namespace

    SnapshotOriginRef FrozenOriginTable::originOfDecl(hir::DefId Def) const noexcept
    {
        if (const auto It = DeclOrigins.find(Def); It != DeclOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::Decl, Def.ModuleIndex, Def.LocalDefIndex};
    }

    SnapshotOriginRef FrozenOriginTable::originOfReadonlySlot(std::uint32_t SlotId) const noexcept
    {
        if (const auto It = ReadonlySlotOrigins.find(SlotId); It != ReadonlySlotOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::ReadonlySlot, SlotId, 0U};
    }

    SnapshotOriginRef FrozenOriginTable::originOfReadonlyBytes(std::uint32_t BlobId) const noexcept
    {
        if (const auto It = ReadonlyBytesOrigins.find(BlobId); It != ReadonlyBytesOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::ReadonlyBytes, BlobId, 0U};
    }

    SnapshotOriginRef FrozenOriginTable::originOfAttrRecordSlot(std::uint32_t SlotId) const noexcept
    {
        if (const auto It = AttrRecordSlotOrigins.find(SlotId); It != AttrRecordSlotOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::AttrRecordSlot, SlotId, 0U};
    }

    SnapshotOriginRef FrozenOriginTable::originOfCodeFragment(sema::CodeFragmentId Id) const noexcept
    {
        if (const auto It = CodeFragmentOrigins.find(Id); It != CodeFragmentOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::CodeFragment, Id.Index, 0U};
    }

    SnapshotOriginRef FrozenOriginTable::originOfStageView(sema::StageViewId Id) const noexcept
    {
        if (const auto It = StageViewOrigins.find(Id); It != StageViewOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::StageView, Id.Index, 0U};
    }

    struct CheckedPackage::Storage
    {
            SnapshotIdentity Identity;
            std::string PackageName;
            std::string PackageRootDir;
            sema::BootstrapMode Mode = sema::BootstrapMode::Normal;
            // Pin transitive dependencies first so their ASTs and sessions outlive this session.
            std::vector<std::shared_ptr<const CheckedPackage>> PinnedDependencies;
            std::unique_ptr<inkmeta::PackageStoreRegistry> MountedMetadataRegistry;
            std::vector<ExternalMetadataDep> PinnedMetadataDeps;
            std::shared_ptr<core::SourceManager> Sources;
            std::unique_ptr<core::CollectingDiagnosticConsumer> Collector;
            std::unique_ptr<core::DiagnosticEngine> Diagnostics;
            std::unique_ptr<core::ScopedDiagnosticConsumer> Subscription;
            std::unique_ptr<frontend::FrontendContext> Frontend;
            std::optional<target::TargetContext> Target;
            std::vector<frontend::parser::ParsedUnit> ParsedUnits;
            std::unique_ptr<sema::SemaContext> Context;
            std::shared_ptr<CrossSessionIdentityMap> IdentityMap;
            std::unique_ptr<sema::SemaSession> Session;
            sema::SemaCompileOutput SealedOutput;
            std::vector<std::string> ModulePaths;
            std::vector<std::string> IntermediateDirectories;
            FrozenOriginTable FrozenOrigins;
    };

    CheckedPackage::CheckedPackage(std::unique_ptr<Storage> Impl)
        : Impl(std::move(Impl))
    {
    }

    CheckedPackage::~CheckedPackage() = default;

    const SnapshotIdentity& CheckedPackage::identity() const noexcept
    {
        return Impl->Identity;
    }

    std::string_view CheckedPackage::packageName() const noexcept
    {
        return Impl->PackageName;
    }

    std::string_view CheckedPackage::packageRootDir() const noexcept
    {
        return Impl->PackageRootDir;
    }

    sema::BootstrapMode CheckedPackage::bootstrapMode() const noexcept
    {
        return Impl->Mode;
    }

    const target::TargetContext& CheckedPackage::target() const noexcept
    {
        return *Impl->Target;
    }

    const core::SourceManager& CheckedPackage::sourceManager() const noexcept
    {
        return *Impl->Sources;
    }

    const sema::SemaSession& CheckedPackage::session() const noexcept
    {
        return *Impl->Session;
    }

    std::span<const std::string> CheckedPackage::modulePaths() const noexcept
    {
        return Impl->ModulePaths;
    }

    std::span<const std::string> CheckedPackage::intermediateDirectories() const noexcept
    {
        return Impl->IntermediateDirectories;
    }

    std::span<const std::shared_ptr<const CheckedPackage>> CheckedPackage::pinnedDependencies() const noexcept
    {
        return Impl->PinnedDependencies;
    }

    std::span<const ExternalMetadataDep> CheckedPackage::pinnedMetadataDeps() const noexcept
    {
        return Impl->PinnedMetadataDeps;
    }

    const FrozenOriginTable& CheckedPackage::frozenOrigins() const noexcept
    {
        return Impl->FrozenOrigins;
    }

    std::shared_ptr<const CheckedPackage> CheckedPackage::findSnapshotInClosure(std::uint64_t SnapshotId) const noexcept
    {
        return Impl->IdentityMap->findMountedSnapshot(SnapshotId);
    }

    const hir::HirModule* CheckedPackage::findHirModule(std::string_view CanonicalPath) const noexcept
    {
        for (const auto& Mod : Impl->SealedOutput.HirModules)
        {
            if (Mod != nullptr && Mod->canonicalPath() == CanonicalPath)
            {
                return Mod.get();
            }
        }
        return nullptr;
    }

    struct CrossSessionIdentityMap::ImplState
    {
            explicit ImplState(sema::SemaSession& Consumer)
                : Consumer(Consumer)
            {
            }

            sema::SemaSession& Consumer;
            std::unordered_map<std::uint64_t, std::shared_ptr<const CheckedPackage>> MountedSnapshots;
            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, sema::ModuleId, PairU64U64Hash> ModuleMap;
            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, core::SourceId, PairU64U64Hash> SourceMap;
            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, sema::ScopeId, PairU64U64Hash> ModuleScopeMap;
            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, std::uint32_t, PairU64U64Hash> ScopeMarkMap;
            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, std::uint32_t, PairU64U64Hash> ExpansionMarkMap;
            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, sema::HygieneId, PairU64U64Hash> HygieneForward;
            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, std::uint32_t, PairU64U64Hash> QuoteTemplateForward;

            std::unordered_map<std::pair<std::uint64_t, std::uint64_t>, hir::HirOriginId, PairU64U64Hash> HirOriginForward;
            std::unordered_map<SnapshotOriginRef, hir::DefId, SnapshotOriginRefHash> DeclForward;
            std::unordered_map<hir::DefId, SnapshotOriginRef, hir::DefIdHash> DeclReverse;
            std::unordered_set<hir::DefId, hir::DefIdHash> HydratedDecls;
            std::unordered_set<hir::TypeId> HydratedNominalTypes;

            std::unordered_map<TypeCacheKey, hir::TypeId, TypeCacheKeyHash> TypeForward;
            std::unordered_map<MonomorphCacheKey, const hir::MonomorphKey*, MonomorphCacheKeyHash> MonomorphForward;
            std::unordered_map<ConstCacheKey, hir::ConstValId, ConstCacheKeyHash> ConstValForward;
            std::unordered_map<BodyCacheKey, const hir::HirFuncBody*, BodyCacheKeyHash> FuncBodyForward;

            std::unordered_map<SnapshotOriginRef, std::uint32_t, SnapshotOriginRefHash> ReadonlySlotForward;
            std::unordered_map<std::uint32_t, SnapshotOriginRef> ReadonlySlotReverse;
            std::unordered_map<SnapshotOriginRef, std::uint32_t, SnapshotOriginRefHash> ReadonlyBytesForward;
            std::unordered_map<std::uint32_t, SnapshotOriginRef> ReadonlyBytesReverse;
            std::unordered_map<SnapshotOriginRef, std::uint32_t, SnapshotOriginRefHash> AttrRecordSlotForward;
            std::unordered_map<std::uint32_t, SnapshotOriginRef> AttrRecordSlotReverse;
            std::unordered_map<SnapshotOriginRef, sema::CodeFragmentId, SnapshotOriginRefHash> CodeFragmentForward;
            std::unordered_map<sema::CodeFragmentId, SnapshotOriginRef> CodeFragmentReverse;
            std::unordered_map<SnapshotOriginRef, sema::StageViewId, SnapshotOriginRefHash> StageViewForward;
            std::unordered_map<sema::StageViewId, SnapshotOriginRef> StageViewReverse;
            std::unordered_map<sema::HygieneId, SnapshotOriginRef> HygieneReverse;

            core::SourceId importSource(const CheckedPackage& OriginSnap, core::SourceId UpstreamSource)
            {
                INK_RETURN_IF(!UpstreamSource.valid(), core::SourceId{});
                const std::pair<std::uint64_t, std::uint64_t> Key{OriginSnap.identity().SnapshotId, UpstreamSource.value()};
                if (const auto It = SourceMap.find(Key); It != SourceMap.end())
                {
                    return It->second;
                }
                const auto Buf = OriginSnap.sourceManager().findSource(UpstreamSource);
                if (Buf == nullptr)
                {
                    return core::SourceId{};
                }
                const auto Added = Consumer.context().sourceManager().tryAddSource(Buf->name(), Buf->text());
                const core::SourceId Imported = Added.value_or(core::SourceId{});
                SourceMap.emplace(Key, Imported);
                return Imported;
            }

            std::expected<sema::CodeFragmentId, sema::ModuleLoadError> importBoundFragment(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const frontend::ast::QuoteSubstitution& Binding, bool IsDynamicIdent)
            {
                const CheckedPackage* Owner = &Snap;
                if (Binding.OwnerContext && Binding.OwnerContext != &Snap.session().syntheticAstContext())
                {
                    // A fragment returned by a borrowed generic may retain a binding
                    // from an earlier dependency in the same pinned closure.
                    const auto Found = std::ranges::find_if(MountedSnapshots, [&](const auto& Entry)
                                                            {
                                                                return &Entry.second->session().syntheticAstContext() == Binding.OwnerContext;
                                                            });
                    if (Found == MountedSnapshots.end())
                    {
                        return std::unexpected(sema::ModuleLoadError{sema::ModuleLoadErrorKind::InvalidRecordPayload, "unknown quote owner context"});
                    }
                    Owner = Found->second.get();
                }
                const auto Id = Owner->session().findFragmentByOwner(Binding.Owner);
                const auto* Record = Owner->session().findCodeFragment(Id);
                if (!Binding.isBound() || !Record || Binding.Index >= Record->Substitutions.size() || Record->Substitutions[Binding.Index].IsDynamicIdent != IsDynamicIdent)
                {
                    return std::unexpected(sema::ModuleLoadError{sema::ModuleLoadErrorKind::InvalidRecordPayload, "invalid quote substitution"});
                }
                return Self.importCodeFragment(*Owner, Id);
            }

            std::expected<std::vector<frontend::ast::QuoteToken>, sema::ModuleLoadError> importQuoteTokens(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, std::span<const frontend::ast::QuoteToken> SrcTokens)
            {
                std::vector<frontend::ast::QuoteToken> Out;
                Out.reserve(SrcTokens.size());
                for (const auto& Tok : SrcTokens)
                {
                    if (const auto* Ph = Tok.placeholder())
                    {
                        auto Info = *Ph;
                        if (Tok.kind() == frontend::ast::QuoteTokenKind::Substitution)
                        {
                            INK_TRY_ASSIGN(const auto MappedRefFrag, importBoundFragment(Self, Snap, Info.Substitution, Info.IsDynamicIdent));
                            Info.Substitution.Owner = Consumer.substitutionOwner(MappedRefFrag);
                            Info.Substitution.OwnerContext = &Consumer.syntheticAstContext();
                        }
                        Out.push_back(frontend::ast::QuoteToken::makePlaceholder(Tok.kind(), Tok.span(), Info));
                    }
                    else if (const auto* Grp = Tok.group())
                    {
                        auto Info = *Grp;
                        INK_TRY_ASSIGN(auto MappedChildren, importQuoteTokens(Self, Snap, Grp->Children));
                        Info.Children = Consumer.hirArena().copySlice<frontend::ast::QuoteToken>(MappedChildren);
                        Out.push_back(frontend::ast::QuoteToken::makeGroup(Tok.kind(), Tok.span(), Info));
                    }
                    else
                    {
                        Out.push_back(Tok);
                    }
                }
                return Out;
            }

            std::expected<std::vector<sema::AppliedAttribute>, sema::ModuleLoadError> importAppliedAttributes(CrossSessionIdentityMap& Self, const CheckedPackage& OriginSnap, std::span<const sema::AppliedAttribute> SrcAttrs, sema::InstantiatedDeclKey Target)
            {
                std::vector<sema::AppliedAttribute> MappedAttrs;
                MappedAttrs.reserve(SrcAttrs.size());
                for (const auto& Attr : SrcAttrs)
                {
                    sema::AppliedAttribute Copy = Attr;
                    Copy.Target = Target;
                    if (Attr.AttrDefId.valid())
                    {
                        INK_TRY_ASSIGN(Copy.AttrDefId, Self.importDecl(OriginSnap, Attr.AttrDefId));
                    }
                    if (Attr.AttrInstanceKey != nullptr)
                    {
                        INK_TRY_ASSIGN(Copy.AttrInstanceKey, Self.importMonomorphKey(OriginSnap, Attr.AttrInstanceKey));
                    }
                    std::vector<hir::ConstValId> EvalArgs;
                    EvalArgs.reserve(Attr.EvaluatedArgs.size());
                    for (const hir::ConstValId Cid : Attr.EvaluatedArgs)
                    {
                        INK_TRY_ASSIGN(const auto MappedCid, Self.importConstVal(OriginSnap, Cid));
                        EvalArgs.push_back(MappedCid);
                    }
                    Copy.EvaluatedArgs = Consumer.hirArena().copySlice<hir::ConstValId>(EvalArgs);
                    if (Attr.ReadonlyRecordSlotId != sema::ComptimeValue::InvalidIndex)
                    {
                        INK_TRY_ASSIGN(Copy.ReadonlyRecordSlotId, Self.importAttrRecordSlot(OriginSnap, Attr.ReadonlyRecordSlotId));
                    }
                    if (Attr.MaterializedRuntimeTagVal.valid())
                    {
                        INK_TRY_ASSIGN(Copy.MaterializedRuntimeTagVal, Self.importConstVal(OriginSnap, Attr.MaterializedRuntimeTagVal));
                    }
                    Copy.Source = importSource(OriginSnap, Attr.Source);
                    MappedAttrs.push_back(Copy);
                }
                return MappedAttrs;
            }

            std::expected<void, sema::ModuleLoadError> hydrateAttributes(CrossSessionIdentityMap& Self, const CheckedPackage& OriginSnap, sema::InstantiatedDeclKey Origin, sema::InstantiatedDeclKey Target)
            {
                const auto& UpSess = OriginSnap.session();
                const auto* Attrs = UpSess.findInstantiatedAttrs(Origin.Def, Origin.Instance);
                if (Origin.Instance && !Attrs)
                {
                    return {};
                }
                const auto* Summary = Attrs ? Attrs->DecodedAttrs : UpSess.findDecodedHeaderAttrs(Origin.Def);
                const auto Applied = Attrs ? Attrs->AppliedAttrs : UpSess.findLoadedDeclHeader(Origin.Def)->AppliedAttrs;
                const sema::DeclAttrSummary* Stored = nullptr;
                if (Summary)
                {
                    auto Copy = *Summary;
                    if (Summary->ExplicitEnumTagType.valid())
                    {
                        INK_TRY_ASSIGN(Copy.ExplicitEnumTagType, Self.importType(OriginSnap, Summary->ExplicitEnumTagType));
                    }
                    Stored = Consumer.storeDeclAttrSummary(std::move(Copy));
                }
                INK_TRY_ASSIGN(auto Mapped, importAppliedAttributes(Self, OriginSnap, Applied, Target));
                const auto StoredAttrs = Consumer.hirArena().copySlice<sema::AppliedAttribute>(Mapped);
                if (!Target.Instance)
                {
                    auto* Header = Consumer.getMutableDeclHeader(Target.Def);
                    Header->AppliedAttrs = StoredAttrs;
                    Header->DecodedAttrs = Stored;
                    if (Stored)
                    {
                        Consumer.storeDecodedHeaderAttrs(Target.Def, Stored);
                    }
                }
                if (Attrs || !Applied.empty())
                {
                    Consumer.storeInstantiatedAttrs(Target.Def, Target.Instance, StoredAttrs, Stored);
                }
                return {};
            }

            std::expected<hir::HirOriginId, sema::ModuleLoadError> importHirOrigin(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, hir::HirOriginId Id)
            {
                INK_RETURN_IF(!Id.Index, hir::HirOriginId{});
                const std::pair<std::uint64_t, std::uint64_t> Key{Snap.identity().SnapshotId, Id.Index};
                if (const auto It = HirOriginForward.find(Key); It != HirOriginForward.end())
                {
                    return It->second;
                }
                const auto* Original = Snap.session().findHirOrigin(Id);
                if (!Original || (Original->Parent && Original->Parent->Index >= Id.Index))
                {
                    return std::unexpected(sema::ModuleLoadError{sema::ModuleLoadErrorKind::InvalidRecordPayload, "invalid HIR origin chain"});
                }
                auto Copy = *Original;
                Copy.Source = importSource(Snap, Original->Source);
                if (Original->OriginModule.valid())
                {
                    INK_TRY_ASSIGN(Copy.OriginModule, resolveConsumerModuleForOrigin(Snap, Original->OriginModule));
                }
                if (Original->KeywordOriginModule.valid())
                {
                    INK_TRY_ASSIGN(Copy.KeywordOriginModule, resolveConsumerModuleForOrigin(Snap, Original->KeywordOriginModule));
                }
                INK_TRY_ASSIGN(Copy.Hygiene, Self.importHygiene(Snap, Original->Hygiene));
                if (Original->Parent)
                {
                    INK_TRY_ASSIGN(Copy.Parent, importHirOrigin(Self, Snap, *Original->Parent));
                }
                const auto Imported = Consumer.registerHirOrigin(Copy);
                HirOriginForward.emplace(Key, Imported);
                return Imported;
            }

            std::expected<const sema::StaticValidationItem*, sema::ModuleLoadError> importValidation(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const sema::StaticValidationItem& Up, sema::ScopeId Scope, const sema::ExpandedDeclPosition* Position)
            {
                auto Copy = Up;
                Copy.Source = importSource(Snap, Up.Source);
                if (Up.TargetDeclDef.valid())
                {
                    INK_TRY_ASSIGN(Copy.TargetDeclDef, Self.importDecl(Snap, Up.TargetDeclDef));
                }
                Copy.LexicalScope = Scope;
                INK_TRY_ASSIGN(Copy.Hygiene, Self.importHygiene(Snap, Up.Hygiene));
                INK_TRY_ASSIGN(Copy.ExpansionChain, remapExpansionChain(Snap, Up.ExpansionChain));
                Copy.Position = Position;
                return Consumer.allocateValidationItem(std::move(Copy));
            }

            std::expected<void, sema::ModuleLoadError> importPositions(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const sema::ExpandedContainer& Up, sema::ExpandedContainer& Copy)
            {
                const auto* Host = Consumer.findLoadedDeclHeader(Copy.ContainerDef);
                const auto* Parent = Host && Host->Kind != sema::SemDeclKind::Module ? &Host->Position : nullptr;
                for (const auto& Pos : Up.DeclarationPositions)
                {
                    Copy.DeclarationPositions.push_back({Parent, Pos.ExpandedOrder});
                }
                for (const auto* Item : Up.ValidationItems)
                {
                    const auto* Position = Item->Position ? Consumer.allocateDeclPosition({Parent, Item->Position->ExpandedOrder}) : nullptr;
                    INK_TRY_ASSIGN(const auto* Mapped, importValidation(Self, Snap, *Item, Copy.ContainerScope, Position));
                    Copy.ValidationItems.push_back(Mapped);
                }
                return {};
            }

            sema::ScopeId moduleFallbackScope(std::uint64_t SnapshotId, sema::ModuleId UpstreamMod, sema::ModuleId ConsumerMod, hir::DefId ConsumerOwnerDef)
            {
                const std::pair<std::uint64_t, std::uint64_t> Key{SnapshotId, UpstreamMod.Index};
                if (const auto It = ModuleScopeMap.find(Key); It != ModuleScopeMap.end())
                {
                    return It->second;
                }
                const sema::ScopeId Prelude = Consumer.nameResolver().createScope({}, ConsumerMod, sema::ScopeKind::Prelude);
                const sema::ScopeId Root = Consumer.nameResolver().createScope(Prelude, ConsumerMod, sema::ScopeKind::ModuleRoot, ConsumerOwnerDef);
                ModuleScopeMap.emplace(Key, Root);
                return Root;
            }

            std::expected<sema::ModuleId, sema::ModuleLoadError> resolveConsumerModuleForOrigin(const CheckedPackage& OriginSnap, sema::ModuleId OriginMod) const
            {
                const auto It = ModuleMap.find({OriginSnap.identity().SnapshotId, OriginMod.Index});
                if (It != ModuleMap.end())
                {
                    return It->second;
                }
                if (const sema::ModuleInterface* Mod = OriginSnap.session().getModule(OriginMod))
                {
                    if (const auto ByPath = Consumer.findModuleByPath(Mod->canonicalPath()))
                    {
                        return *ByPath;
                    }
                }
                return std::unexpected(makeMissingOriginError(OriginSnap.identity().SnapshotId, "module"));
            }

            std::expected<std::span<const sema::ExpansionPoint>, sema::ModuleLoadError> remapExpansionChain(const CheckedPackage& OriginSnap, std::span<const sema::ExpansionPoint> Chain)
            {
                INK_RETURN_IF(Chain.empty(), std::span<const sema::ExpansionPoint>{});
                std::vector<sema::ExpansionPoint> Out;
                Out.reserve(Chain.size());
                for (const auto& Pt : Chain)
                {
                    sema::ExpansionPoint Copy = Pt;
                    if (Pt.OriginModule.valid())
                    {
                        if (const auto Mapped = resolveConsumerModuleForOrigin(OriginSnap, Pt.OriginModule))
                        {
                            Copy.OriginModule = *Mapped;
                        }
                    }
                    Out.push_back(Copy);
                }
                return Consumer.hirArena().copySlice<sema::ExpansionPoint>(Out);
            }

            std::expected<hir::ResolvedMethodRef, sema::ModuleLoadError> remapMethodRef(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::ResolvedMethodRef& Ref)
            {
                hir::ResolvedMethodRef Out = Ref;
                if (Ref.MethodDef.valid())
                {
                    INK_TRY_ASSIGN(Out.MethodDef, Self.importDecl(Snap, Ref.MethodDef));
                }
                if (Ref.InstanceKey != nullptr)
                {
                    INK_TRY_ASSIGN(Out.InstanceKey, Self.importMonomorphKey(Snap, Ref.InstanceKey));
                }
                return Out;
            }

            std::expected<sema::ComptimeValue, sema::ModuleLoadError> remapComptimeValue(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const sema::ComptimeValue& Val);
            std::expected<sema::ConstPtrVal, sema::ModuleLoadError> remapConstPtr(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const sema::ConstPtrVal& Ptr);
            std::expected<void, sema::ModuleLoadError> hydrateDeclDetails(CrossSessionIdentityMap& Self, const CheckedPackage& OriginSnap, hir::DefId OriginDef, hir::DefId ConsumerDef);
            std::expected<void, sema::ModuleLoadError> hydrateNominalTypeRecords(CrossSessionIdentityMap& Self, const CheckedPackage& OriginSnap, hir::TypeId OriginType, hir::TypeId ConsumerType);
            std::expected<const hir::HirExpr*, sema::ModuleLoadError> cloneExpr(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::HirExpr* Expr, std::unordered_map<const hir::HirExpr*, const hir::HirExpr*>& ExprMap);
            std::expected<const hir::HirStmt*, sema::ModuleLoadError> cloneStmt(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::HirStmt* Stmt, std::unordered_map<const hir::HirExpr*, const hir::HirExpr*>& ExprMap);
            std::expected<hir::ConstructPlan, sema::ModuleLoadError> cloneConstructPlan(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::ConstructPlan& Plan);
            std::expected<hir::AssignmentUpdate, sema::ModuleLoadError> cloneAssignUpdate(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::AssignmentUpdate& Update);
    };

    CrossSessionIdentityMap::CrossSessionIdentityMap(sema::SemaSession& ConsumerSession)
        : State(std::make_unique<ImplState>(ConsumerSession))
    {
    }

    CrossSessionIdentityMap::~CrossSessionIdentityMap() = default;

    std::shared_ptr<const CheckedPackage> CrossSessionIdentityMap::findMountedSnapshot(std::uint64_t SnapshotId) const noexcept
    {
        const auto It = State->MountedSnapshots.find(SnapshotId);
        INK_RETURN_IF(It == State->MountedSnapshots.end(), nullptr);
        return It->second;
    }

    std::optional<sema::ModuleId> CrossSessionIdentityMap::findConsumerModule(std::uint64_t SnapshotId, sema::ModuleId UpstreamMod) const noexcept
    {
        const auto It = State->ModuleMap.find({SnapshotId, UpstreamMod.Index});
        INK_RETURN_IF(It == State->ModuleMap.end(), std::nullopt);
        return It->second;
    }

    void CrossSessionIdentityMap::syncMountedBindings(const CheckedPackage& Snapshot)
    {
        auto& ConsumerSession = State->Consumer;
        const auto& UpSess = Snapshot.session();
        const auto SnapId = Snapshot.identity().SnapshotId;
        const auto CloneNsTree = [&](const auto& SelfFn, sema::ModuleId ConsMod, const sema::NamespaceTreeNode& Node, std::vector<core::Name>& Prefix) -> void
        {
            if (Node.BoundModule.has_value() && !Prefix.empty())
            {
                if (const auto* UpTarget = UpSess.getModule(*Node.BoundModule))
                {
                    if (const auto ConsTarget = ConsumerSession.findModuleByPath(UpTarget->canonicalPath()))
                    {
                        if (Node.IsAlias && Prefix.size() == 1U)
                        {
                            static_cast<void>(ConsumerSession.nameResolver().bindModuleAlias(ConsMod, Prefix.front(), *ConsTarget, {}, {}));
                        }
                        else
                        {
                            static_cast<void>(ConsumerSession.nameResolver().bindNamespacePath(ConsMod, Prefix, *ConsTarget, {}, {}));
                        }
                    }
                }
            }
            for (const auto& [Seg, Child] : Node.Children)
            {
                if (Child == nullptr)
                {
                    continue;
                }
                Prefix.push_back(Seg);
                SelfFn(SelfFn, ConsMod, *Child, Prefix);
                Prefix.pop_back();
            }
        };
        for (const auto& Path : Snapshot.modulePaths())
        {
            const auto UpModId = *UpSess.findModuleByPath(Path);
            const auto ConsMod = findConsumerModule(SnapId, UpModId);
            if (!ConsMod.has_value())
            {
                continue;
            }
            if (const auto* Tree = UpSess.nameResolver().moduleNamespaceTree(UpModId))
            {
                std::vector<core::Name> Prefix;
                CloneNsTree(CloneNsTree, *ConsMod, *Tree, Prefix);
            }
            for (const sema::ModuleId UpAct : UpSess.extendRegistry().activatedSourcesOf(UpModId))
            {
                if (const auto* UpActMod = UpSess.getModule(UpAct))
                {
                    if (const auto ConsAct = ConsumerSession.findModuleByPath(UpActMod->canonicalPath()))
                    {
                        ConsumerSession.extendRegistry().activateModuleExtensions(*ConsMod, *ConsAct);
                    }
                }
            }
        }
    }

    std::expected<sema::HygieneId, sema::ModuleLoadError> CrossSessionIdentityMap::importHygiene(const CheckedPackage& SourceSnapshot, sema::HygieneId UpstreamHygiene)
    {
        if (!UpstreamHygiene.valid())
        {
            return sema::HygieneId{};
        }
        const auto& Origins = SourceSnapshot.frozenOrigins().HygieneOrigins;
        if (const auto It = Origins.find(UpstreamHygiene); It != Origins.end())
        {
            const auto& Origin = It->second;
            const auto Owner = findMountedSnapshot(Origin.OriginSnapshotId);
            INK_RETURN_UNEXPECTED_IF(Owner == nullptr, makeMissingOriginError(Origin.OriginSnapshotId, "hygiene"));
            return importHygiene(*Owner, sema::HygieneId{Origin.PrimaryIndex});
        }
        const std::uint64_t SnapId = SourceSnapshot.identity().SnapshotId;
        const std::pair<std::uint64_t, std::uint64_t> CacheKey{SnapId, UpstreamHygiene.Index};
        if (const auto It = State->HygieneForward.find(CacheKey); It != State->HygieneForward.end())
        {
            return It->second;
        }

        const auto& UpTable = SourceSnapshot.session().hygieneTable();
        const sema::HygieneEntry& Entry = UpTable.get(UpstreamHygiene);
        sema::ModuleId ConsumerOriginMod;
        if (Entry.OriginModule.valid())
        {
            if (const auto Mapped = State->resolveConsumerModuleForOrigin(SourceSnapshot, Entry.OriginModule))
            {
                ConsumerOriginMod = *Mapped;
            }
        }

        const std::vector<sema::HygieneMark> UpMarks = UpTable.marksOf(UpstreamHygiene);
        std::vector<sema::HygieneMark> MappedMarks;
        MappedMarks.reserve(UpMarks.size());

        std::optional<std::uint32_t> UpRootScopeMark;
        if (Entry.OriginModule.valid())
        {
            const sema::HygieneId UpRoot = UpTable.findRootHygieneForModule(Entry.OriginModule);
            const auto UpRootMarks = UpRoot.valid() ? UpTable.marksOf(UpRoot) : std::vector<sema::HygieneMark>{};
            if (!UpRootMarks.empty() && !UpRootMarks.front().IsExpansionMark)
            {
                UpRootScopeMark = UpRootMarks.front().MarkValue;
            }
        }
        std::optional<std::uint32_t> ConsumerRootScopeMark;
        if (ConsumerOriginMod.valid())
        {
            const sema::HygieneId ConsRoot = State->Consumer.hygieneTable().rootHygieneForModule(ConsumerOriginMod);
            const auto ConsRootMarks = State->Consumer.hygieneTable().marksOf(ConsRoot);
            if (!ConsRootMarks.empty() && !ConsRootMarks.front().IsExpansionMark)
            {
                ConsumerRootScopeMark = ConsRootMarks.front().MarkValue;
            }
        }

        const auto MapScopeMark = [&](std::uint32_t Mark) -> std::uint32_t
        {
            if (UpRootScopeMark && ConsumerRootScopeMark && Mark == *UpRootScopeMark)
            {
                return *ConsumerRootScopeMark;
            }
            const std::pair<std::uint64_t, std::uint64_t> MK{SnapId, Mark};
            if (const auto It = State->ScopeMarkMap.find(MK); It != State->ScopeMarkMap.end())
            {
                return It->second;
            }
            const std::uint32_t Fresh = State->Consumer.hygieneTable().allocateScopeMark();
            State->ScopeMarkMap.emplace(MK, Fresh);
            return Fresh;
        };

        const auto MapExpansionMark = [&](std::uint32_t Mark) -> std::uint32_t
        {
            if (Mark == 0U)
            {
                return 0U;
            }
            const std::pair<std::uint64_t, std::uint64_t> MK{SnapId, Mark};
            if (const auto It = State->ExpansionMarkMap.find(MK); It != State->ExpansionMarkMap.end())
            {
                return It->second;
            }
            const std::uint32_t Fresh = State->Consumer.hygieneTable().allocateExpansionMark();
            State->ExpansionMarkMap.emplace(MK, Fresh);
            return Fresh;
        };

        for (const auto& Mark : UpMarks)
        {
            MappedMarks.push_back(sema::HygieneMark{Mark.IsExpansionMark, Mark.IsExpansionMark ? MapExpansionMark(Mark.MarkValue) : MapScopeMark(Mark.MarkValue)});
        }
        const std::uint32_t MappedLastExp = MapExpansionMark(Entry.LastExpansionMark);
        const sema::HygieneId Result = State->Consumer.hygieneTable().intern(ConsumerOriginMod, MappedMarks, Entry.IsCallSite, MappedLastExp);
        State->HygieneForward.emplace(CacheKey, Result);
        State->HygieneReverse.emplace(Result, SnapshotOriginRef{SnapId, SnapshotOriginKind::HygieneEntry, UpstreamHygiene.Index, 0U});
        return Result;
    }

    std::expected<std::uint32_t, sema::ModuleLoadError> CrossSessionIdentityMap::importReadonlyBytes(const CheckedPackage& SourceSnapshot, std::uint32_t UpstreamBlobId)
    {
        const SnapshotOriginRef OrigRef = SourceSnapshot.frozenOrigins().originOfReadonlyBytes(UpstreamBlobId);
        if (const auto It = State->ReadonlyBytesForward.find(OrigRef); It != State->ReadonlyBytesForward.end())
        {
            return It->second;
        }
        const auto OriginSnap = findMountedSnapshot(OrigRef.OriginSnapshotId);
        INK_RETURN_UNEXPECTED_IF(OriginSnap == nullptr, makeMissingOriginError(OrigRef.OriginSnapshotId, "readonly bytes"));
        const auto Span = OriginSnap->session().constValPool().getReadonlyBytes(OrigRef.PrimaryIndex);
        const std::uint32_t NewId = State->Consumer.constValPool().internReadonlyBytes(std::vector<std::uint8_t>(Span.begin(), Span.end()));
        State->ReadonlyBytesForward.emplace(OrigRef, NewId);
        State->ReadonlyBytesReverse.emplace(NewId, OrigRef);
        return NewId;
    }

    std::expected<std::uint32_t, sema::ModuleLoadError> CrossSessionIdentityMap::importReadonlySlot(const CheckedPackage& SourceSnapshot, std::uint32_t UpstreamSlotId)
    {
        const SnapshotOriginRef OrigRef = SourceSnapshot.frozenOrigins().originOfReadonlySlot(UpstreamSlotId);
        if (const auto It = State->ReadonlySlotForward.find(OrigRef); It != State->ReadonlySlotForward.end())
        {
            return It->second;
        }
        const auto OriginSnap = findMountedSnapshot(OrigRef.OriginSnapshotId);
        INK_RETURN_UNEXPECTED_IF(OriginSnap == nullptr, makeMissingOriginError(OrigRef.OriginSnapshotId, "readonly slot"));
        const auto& UpSlot = OriginSnap->session().constValPool().getReadonlySlot(OrigRef.PrimaryIndex);
        sema::ComptimeReadonlySlot Copy;
        if (UpSlot.ElementType.valid())
        {
            INK_TRY_ASSIGN(Copy.ElementType, importType(*OriginSnap, UpSlot.ElementType));
        }
        Copy.Elements.reserve(UpSlot.Elements.size());
        for (const auto& Elem : UpSlot.Elements)
        {
            INK_TRY_ASSIGN(auto MappedElem, State->remapComptimeValue(*this, *OriginSnap, Elem));
            Copy.Elements.push_back(std::move(MappedElem));
        }
        Copy.PackedElements = UpSlot.PackedElements;
        Copy.LogicalLength = UpSlot.LogicalLength;
        Copy.OriginalAllocId = UpSlot.OriginalAllocId;
        const std::uint32_t NewId = State->Consumer.constValPool().internReadonlySlot(std::move(Copy));
        State->ReadonlySlotForward.emplace(OrigRef, NewId);
        State->ReadonlySlotReverse.emplace(NewId, OrigRef);
        return NewId;
    }

    std::expected<std::uint32_t, sema::ModuleLoadError> CrossSessionIdentityMap::importAttrRecordSlot(const CheckedPackage& SourceSnapshot, std::uint32_t UpstreamSlotId)
    {
        const SnapshotOriginRef OrigRef = SourceSnapshot.frozenOrigins().originOfAttrRecordSlot(UpstreamSlotId);
        if (const auto It = State->AttrRecordSlotForward.find(OrigRef); It != State->AttrRecordSlotForward.end())
        {
            return It->second;
        }
        const auto OriginSnap = findMountedSnapshot(OrigRef.OriginSnapshotId);
        INK_RETURN_UNEXPECTED_IF(OriginSnap == nullptr, makeMissingOriginError(OrigRef.OriginSnapshotId, "attribute record slot"));
        if (OrigRef.PrimaryIndex >= OriginSnap->session().constValPool().attrRecordSlotCount())
        {
            sema::ModuleLoadError Err;
            Err.Kind = sema::ModuleLoadErrorKind::InvalidRecordPayload;
            Err.Message = "attribute record slot #" + std::to_string(OrigRef.PrimaryIndex) + " out of range (count=" + std::to_string(OriginSnap->session().constValPool().attrRecordSlotCount()) + ") in snapshot #" + std::to_string(OrigRef.OriginSnapshotId) + " (" + std::string(OriginSnap->packageName()) + ") from source snapshot #" + std::to_string(SourceSnapshot.identity().SnapshotId) + " (" + std::string(SourceSnapshot.packageName()) + ") upstream slot=" + std::to_string(UpstreamSlotId);
            return std::unexpected(std::move(Err));
        }
        const auto& UpVal = OriginSnap->session().constValPool().getAttrRecordSlot(OrigRef.PrimaryIndex);
        INK_TRY_ASSIGN(auto MappedVal, State->remapComptimeValue(*this, *OriginSnap, UpVal));
        const std::uint32_t NewId = State->Consumer.constValPool().allocateAttrRecordSlot(std::move(MappedVal));
        State->AttrRecordSlotForward.emplace(OrigRef, NewId);
        State->AttrRecordSlotReverse.emplace(NewId, OrigRef);
        return NewId;
    }

    std::expected<sema::CodeFragmentId, sema::ModuleLoadError> CrossSessionIdentityMap::importCodeFragment(const CheckedPackage& SourceSnapshot, sema::CodeFragmentId UpstreamFragmentId)
    {
        if (!UpstreamFragmentId.valid())
        {
            return sema::CodeFragmentId{};
        }
        const SnapshotOriginRef OrigRef = SourceSnapshot.frozenOrigins().originOfCodeFragment(UpstreamFragmentId);
        if (const auto It = State->CodeFragmentForward.find(OrigRef); It != State->CodeFragmentForward.end())
        {
            return It->second;
        }
        const auto OriginSnap = findMountedSnapshot(OrigRef.OriginSnapshotId);
        INK_RETURN_UNEXPECTED_IF(OriginSnap == nullptr, makeMissingOriginError(OrigRef.OriginSnapshotId, "code fragment"));
        const sema::CodeFragmentId OriginFragId{OrigRef.PrimaryIndex};
        const sema::CodeFragmentRecord* UpFrag = OriginSnap->session().findCodeFragment(OriginFragId);
        if (UpFrag == nullptr)
        {
            sema::ModuleLoadError Err;
            Err.Kind = sema::ModuleLoadErrorKind::InvalidRecordPayload;
            Err.Message = "missing code fragment #" + std::to_string(OrigRef.PrimaryIndex);
            return std::unexpected(std::move(Err));
        }

        // Reserve target fragment first per arch-workspace-check-identity so nested self-references bind cleanly.
        const sema::CodeFragmentId NewId = State->Consumer.reserveCodeFragment(std::nullopt);
        const std::uint32_t NewPrimaryOwner = State->Consumer.substitutionOwner(NewId);
        State->CodeFragmentForward.emplace(OrigRef, NewId);
        State->CodeFragmentReverse.emplace(NewId, OrigRef);

        sema::CodeFragmentRecord Copy;
        Copy.Id = NewId;
        Copy.SlotKind = UpFrag->SlotKind;
        Copy.SpecialKind = UpFrag->SpecialKind;
        Copy.IsWherePackExpansion = UpFrag->IsWherePackExpansion;
        Copy.WherePackTokenOrdinal = UpFrag->WherePackTokenOrdinal;
        if (UpFrag->WherePackSource.valid())
        {
            Copy.WherePackSource = State->importSource(*OriginSnap, UpFrag->WherePackSource);
        }
        Copy.WherePackSpan = UpFrag->WherePackSpan;
        if (UpFrag->BoundWrapTargetDef.valid())
        {
            INK_TRY_ASSIGN(Copy.BoundWrapTargetDef, importDecl(*OriginSnap, UpFrag->BoundWrapTargetDef));
        }
        Copy.WrapParamIndex = UpFrag->WrapParamIndex;
        Copy.WrapParamName = UpFrag->WrapParamName;
        Copy.WrapParamIsForward = UpFrag->WrapParamIsForward;
        Copy.PrimarySubstitutionOwner = NewPrimaryOwner;
        if (UpFrag->OriginModule.valid())
        {
            INK_TRY_ASSIGN(Copy.OriginModule, State->resolveConsumerModuleForOrigin(*OriginSnap, UpFrag->OriginModule));
        }
        Copy.Source = State->importSource(*OriginSnap, UpFrag->Source);
        Copy.Span = UpFrag->Span;
        INK_TRY_ASSIGN(Copy.DefinitionHygiene, importHygiene(*OriginSnap, UpFrag->DefinitionHygiene));
        Copy.Substitutions.reserve(UpFrag->Substitutions.size());
        for (const auto& SubSlot : UpFrag->Substitutions)
        {
            sema::CodeSubstitutionSlot SC = SubSlot;
            if (SubSlot.PayloadType.valid())
            {
                INK_TRY_ASSIGN(SC.PayloadType, importType(*OriginSnap, SubSlot.PayloadType));
            }
            if (SubSlot.CapturedPayload.valid())
            {
                INK_TRY_ASSIGN(SC.CapturedPayload, importConstVal(*OriginSnap, SubSlot.CapturedPayload));
            }
            Copy.Substitutions.push_back(std::move(SC));
        }
        INK_TRY_ASSIGN(Copy.Tokens, State->importQuoteTokens(*this, *OriginSnap, UpFrag->Tokens));
        if (!State->Consumer.finishCodeFragment(NewId, std::move(Copy)))
        {
            return std::unexpected(sema::ModuleLoadError{sema::ModuleLoadErrorKind::InvalidRecordPayload, "cannot finalize quote fragment"});
        }
        return NewId;
    }

    std::expected<sema::StageViewId, sema::ModuleLoadError> CrossSessionIdentityMap::importStageView(const CheckedPackage& SourceSnapshot, sema::StageViewId UpstreamViewId)
    {
        if (!UpstreamViewId.valid())
        {
            return sema::StageViewId{};
        }
        const SnapshotOriginRef OrigRef = SourceSnapshot.frozenOrigins().originOfStageView(UpstreamViewId);
        if (const auto It = State->StageViewForward.find(OrigRef); It != State->StageViewForward.end())
        {
            return It->second;
        }
        const auto OriginSnap = findMountedSnapshot(OrigRef.OriginSnapshotId);
        INK_RETURN_UNEXPECTED_IF(OriginSnap == nullptr, makeMissingOriginError(OrigRef.OriginSnapshotId, "stage view"));
        const sema::StageViewRecord* UpView = OriginSnap->session().findStageView(sema::StageViewId{OrigRef.PrimaryIndex});
        if (UpView == nullptr)
        {
            sema::ModuleLoadError Err;
            Err.Kind = sema::ModuleLoadErrorKind::InvalidRecordPayload;
            Err.Message = "missing stage view #" + std::to_string(OrigRef.PrimaryIndex);
            return std::unexpected(std::move(Err));
        }

        sema::StageViewRecord Copy;
        if (UpView->TargetDecl.valid())
        {
            INK_TRY_ASSIGN(Copy.TargetDecl, importDecl(*OriginSnap, UpView->TargetDecl));
        }
        if (UpView->InstanceKey != nullptr)
        {
            INK_TRY_ASSIGN(Copy.InstanceKey, importMonomorphKey(*OriginSnap, UpView->InstanceKey));
        }
        Copy.IsFrozen = UpView->IsFrozen;
        Copy.SnapshotFields.reserve(UpView->SnapshotFields.size());
        for (const hir::DefId FDef : UpView->SnapshotFields)
        {
            INK_TRY_ASSIGN(const auto MappedF, importDecl(*OriginSnap, FDef));
            Copy.SnapshotFields.push_back(MappedF);
        }
        Copy.SnapshotMethods.reserve(UpView->SnapshotMethods.size());
        for (const hir::DefId MDef : UpView->SnapshotMethods)
        {
            INK_TRY_ASSIGN(const auto MappedM, importDecl(*OriginSnap, MDef));
            Copy.SnapshotMethods.push_back(MappedM);
        }
        Copy.SnapshotVariants.reserve(UpView->SnapshotVariants.size());
        for (const hir::DefId VDef : UpView->SnapshotVariants)
        {
            INK_TRY_ASSIGN(const auto MappedV, importDecl(*OriginSnap, VDef));
            Copy.SnapshotVariants.push_back(MappedV);
        }
        Copy.SnapshotBases.reserve(UpView->SnapshotBases.size());
        for (const auto& Base : UpView->SnapshotBases)
        {
            sema::ExpandedBaseItem BC = Base;
            INK_TRY_ASSIGN(BC.Hygiene, importHygiene(*OriginSnap, Base.Hygiene));
            INK_TRY_ASSIGN(BC.ExpansionChain, State->remapExpansionChain(*OriginSnap, Base.ExpansionChain));
            Copy.SnapshotBases.push_back(BC);
        }
        INK_TRY_ASSIGN(Copy.SnapshotAttrs, State->importAppliedAttributes(*this, *OriginSnap, UpView->SnapshotAttrs, {Copy.TargetDecl, Copy.InstanceKey}));
        const sema::StageViewId NewId = State->Consumer.registerStageView(std::move(Copy));
        State->StageViewForward.emplace(OrigRef, NewId);
        State->StageViewReverse.emplace(NewId, OrigRef);
        return NewId;
    }

    std::expected<sema::ConstPtrVal, sema::ModuleLoadError> CrossSessionIdentityMap::ImplState::remapConstPtr(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const sema::ConstPtrVal& Ptr)
    {
        sema::ConstPtrVal Out = Ptr;
        if (Ptr.TargetSymbolDef.valid())
        {
            INK_TRY_ASSIGN(Out.TargetSymbolDef, Self.importDecl(Snap, Ptr.TargetSymbolDef));
        }
        if (Ptr.TargetInstance != nullptr)
        {
            INK_TRY_ASSIGN(Out.TargetInstance, Self.importMonomorphKey(Snap, Ptr.TargetInstance));
        }
        if (Ptr.ClosureEntry.has_value())
        {
            INK_TRY_ASSIGN(Out.ClosureEntry->ClosureType, Self.importType(Snap, Ptr.ClosureEntry->ClosureType));
            INK_TRY_ASSIGN(Out.ClosureEntry->TargetFuncType, Self.importType(Snap, Ptr.ClosureEntry->TargetFuncType));
        }
        if (Ptr.TargetInterfaceType.valid())
        {
            INK_TRY_ASSIGN(Out.TargetInterfaceType, Self.importType(Snap, Ptr.TargetInterfaceType));
        }
        if (Ptr.InterfaceImplType.valid())
        {
            INK_TRY_ASSIGN(Out.InterfaceImplType, Self.importType(Snap, Ptr.InterfaceImplType));
        }
        if (Ptr.StaticClassViewType.valid())
        {
            INK_TRY_ASSIGN(Out.StaticClassViewType, Self.importType(Snap, Ptr.StaticClassViewType));
        }
        switch (Ptr.Origin)
        {
        case sema::PtrOriginKind::ComptimeReadonlyCopy:
        case sema::PtrOriginKind::ReadonlySequence:
        case sema::PtrOriginKind::RetainedStringBytes:
            {
                INK_TRY_ASSIGN(Out.AllocOrBlobId, Self.importReadonlySlot(Snap, Ptr.AllocOrBlobId));
                break;
            }
        case sema::PtrOriginKind::StaticReadonlyBytes:
            {
                INK_TRY_ASSIGN(Out.AllocOrBlobId, Self.importReadonlyBytes(Snap, Ptr.AllocOrBlobId));
                break;
            }
        case sema::PtrOriginKind::AttrRecordSlot:
            {
                INK_TRY_ASSIGN(Out.AllocOrBlobId, Self.importAttrRecordSlot(Snap, Ptr.AllocOrBlobId));
                break;
            }
        default:
            break;
        }
        return Out;
    }

    std::expected<sema::ComptimeValue, sema::ModuleLoadError> CrossSessionIdentityMap::ImplState::remapComptimeValue(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const sema::ComptimeValue& Val)
    {
        sema::ComptimeValue Out = Val;
        if (Val.Type.valid())
        {
            INK_TRY_ASSIGN(Out.Type, Self.importType(Snap, Val.Type));
        }
        if (Val.DynamicClassType.valid())
        {
            INK_TRY_ASSIGN(Out.DynamicClassType, Self.importType(Snap, Val.DynamicClassType));
        }
        if (Val.HiddenStageViewIndex.has_value())
        {
            INK_TRY_ASSIGN(const auto MappedView, Self.importStageView(Snap, sema::StageViewId{*Val.HiddenStageViewIndex}));
            Out.HiddenStageViewIndex = MappedView.Index;
        }
        if (Val.HiddenAttrRecordSlotId != sema::ComptimeValue::InvalidIndex)
        {
            INK_TRY_ASSIGN(Out.HiddenAttrRecordSlotId, Self.importAttrRecordSlot(Snap, Val.HiddenAttrRecordSlotId));
        }
        if (Val.HiddenBoundMemberDef.valid())
        {
            INK_TRY_ASSIGN(Out.HiddenBoundMemberDef, Self.importDecl(Snap, Val.HiddenBoundMemberDef));
        }
        if (Val.HiddenBoundOwnerType.valid())
        {
            INK_TRY_ASSIGN(Out.HiddenBoundOwnerType, Self.importType(Snap, Val.HiddenBoundOwnerType));
        }
        if (Val.HiddenBoundMemberInstance != nullptr)
        {
            INK_TRY_ASSIGN(Out.HiddenBoundMemberInstance, Self.importMonomorphKey(Snap, Val.HiddenBoundMemberInstance));
        }
        switch (Val.Kind)
        {
        case sema::ComptimeValueKind::MetaType:
        case sema::ComptimeValueKind::RuntimeTypeInfoVal:
            {
                INK_TRY_ASSIGN(const auto InnerTy, Self.importType(Snap, Val.metaTypeValue()));
                Out.Payload = InnerTy;
                break;
            }
        case sema::ComptimeValueKind::FuncSym:
            {
                auto Sym = Val.funcSymValue();
                if (Sym.FuncDef.valid())
                {
                    INK_TRY_ASSIGN(Sym.FuncDef, Self.importDecl(Snap, Sym.FuncDef));
                }
                if (Sym.InstanceKey != nullptr)
                {
                    INK_TRY_ASSIGN(Sym.InstanceKey, Self.importMonomorphKey(Snap, Sym.InstanceKey));
                }
                Out.Payload = Sym;
                break;
            }
        case sema::ComptimeValueKind::ClosureEntry:
            {
                auto Entry = Val.closureEntryValue();
                INK_TRY_ASSIGN(Entry.ClosureType, Self.importType(Snap, Entry.ClosureType));
                INK_TRY_ASSIGN(Entry.TargetFuncType, Self.importType(Snap, Entry.TargetFuncType));
                Out.Payload = Entry;
                break;
            }
        case sema::ComptimeValueKind::StaticGlobalAddr:
            {
                auto Addr = Val.globalAddrValue();
                if (Addr.GlobalDef.valid())
                {
                    INK_TRY_ASSIGN(Addr.GlobalDef, Self.importDecl(Snap, Addr.GlobalDef));
                }
                if (Addr.HostInstance != nullptr)
                {
                    INK_TRY_ASSIGN(Addr.HostInstance, Self.importMonomorphKey(Snap, Addr.HostInstance));
                }
                Out.Payload = Addr;
                break;
            }
        case sema::ComptimeValueKind::StaticGlobalSlice:
            {
                auto Slice = Val.globalSliceValue();
                if (Slice.GlobalDef.valid())
                {
                    INK_TRY_ASSIGN(Slice.GlobalDef, Self.importDecl(Snap, Slice.GlobalDef));
                }
                if (Slice.HostInstance != nullptr)
                {
                    INK_TRY_ASSIGN(Slice.HostInstance, Self.importMonomorphKey(Snap, Slice.HostInstance));
                }
                Out.Payload = Slice;
                break;
            }
        case sema::ComptimeValueKind::String:
            {
                if (Val.BlobOrFragmentId != sema::ComptimeValue::InvalidIndex)
                {
                    INK_TRY_ASSIGN(Out.BlobOrFragmentId, Self.importReadonlyBytes(Snap, Val.BlobOrFragmentId));
                }
                break;
            }
        case sema::ComptimeValueKind::Pointer:
        case sema::ComptimeValueKind::SliceView:
        case sema::ComptimeValueKind::FuncValue:
            {
                INK_TRY_ASSIGN(Out.PtrPayload, remapConstPtr(Self, Snap, Val.PtrPayload));
                if (Val.Kind == sema::ComptimeValueKind::FuncValue)
                {
                    INK_TRY_ASSIGN(Out.ClosureEnvPtr, remapConstPtr(Self, Snap, Val.ClosureEnvPtr));
                    if (Val.InlineClosureEnv != nullptr)
                    {
                        INK_TRY_ASSIGN(auto MappedEnv, remapComptimeValue(Self, Snap, *Val.InlineClosureEnv));
                        Out.InlineClosureEnv = std::make_shared<sema::ComptimeValue>(std::move(MappedEnv));
                    }
                }
                break;
            }
        case sema::ComptimeValueKind::CodeFragment:
            {
                if (Val.BlobOrFragmentId != sema::ComptimeValue::InvalidIndex)
                {
                    INK_TRY_ASSIGN(const auto MappedFrag, Self.importCodeFragment(Snap, sema::CodeFragmentId{Val.BlobOrFragmentId}));
                    Out.BlobOrFragmentId = MappedFrag.Index;
                }
                break;
            }
        case sema::ComptimeValueKind::AttrInfoHandle:
            {
                if (Val.BlobOrFragmentId != sema::ComptimeValue::InvalidIndex)
                {
                    INK_TRY_ASSIGN(Out.BlobOrFragmentId, Self.importAttrRecordSlot(Snap, Val.BlobOrFragmentId));
                }
                break;
            }
        case sema::ComptimeValueKind::Aggregate:
        case sema::ComptimeValueKind::Union:
            {
                Out.Elements.clear();
                Out.Elements.reserve(Val.Elements.size());
                for (const auto& Elem : Val.Elements)
                {
                    INK_TRY_ASSIGN(auto MappedElem, remapComptimeValue(Self, Snap, Elem));
                    Out.Elements.push_back(std::move(MappedElem));
                }
                break;
            }
        default:
            break;
        }
        return Out;
    }

    std::expected<hir::ConstValId, sema::ModuleLoadError> CrossSessionIdentityMap::importConstVal(const CheckedPackage& SourceSnapshot, hir::ConstValId UpstreamConstId)
    {
        if (!UpstreamConstId.valid())
        {
            return hir::ConstValId{};
        }
        const ConstCacheKey Key{SourceSnapshot.identity().SnapshotId, UpstreamConstId};
        if (const auto It = State->ConstValForward.find(Key); It != State->ConstValForward.end())
        {
            return It->second;
        }
        const auto& UpVal = SourceSnapshot.session().constValPool().get(UpstreamConstId);
        INK_TRY_ASSIGN(auto MappedVal, State->remapComptimeValue(*this, SourceSnapshot, UpVal));
        const hir::ConstValId NewId = State->Consumer.constValPool().intern(std::move(MappedVal));
        State->ConstValForward.emplace(Key, NewId);
        return NewId;
    }

    std::expected<const hir::MonomorphKey*, sema::ModuleLoadError> CrossSessionIdentityMap::importMonomorphKey(const CheckedPackage& SourceSnapshot, const hir::MonomorphKey* UpstreamKey)
    {
        if (UpstreamKey == nullptr)
        {
            return nullptr;
        }
        const MonomorphCacheKey CacheKey{SourceSnapshot.identity().SnapshotId, UpstreamKey};
        if (const auto It = State->MonomorphForward.find(CacheKey); It != State->MonomorphForward.end())
        {
            return It->second;
        }
        hir::MonomorphKey Raw;
        if (UpstreamKey->ParentInstance != nullptr)
        {
            INK_TRY_ASSIGN(Raw.ParentInstance, importMonomorphKey(SourceSnapshot, UpstreamKey->ParentInstance));
        }
        INK_TRY_ASSIGN(Raw.TemplateDef, importDecl(SourceSnapshot, UpstreamKey->TemplateDef));
        const auto MapArg = [&](const auto& SelfFn, const hir::GenericArg& Arg) -> std::expected<hir::GenericArg, sema::ModuleLoadError>
        {
            if (Arg.isType())
            {
                INK_TRY_ASSIGN(const auto Ty, importType(SourceSnapshot, Arg.typeArg()));
                return hir::GenericArg::makeType(Ty);
            }
            if (Arg.isValue())
            {
                INK_TRY_ASSIGN(const auto ValTy, importType(SourceSnapshot, Arg.valueType()));
                INK_TRY_ASSIGN(const auto ValId, importConstVal(SourceSnapshot, Arg.valueArg()));
                return hir::GenericArg::makeValue(ValTy, ValId);
            }
            std::vector<hir::GenericArg> Pack;
            Pack.reserve(Arg.packElements().size());
            for (const auto& Elem : Arg.packElements())
            {
                INK_TRY_ASSIGN(const auto MappedElem, SelfFn(SelfFn, Elem));
                Pack.push_back(MappedElem);
            }
            return hir::GenericArg::makePack(State->Consumer.hirArena().copySlice<hir::GenericArg>(Pack));
        };
        std::vector<hir::GenericArg> MappedArgs;
        MappedArgs.reserve(UpstreamKey->CanonicalArgs.size());
        for (const auto& Arg : UpstreamKey->CanonicalArgs)
        {
            INK_TRY_ASSIGN(const auto Mapped, MapArg(MapArg, Arg));
            MappedArgs.push_back(Mapped);
        }
        Raw.CanonicalArgs = MappedArgs;
        Raw.ForwardModes = UpstreamKey->ForwardModes;
        const hir::MonomorphKey* Interned = State->Consumer.internMonomorphKey(Raw);
        State->MonomorphForward.emplace(CacheKey, Interned);
        return Interned;
    }

    std::expected<void, sema::ModuleLoadError> CrossSessionIdentityMap::ImplState::hydrateNominalTypeRecords(CrossSessionIdentityMap& Self, const CheckedPackage& OriginSnap, hir::TypeId OriginType, hir::TypeId ConsumerType)
    {
        if (!HydratedNominalTypes.insert(ConsumerType).second)
        {
            return {};
        }
        sema::SemaSession::MetadataHydrationGuard HydrationGuard(Consumer);
        // Hydrate instantiated nominal container, substitution scope chain, and instance-scoped member details.
        const auto& UpSemType = OriginSnap.session().typeTable().get(OriginType);
        const auto& ConsSemType = Consumer.typeTable().get(ConsumerType);
        if (UpSemType.Kind == hir::SemTypeKind::NominalInstance && UpSemType.NominalDef.valid() && UpSemType.InstanceKey != nullptr && ConsSemType.NominalDef.valid() && ConsSemType.InstanceKey != nullptr)
        {
            const auto& UpSess = OriginSnap.session();
            INK_TRY(hydrateAttributes(Self, OriginSnap, {UpSemType.NominalDef, UpSemType.InstanceKey}, {ConsSemType.NominalDef, ConsSemType.InstanceKey}));
            if (const sema::ExpandedContainer* UpInstCont = UpSess.findExpandedContainer(UpSemType.NominalDef, UpSemType.InstanceKey))
            {
                if (Consumer.findExpandedContainer(ConsSemType.NominalDef, ConsSemType.InstanceKey) == nullptr)
                {
                    std::vector<const hir::MonomorphKey*> Chain;
                    for (const hir::MonomorphKey* Cur = ConsSemType.InstanceKey; Cur != nullptr; Cur = Cur->ParentInstance)
                    {
                        Chain.push_back(Cur);
                    }
                    std::reverse(Chain.begin(), Chain.end());
                    sema::ScopeId ParentScope = Consumer.findLoadedDeclHeader(ConsSemType.NominalDef)->LexicalScope;
                    if (!Chain.empty())
                    {
                        if (const auto* OutermostSkel = Consumer.findTemplateSkeleton(Chain.front()->TemplateDef))
                        {
                            ParentScope = OutermostSkel->DefinitionScope;
                        }
                    }
                    sema::ScopeId SubstScope = ParentScope;
                    for (const hir::MonomorphKey* Frame : Chain)
                    {
                        const sema::TemplateSkeleton* FrameSkel = Consumer.findTemplateSkeleton(Frame->TemplateDef);
                        const sema::ModuleId OwnerMod{Frame->TemplateDef.ModuleIndex};
                        const sema::ScopeId NextScope = Consumer.nameResolver().createScope(SubstScope, OwnerMod, sema::ScopeKind::TemplateParams, Frame->TemplateDef);
                        auto& Node = Consumer.nameResolver().scope(NextScope);
                        Node.ActiveInstance = Frame;
                        Node.ActiveSkeleton = FrameSkel;
                        Node.ActiveSyntaxRoot = sema::SyntaxRootId{0U};
                        if (FrameSkel != nullptr)
                        {
                            for (std::size_t I = 0U; I < FrameSkel->Params.size() && I < Frame->CanonicalArgs.size(); ++I)
                            {
                                Node.BoundTemplateArgs[FrameSkel->Params[I].Name] = Frame->CanonicalArgs[I];
                            }
                        }
                        SubstScope = NextScope;
                    }

                    sema::ExpandedContainer InstCopy;
                    InstCopy.ContainerDef = ConsSemType.NominalDef;
                    InstCopy.Kind = UpInstCont->Kind;
                    InstCopy.ExpansionCompleted = UpInstCont->ExpansionCompleted;
                    const sema::ScopeKind SK = UpInstCont->Kind == sema::DeclContainerKind::InterfaceBody ? sema::ScopeKind::InterfaceBody : (UpInstCont->Kind == sema::DeclContainerKind::ExtendBody ? sema::ScopeKind::ExtendBody : sema::ScopeKind::NominalBody);
                    InstCopy.ContainerScope = Consumer.nameResolver().createScope(SubstScope, sema::ModuleId{ConsSemType.NominalDef.ModuleIndex}, SK, ConsSemType.NominalDef);
                    Consumer.nameResolver().scope(InstCopy.ContainerScope).BoundSelfType = ConsumerType;
                    for (const hir::DefId UpMemberDef : UpInstCont->OrderedDecls)
                    {
                        INK_TRY_ASSIGN(const auto MappedMember, Self.importDecl(OriginSnap, UpMemberDef));
                        INK_TRY(hydrateAttributes(Self, OriginSnap, {UpMemberDef, UpSemType.InstanceKey}, {MappedMember, ConsSemType.InstanceKey}));
                        InstCopy.OrderedDecls.push_back(MappedMember);
                        if (const auto* MHdr = Consumer.findLoadedDeclHeader(MappedMember); MHdr && MHdr->Name != core::NAME_None)
                        {
                            sema::ScopeBindingEntry Entry;
                            Entry.Def = MappedMember;
                            Entry.Hygiene = MHdr->Hygiene;
                            Consumer.nameResolver().scope(InstCopy.ContainerScope).Symbols[MHdr->Name].push_back(Entry);
                        }
                        if (const sema::SemVarDetail* UpVar = UpSess.findVarDetail(UpMemberDef, UpSemType.InstanceKey))
                        {
                            sema::SemVarDetail VCopy = *UpVar;
                            if (UpVar->Type.valid())
                            {
                                INK_TRY_ASSIGN(VCopy.Type, Self.importType(OriginSnap, UpVar->Type));
                            }
                            VCopy.DefinitionScope = InstCopy.ContainerScope;
                            Consumer.storeVarDetail(MappedMember, std::move(VCopy), ConsSemType.InstanceKey);
                        }
                        if (const sema::SemFunctionDetail* UpFn = UpSess.findFunctionDetail(UpMemberDef, UpSemType.InstanceKey))
                        {
                            sema::SemFunctionDetail FCopy = *UpFn;
                            if (UpFn->Signature.CanonicalSig.ReceiverType.valid())
                            {
                                INK_TRY_ASSIGN(FCopy.Signature.CanonicalSig.ReceiverType, Self.importType(OriginSnap, UpFn->Signature.CanonicalSig.ReceiverType));
                            }
                            std::vector<hir::SemFuncParam> SigParams;
                            for (const auto& P : UpFn->Signature.CanonicalSig.Params)
                            {
                                hir::SemFuncParam PC = P;
                                INK_TRY_ASSIGN(PC.Type, Self.importType(OriginSnap, P.Type));
                                SigParams.push_back(PC);
                            }
                            FCopy.Signature.CanonicalSig.Params = Consumer.hirArena().copySlice<hir::SemFuncParam>(SigParams);
                            if (UpFn->Signature.CanonicalSig.ReturnType.valid())
                            {
                                INK_TRY_ASSIGN(FCopy.Signature.CanonicalSig.ReturnType, Self.importType(OriginSnap, UpFn->Signature.CanonicalSig.ReturnType));
                            }
                            for (auto& PD : FCopy.Signature.Params)
                            {
                                if (PD.Type.valid())
                                {
                                    INK_TRY_ASSIGN(PD.Type, Self.importType(OriginSnap, PD.Type));
                                }
                                PD.DefinitionScope = InstCopy.ContainerScope;
                            }
                            if (UpFn->ExplicitInterfaceType.valid())
                            {
                                INK_TRY_ASSIGN(FCopy.ExplicitInterfaceType, Self.importType(OriginSnap, UpFn->ExplicitInterfaceType));
                            }
                            if (UpFn->WrapOriginalImplDef.valid())
                            {
                                INK_TRY_ASSIGN(FCopy.WrapOriginalImplDef, Self.importDecl(OriginSnap, UpFn->WrapOriginalImplDef));
                            }
                            Consumer.storeFunctionDetail(MappedMember, std::move(FCopy), ConsSemType.InstanceKey);
                        }
                        if (const auto UpConst = UpSess.findComptimeConstVal(UpMemberDef, UpSemType.InstanceKey))
                        {
                            INK_TRY_ASSIGN(const auto MappedCid, Self.importConstVal(OriginSnap, *UpConst));
                            Consumer.registerComptimeConstVal(MappedMember, ConsSemType.InstanceKey, MappedCid);
                        }
                        if (const auto UpInit = UpSess.findMaterializedGlobalInit(UpMemberDef, UpSemType.InstanceKey))
                        {
                            INK_TRY_ASSIGN(const auto MappedCid, Self.importConstVal(OriginSnap, *UpInit));
                            Consumer.registerMaterializedGlobalInit(MappedMember, ConsSemType.InstanceKey, MappedCid);
                        }
                        const auto UpBodyKey = UpSess.functionBodyKey(UpMemberDef, UpSemType.InstanceKey);
                        if (const hir::HirFuncBody* UpBody = UpSess.findLoweredBody(UpBodyKey))
                        {
                            INK_TRY_ASSIGN(const auto* MappedBody, Self.importFuncBody(OriginSnap, UpBody));
                            if (MappedBody != nullptr)
                            {
                                Consumer.registerLoweredBody(Consumer.functionBodyKey(MappedMember, ConsSemType.InstanceKey), MappedBody);
                            }
                        }
                    }
                    for (const auto& Base : UpInstCont->ExpandedBases)
                    {
                        sema::ExpandedBaseItem BC = Base;
                        INK_TRY_ASSIGN(BC.Hygiene, Self.importHygiene(OriginSnap, Base.Hygiene));
                        INK_TRY_ASSIGN(BC.ExpansionChain, remapExpansionChain(OriginSnap, Base.ExpansionChain));
                        InstCopy.ExpandedBases.push_back(BC);
                    }
                    INK_TRY(importPositions(Self, OriginSnap, *UpInstCont, InstCopy));
                    Consumer.storeExpandedContainer(ConsSemType.NominalDef, ConsSemType.InstanceKey, std::move(InstCopy));
                }
            }
        }
        const auto& UpLayouts = OriginSnap.session().layoutTable();
        if (const auto* UpInfo = UpLayouts.findNominalInfo(OriginType))
        {
            hir::NominalTypeInfo Info;
            Info.Type = ConsumerType;
            if (UpInfo->DirectBaseType.valid())
            {
                INK_TRY_ASSIGN(Info.DirectBaseType, Self.importType(OriginSnap, UpInfo->DirectBaseType));
            }
            std::vector<hir::TypeId> DirectIfaces;
            DirectIfaces.reserve(UpInfo->DirectParentInterfaces.size());
            for (const hir::TypeId IfTy : UpInfo->DirectParentInterfaces)
            {
                INK_TRY_ASSIGN(const auto MappedIf, Self.importType(OriginSnap, IfTy));
                DirectIfaces.push_back(MappedIf);
            }
            Info.DirectParentInterfaces = Consumer.hirArena().copySlice<hir::TypeId>(DirectIfaces);
            if (UpInfo->EnumTagType.valid())
            {
                INK_TRY_ASSIGN(Info.EnumTagType, Self.importType(OriginSnap, UpInfo->EnumTagType));
            }
            std::vector<hir::EnumVariantMeta> Variants;
            Variants.reserve(UpInfo->EnumVariants.size());
            for (const auto& V : UpInfo->EnumVariants)
            {
                hir::EnumVariantMeta Copy = V;
                if (V.VariantDef.valid())
                {
                    INK_TRY_ASSIGN(Copy.VariantDef, Self.importDecl(OriginSnap, V.VariantDef));
                }
                Variants.push_back(Copy);
            }
            Info.EnumVariants = Consumer.hirArena().copySlice<hir::EnumVariantMeta>(Variants);
            std::vector<hir::FieldMeta> Fields;
            Fields.reserve(UpInfo->Fields.size());
            for (const auto& F : UpInfo->Fields)
            {
                hir::FieldMeta Copy = F;
                if (F.FieldDef.valid())
                {
                    INK_TRY_ASSIGN(Copy.FieldDef, Self.importDecl(OriginSnap, F.FieldDef));
                }
                if (F.OwnerType.valid())
                {
                    INK_TRY_ASSIGN(Copy.OwnerType, Self.importType(OriginSnap, F.OwnerType));
                }
                if (F.FieldType.valid())
                {
                    INK_TRY_ASSIGN(Copy.FieldType, Self.importType(OriginSnap, F.FieldType));
                }
                Fields.push_back(Copy);
            }
            Info.Fields = Consumer.hirArena().copySlice<hir::FieldMeta>(Fields);
            Info.DirectFieldStartIndex = UpInfo->DirectFieldStartIndex;
            std::vector<hir::ResolvedMethodRef> InitChain;
            InitChain.reserve(UpInfo->CompleteInitHookChain.size());
            for (const auto& Hook : UpInfo->CompleteInitHookChain)
            {
                INK_TRY_ASSIGN(const auto MappedHook, remapMethodRef(Self, OriginSnap, Hook));
                InitChain.push_back(MappedHook);
            }
            Info.CompleteInitHookChain = Consumer.hirArena().copySlice<hir::ResolvedMethodRef>(InitChain);
            INK_TRY_ASSIGN(Info.CopyCtor, remapMethodRef(Self, OriginSnap, UpInfo->CopyCtor));
            INK_TRY_ASSIGN(Info.CopyAssign, remapMethodRef(Self, OriginSnap, UpInfo->CopyAssign));
            INK_TRY_ASSIGN(Info.MoveAssign, remapMethodRef(Self, OriginSnap, UpInfo->MoveAssign));
            INK_TRY_ASSIGN(Info.LayerDeinit, remapMethodRef(Self, OriginSnap, UpInfo->LayerDeinit));
            INK_TRY_ASSIGN(Info.DropInPlace, remapMethodRef(Self, OriginSnap, UpInfo->DropInPlace));
            Info.HasUserConstructor = UpInfo->HasUserConstructor;
            Info.HasUserCopyCtor = UpInfo->HasUserCopyCtor;
            Info.HasUserCopyAssign = UpInfo->HasUserCopyAssign;
            Info.HasUserMoveAssign = UpInfo->HasUserMoveAssign;
            Info.HasUserDeinit = UpInfo->HasUserDeinit;
            Info.HasSynthesizedCopyCtor = UpInfo->HasSynthesizedCopyCtor;
            Info.HasSynthesizedCopyAssign = UpInfo->HasSynthesizedCopyAssign;
            Info.HasSynthesizedMoveAssign = UpInfo->HasSynthesizedMoveAssign;
            Info.IsUnion = UpInfo->IsUnion;
            Consumer.storeNominalInfo(ConsumerType, Info);
        }

        if (const auto* UpLayout = UpLayouts.findLayout(OriginType))
        {
            hir::TypeLayout Layout = *UpLayout;
            Layout.Type = ConsumerType;
            if (UpLayout->EnumStorageType.valid())
            {
                INK_TRY_ASSIGN(Layout.EnumStorageType, Self.importType(OriginSnap, UpLayout->EnumStorageType));
            }
            std::vector<hir::FieldLayout> FLayouts;
            FLayouts.reserve(UpLayout->Fields.size());
            for (const auto& FL : UpLayout->Fields)
            {
                hir::FieldLayout Copy = FL;
                if (FL.FieldDef.valid())
                {
                    INK_TRY_ASSIGN(Copy.FieldDef, Self.importDecl(OriginSnap, FL.FieldDef));
                }
                if (FL.OwnerType.valid())
                {
                    INK_TRY_ASSIGN(Copy.OwnerType, Self.importType(OriginSnap, FL.OwnerType));
                }
                if (FL.FieldType.valid())
                {
                    INK_TRY_ASSIGN(Copy.FieldType, Self.importType(OriginSnap, FL.FieldType));
                }
                FLayouts.push_back(Copy);
            }
            Layout.Fields = Consumer.hirArena().copySlice<hir::FieldLayout>(FLayouts);
            Consumer.storeComputedLayout(Layout);
        }

        if (const auto* UpHier = OriginSnap.session().findNominalHierarchy(OriginType))
        {
            sema::NominalHierarchyInfo Hier;
            Hier.OwnerType = ConsumerType;
            if (UpHier->DirectBaseClass.valid())
            {
                INK_TRY_ASSIGN(Hier.DirectBaseClass, Self.importType(OriginSnap, UpHier->DirectBaseClass));
            }
            for (const hir::TypeId IfTy : UpHier->DirectInterfaces)
            {
                INK_TRY_ASSIGN(const auto Mapped, Self.importType(OriginSnap, IfTy));
                Hier.DirectInterfaces.push_back(Mapped);
            }
            for (const hir::TypeId IfTy : UpHier->AllInterfaces)
            {
                INK_TRY_ASSIGN(const auto Mapped, Self.importType(OriginSnap, IfTy));
                Hier.AllInterfaces.push_back(Mapped);
            }
            for (const auto& M : UpHier->VirtualIntroDecls)
            {
                INK_TRY_ASSIGN(const auto Mapped, remapMethodRef(Self, OriginSnap, M));
                Hier.VirtualIntroDecls.push_back(Mapped);
            }
            for (const auto& M : UpHier->MethodSlots)
            {
                INK_TRY_ASSIGN(const auto Mapped, remapMethodRef(Self, OriginSnap, M));
                Hier.MethodSlots.push_back(Mapped);
            }
            for (const auto& [IfTy, Bindings] : UpHier->InterfaceBindings)
            {
                INK_TRY_ASSIGN(const auto MappedIf, Self.importType(OriginSnap, IfTy));
                auto& DestBindings = Hier.InterfaceBindings[MappedIf];
                for (const auto& B : Bindings)
                {
                    sema::InterfaceSlotBinding Copy = B;
                    INK_TRY_ASSIGN(Copy.Requirement.DeclaringInterface, Self.importType(OriginSnap, B.Requirement.DeclaringInterface));
                    if (B.Requirement.MethodDef.valid())
                    {
                        INK_TRY_ASSIGN(Copy.Requirement.MethodDef, Self.importDecl(OriginSnap, B.Requirement.MethodDef));
                    }
                    INK_TRY_ASSIGN(Copy.BoundImpl, remapMethodRef(Self, OriginSnap, B.BoundImpl));
                    if (B.DefaultOriginInterface.valid())
                    {
                        INK_TRY_ASSIGN(Copy.DefaultOriginInterface, Self.importType(OriginSnap, B.DefaultOriginInterface));
                    }
                    DestBindings.push_back(Copy);
                }
            }
            Consumer.storeNominalHierarchy(ConsumerType, std::move(Hier));

            for (const hir::TypeId UpIf : UpHier->AllInterfaces)
            {
                if (const auto* UpITable = UpLayouts.findInterfaceTable(OriginType, UpIf))
                {
                    INK_TRY_ASSIGN(const auto MappedIf, Self.importType(OriginSnap, UpIf));
                    hir::InterfaceTableLayout ITable;
                    ITable.ImplType = ConsumerType;
                    ITable.InterfaceType = MappedIf;
                    std::vector<hir::TypeId> Parents;
                    for (const hir::TypeId P : UpITable->DirectParentInterfaces)
                    {
                        INK_TRY_ASSIGN(const auto MP, Self.importType(OriginSnap, P));
                        Parents.push_back(MP);
                    }
                    ITable.DirectParentInterfaces = Consumer.hirArena().copySlice<hir::TypeId>(Parents);
                    std::vector<hir::InterfaceMethodSlotEntry> Slots;
                    for (const auto& S : UpITable->MethodImplSlots)
                    {
                        hir::InterfaceMethodSlotEntry Entry = S;
                        INK_TRY_ASSIGN(Entry.ImplMethod, remapMethodRef(Self, OriginSnap, S.ImplMethod));
                        if (S.DefaultOriginInterface.valid())
                        {
                            INK_TRY_ASSIGN(Entry.DefaultOriginInterface, Self.importType(OriginSnap, S.DefaultOriginInterface));
                        }
                        Slots.push_back(Entry);
                    }
                    ITable.MethodImplSlots = Consumer.hirArena().copySlice<hir::InterfaceMethodSlotEntry>(Slots);
                    Consumer.storeInterfaceTable(ConsumerType, MappedIf, ITable);
                }
            }
        }

        if (const auto* UpVTable = UpLayouts.findClassVTable(OriginType))
        {
            hir::VTableLayout VTable;
            VTable.ClassType = ConsumerType;
            std::vector<hir::ResolvedMethodRef> Intros;
            for (const auto& M : UpVTable->VirtualIntroDecls)
            {
                INK_TRY_ASSIGN(const auto Mapped, remapMethodRef(Self, OriginSnap, M));
                Intros.push_back(Mapped);
            }
            VTable.VirtualIntroDecls = Consumer.hirArena().copySlice<hir::ResolvedMethodRef>(Intros);
            std::vector<hir::ResolvedMethodRef> Slots;
            for (const auto& M : UpVTable->MethodSlots)
            {
                INK_TRY_ASSIGN(const auto Mapped, remapMethodRef(Self, OriginSnap, M));
                Slots.push_back(Mapped);
            }
            VTable.MethodSlots = Consumer.hirArena().copySlice<hir::ResolvedMethodRef>(Slots);
            std::vector<hir::TypeId> Ifaces;
            for (const hir::TypeId I : UpVTable->ImplementedInterfaces)
            {
                INK_TRY_ASSIGN(const auto Mapped, Self.importType(OriginSnap, I));
                Ifaces.push_back(Mapped);
            }
            VTable.ImplementedInterfaces = Consumer.hirArena().copySlice<hir::TypeId>(Ifaces);
            Consumer.storeClassVTable(ConsumerType, VTable);
        }

        return {};
    }

    std::expected<hir::TypeId, sema::ModuleLoadError> CrossSessionIdentityMap::importType(const CheckedPackage& SourceSnapshot, hir::TypeId UpstreamType)
    {
        if (!UpstreamType.valid())
        {
            return hir::TypeId{};
        }
        const TypeCacheKey Key{SourceSnapshot.identity().SnapshotId, UpstreamType};
        if (const auto It = State->TypeForward.find(Key); It != State->TypeForward.end())
        {
            return It->second;
        }

        const auto& UpTypes = SourceSnapshot.session().typeTable();
        const hir::SemType& Info = UpTypes.get(UpstreamType);
        auto& DestTypes = State->Consumer.typeTable();

        hir::TypeId Result;
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Error:
            Result = DestTypes.builtinError();
            break;
        case hir::SemTypeKind::Void:
            Result = DestTypes.builtinVoid();
            break;
        case hir::SemTypeKind::Bool:
            Result = DestTypes.builtinBool();
            break;
        case hir::SemTypeKind::Char:
            Result = DestTypes.builtinChar();
            break;
        case hir::SemTypeKind::Int:
            Result = DestTypes.builtinInt(Info.BitWidth, hir::Signedness::Signed);
            break;
        case hir::SemTypeKind::UInt:
            Result = DestTypes.builtinInt(Info.BitWidth, hir::Signedness::Unsigned);
            break;
        case hir::SemTypeKind::ISize:
            Result = DestTypes.builtinSizeInt(hir::Signedness::Signed);
            break;
        case hir::SemTypeKind::USize:
            Result = DestTypes.builtinSizeInt(hir::Signedness::Unsigned);
            break;
        case hir::SemTypeKind::Float32:
            Result = DestTypes.builtinFloat(32U);
            break;
        case hir::SemTypeKind::Float64:
            Result = DestTypes.builtinFloat(64U);
            break;
        case hir::SemTypeKind::ComptimeInt:
            Result = DestTypes.builtinComptimeInt();
            break;
        case hir::SemTypeKind::ComptimeFloat:
            Result = DestTypes.builtinComptimeFloat();
            break;
        case hir::SemTypeKind::UntypedNullptr:
            Result = DestTypes.builtinUntypedNullptr();
            break;
        case hir::SemTypeKind::MetaType:
            Result = DestTypes.builtinMetaType();
            break;
        case hir::SemTypeKind::CodeFragment:
            Result = DestTypes.builtinCodeFragment(Info.CodeKind);
            break;
        case hir::SemTypeKind::String:
            {
                if (Info.NominalDef.valid())
                {
                    INK_TRY_ASSIGN(const auto StrDef, importDecl(SourceSnapshot, Info.NominalDef));
                    DestTypes.bindBuiltinStringDef(StrDef);
                }
                Result = DestTypes.builtinString();
                State->TypeForward.emplace(Key, Result);
                INK_TRY(State->hydrateNominalTypeRecords(*this, SourceSnapshot, UpstreamType, Result));
                return Result;
            }
        case hir::SemTypeKind::Pointer:
            {
                INK_TRY_ASSIGN(const auto Elem, importType(SourceSnapshot, Info.ElementType));
                Result = DestTypes.internPointer(Elem, Info.IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut);
                break;
            }
        case hir::SemTypeKind::Reference:
            {
                INK_TRY_ASSIGN(const auto Elem, importType(SourceSnapshot, Info.ElementType));
                Result = DestTypes.internReference(Elem, Info.IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut);
                break;
            }
        case hir::SemTypeKind::Slice:
            {
                INK_TRY_ASSIGN(const auto Elem, importType(SourceSnapshot, Info.ElementType));
                Result = DestTypes.internSlice(Elem, Info.IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut);
                break;
            }
        case hir::SemTypeKind::Array:
            {
                INK_TRY_ASSIGN(const auto Elem, importType(SourceSnapshot, Info.ElementType));
                Result = DestTypes.internArray(Elem, Info.ArrayCount);
                break;
            }
        case hir::SemTypeKind::Tuple:
            {
                std::vector<hir::TypeId> Elems;
                Elems.reserve(Info.TupleElements.size());
                for (const hir::TypeId E : Info.TupleElements)
                {
                    INK_TRY_ASSIGN(const auto Mapped, importType(SourceSnapshot, E));
                    Elems.push_back(Mapped);
                }
                Result = DestTypes.internTuple(Elems);
                break;
            }
        case hir::SemTypeKind::Function:
            {
                INK_RETURN_IF(Info.FuncSig == nullptr, DestTypes.builtinError());
                hir::SemFuncSig Sig = *Info.FuncSig;
                if (Info.FuncSig->ReceiverType.valid())
                {
                    INK_TRY_ASSIGN(Sig.ReceiverType, importType(SourceSnapshot, Info.FuncSig->ReceiverType));
                }
                std::vector<hir::SemFuncParam> Params;
                Params.reserve(Info.FuncSig->Params.size());
                for (const auto& P : Info.FuncSig->Params)
                {
                    hir::SemFuncParam Copy = P;
                    INK_TRY_ASSIGN(Copy.Type, importType(SourceSnapshot, P.Type));
                    Params.push_back(Copy);
                }
                Sig.Params = Params;
                INK_TRY_ASSIGN(Sig.ReturnType, importType(SourceSnapshot, Info.FuncSig->ReturnType));
                Result = DestTypes.internFunc(Sig);
                break;
            }
        case hir::SemTypeKind::Nominal:
            {
                INK_TRY_ASSIGN(const auto NomDef, importDecl(SourceSnapshot, Info.NominalDef));
                Result = DestTypes.internNominal(NomDef, Info.Flags);
                State->TypeForward.emplace(Key, Result);
                DestTypes.updateNominalFlags(Result, Info.Flags);
                INK_TRY(State->hydrateNominalTypeRecords(*this, SourceSnapshot, UpstreamType, Result));
                return Result;
            }
        case hir::SemTypeKind::NominalInstance:
            {
                INK_TRY_ASSIGN(const auto NomDef, importDecl(SourceSnapshot, Info.NominalDef));
                INK_TRY_ASSIGN(const auto KeyPtr, importMonomorphKey(SourceSnapshot, Info.InstanceKey));
                Result = KeyPtr != nullptr ? DestTypes.internNominalInstance(NomDef, *KeyPtr, Info.Flags) : DestTypes.internNominal(NomDef, Info.Flags);
                State->TypeForward.emplace(Key, Result);
                DestTypes.updateNominalFlags(Result, Info.Flags);
                INK_TRY(State->hydrateNominalTypeRecords(*this, SourceSnapshot, UpstreamType, Result));
                return Result;
            }
        case hir::SemTypeKind::Closure:
            {
                INK_RETURN_IF(Info.FuncSig == nullptr, DestTypes.builtinError());
                hir::SemFuncSig Sig = *Info.FuncSig;
                std::vector<hir::SemFuncParam> Params;
                for (const auto& P : Info.FuncSig->Params)
                {
                    hir::SemFuncParam Copy = P;
                    INK_TRY_ASSIGN(Copy.Type, importType(SourceSnapshot, P.Type));
                    Params.push_back(Copy);
                }
                Sig.Params = Params;
                INK_TRY_ASSIGN(Sig.ReturnType, importType(SourceSnapshot, Info.FuncSig->ReturnType));
                std::vector<hir::FieldMeta> Captures;
                for (const auto& C : Info.ClosureCaptures)
                {
                    hir::FieldMeta Copy = C;
                    if (C.FieldDef.valid())
                    {
                        INK_TRY_ASSIGN(Copy.FieldDef, importDecl(SourceSnapshot, C.FieldDef));
                    }
                    if (C.OwnerType.valid())
                    {
                        INK_TRY_ASSIGN(Copy.OwnerType, importType(SourceSnapshot, C.OwnerType));
                    }
                    INK_TRY_ASSIGN(Copy.FieldType, importType(SourceSnapshot, C.FieldType));
                    Captures.push_back(Copy);
                }
                hir::DefId ClosureDef;
                if (Info.NominalDef.valid())
                {
                    INK_TRY_ASSIGN(ClosureDef, importDecl(SourceSnapshot, Info.NominalDef));
                }
                const hir::MonomorphKey* OwnerInst = nullptr;
                if (Info.InstanceKey != nullptr)
                {
                    INK_TRY_ASSIGN(OwnerInst, importMonomorphKey(SourceSnapshot, Info.InstanceKey));
                }
                Result = DestTypes.internClosure(ClosureDef, OwnerInst, Captures, Sig, Info.IsComptimeLambda);
                break;
            }
        }
        State->TypeForward.emplace(Key, Result);
        return Result;
    }

    std::expected<hir::DefId, sema::ModuleLoadError> CrossSessionIdentityMap::importDecl(const CheckedPackage& SourceSnapshot, hir::DefId UpstreamDef)
    {
        if (!UpstreamDef.valid())
        {
            return hir::DefId{};
        }
        const SnapshotOriginRef OrigRef = SourceSnapshot.frozenOrigins().originOfDecl(UpstreamDef);
        if (const auto It = State->DeclForward.find(OrigRef); It != State->DeclForward.end())
        {
            return It->second;
        }
        const auto OriginSnap = findMountedSnapshot(OrigRef.OriginSnapshotId);
        INK_RETURN_UNEXPECTED_IF(OriginSnap == nullptr, makeMissingOriginError(OrigRef.OriginSnapshotId, "declaration"));

        const hir::DefId OriginDef{OrigRef.PrimaryIndex, OrigRef.SecondaryIndex};
        const auto* OriginModule = OriginSnap->session().getModule(sema::ModuleId{OriginDef.ModuleIndex});
        if (OriginModule && OriginDef == OriginModule->moduleDef())
        {
            INK_TRY_ASSIGN(const sema::ModuleId ConsumerMod, State->resolveConsumerModuleForOrigin(*OriginSnap, sema::ModuleId{OriginDef.ModuleIndex}));
            return State->Consumer.getModule(ConsumerMod)->moduleDef();
        }
        const sema::SemDeclHeader* UpHdr = OriginSnap->session().findLoadedDeclHeader(OriginDef);
        if (UpHdr == nullptr)
        {
            sema::ModuleLoadError Err;
            Err.Kind = sema::ModuleLoadErrorKind::InvalidRecordPayload;
            Err.Message = "missing declaration header in snapshot #" + std::to_string(OrigRef.OriginSnapshotId);
            return std::unexpected(std::move(Err));
        }
        INK_TRY_ASSIGN(const sema::ModuleId ConsumerMod, State->resolveConsumerModuleForOrigin(*OriginSnap, sema::ModuleId{OriginDef.ModuleIndex}));

        // Allocate placeholder header first so recursive owner/type/signature cycles resolve cleanly.
        sema::SemDeclHeader Initial;
        Initial.Kind = UpHdr->Kind;
        Initial.Name = UpHdr->Name;
        Initial.Visibility = UpHdr->Visibility;
        Initial.IsTemplate = UpHdr->IsTemplate;
        Initial.IsComptime = UpHdr->IsComptime;
        Initial.IsStatic = UpHdr->IsStatic;
        Initial.IsAsync = UpHdr->IsAsync;
        Initial.IsGenerator = UpHdr->IsGenerator;
        Initial.IsOpaqueFfi = UpHdr->IsOpaqueFfi;
        Initial.IsSynthesized = UpHdr->IsSynthesized;
        Initial.IsWrapOriginalImpl = UpHdr->IsWrapOriginalImpl;
        Initial.ReplacedWrapBody = UpHdr->ReplacedWrapBody;
        Initial.ExpandedOrder = UpHdr->ExpandedOrder;
        Initial.StableDeclOrdinal = UpHdr->StableDeclOrdinal;
        Initial.InheritedAllowLintMask = UpHdr->InheritedAllowLintMask;
        Initial.AttributeEvaluationFailed = UpHdr->AttributeEvaluationFailed;
        Initial.AstDecl = UpHdr->AstDecl;
        Initial.Origin.Source = State->importSource(*OriginSnap, UpHdr->Origin.Source);
        Initial.Origin.Span = UpHdr->Origin.Span;
        Initial.Origin.KeywordTokenOrdinal = UpHdr->Origin.KeywordTokenOrdinal;
        Initial.Origin.KeywordOriginModule = ConsumerMod;
        Initial.LexicalScope = State->moduleFallbackScope(OrigRef.OriginSnapshotId, sema::ModuleId{OriginDef.ModuleIndex}, ConsumerMod, hir::DefId{});

        const hir::DefId ConsumerDef = State->Consumer.allocateDefId(ConsumerMod, std::move(Initial));
        State->DeclForward.emplace(OrigRef, ConsumerDef);
        State->DeclReverse.emplace(ConsumerDef, OrigRef);

        // Populate cross-referenced fields and full details.
        INK_TRY(State->hydrateDeclDetails(*this, *OriginSnap, OriginDef, ConsumerDef));
        return ConsumerDef;
    }

    std::expected<void, sema::ModuleLoadError> CrossSessionIdentityMap::ImplState::hydrateDeclDetails(CrossSessionIdentityMap& Self, const CheckedPackage& OriginSnap, hir::DefId OriginDef, hir::DefId ConsumerDef)
    {
        if (!HydratedDecls.insert(ConsumerDef).second)
        {
            return {};
        }
        sema::SemaSession::MetadataHydrationGuard HydrationGuard(Consumer);
        const auto& UpSess = OriginSnap.session();
        const sema::SemDeclHeader* UpHdr = UpSess.findLoadedDeclHeader(OriginDef);
        INK_RETURN_IF(UpHdr == nullptr, {});

        if (sema::SemDeclHeader* MutHdr = Consumer.getMutableDeclHeader(ConsumerDef))
        {
            if (UpHdr->OwnerDef.valid() && UpHdr->OwnerDef != OriginDef)
            {
                INK_TRY_ASSIGN(MutHdr->OwnerDef, Self.importDecl(OriginSnap, UpHdr->OwnerDef));
            }
            if (const auto* Original = UpHdr->SignatureSyntax)
            {
                auto* Syntax = Consumer.hirArena().create<sema::ExpandedSignatureSyntax>(*Original);
                Syntax->Owner.Def = ConsumerDef;
                INK_TRY_ASSIGN(Syntax->Owner.Instance, Self.importMonomorphKey(OriginSnap, Original->Owner.Instance));
                using Item = sema::SignatureItem<frontend::ast::Param>;
                using Segment = sema::SignatureSegment<frontend::ast::Param>;
                const auto Remap = [&](Item& Entry) -> std::expected<void, sema::ModuleLoadError>
                {
                    INK_TRY_ASSIGN(Entry.Hygiene, Self.importHygiene(OriginSnap, Entry.Hygiene));
                    INK_TRY_ASSIGN(Entry.ExpansionChain, remapExpansionChain(OriginSnap, Entry.ExpansionChain));
                    return {};
                };
                std::vector<Segment> Segments(Original->Params.begin(), Original->Params.end());
                for (auto& Part : Segments)
                {
                    INK_TRY(Remap(Part.Source));
                    std::vector<Item> Items(Part.Items.begin(), Part.Items.end());
                    for (auto& Entry : Items)
                    {
                        INK_TRY(Remap(Entry));
                    }
                    Part.Items = Consumer.hirArena().copySlice<Item>(Items);
                }
                Syntax->Params = Consumer.hirArena().copySlice<Segment>(Segments);
                MutHdr->SignatureSyntax = Syntax;
            }
            MutHdr->Position.ExpandedOrder = UpHdr->Position.ExpandedOrder;
            if (const auto* Owner = Consumer.findLoadedDeclHeader(MutHdr->OwnerDef); Owner && Owner->Kind != sema::SemDeclKind::Module)
            {
                MutHdr->Position.Parent = &Owner->Position;
            }
            if (!UpHdr->TemplateValidations.empty())
            {
                std::vector<const sema::StaticValidationItem*> Items;
                for (const auto* Item : UpHdr->TemplateValidations)
                {
                    INK_TRY_ASSIGN(const auto* Mapped, importValidation(Self, OriginSnap, *Item, MutHdr->LexicalScope, &MutHdr->Position));
                    Items.push_back(Mapped);
                }
                MutHdr->TemplateValidations = Consumer.hirArena().copySlice<const sema::StaticValidationItem*>(Items);
            }
            INK_TRY_ASSIGN(MutHdr->Hygiene, Self.importHygiene(OriginSnap, UpHdr->Hygiene));
            INK_TRY_ASSIGN(MutHdr->BodyHygiene, Self.importHygiene(OriginSnap, UpHdr->BodyHygiene));
            INK_TRY_ASSIGN(MutHdr->Origin.ExpansionChain, remapExpansionChain(OriginSnap, UpHdr->Origin.ExpansionChain));
            if (UpHdr->Origin.KeywordOriginModule.valid())
            {
                INK_TRY_ASSIGN(MutHdr->Origin.KeywordOriginModule, resolveConsumerModuleForOrigin(OriginSnap, UpHdr->Origin.KeywordOriginModule));
            }
            if (UpHdr->Origin.HostDefModule.valid())
            {
                INK_TRY_ASSIGN(MutHdr->Origin.HostDefModule, resolveConsumerModuleForOrigin(OriginSnap, UpHdr->Origin.HostDefModule));
            }
            if (UpHdr->Origin.HostDeclDef.valid())
            {
                INK_TRY_ASSIGN(MutHdr->Origin.HostDeclDef, Self.importDecl(OriginSnap, UpHdr->Origin.HostDeclDef));
            }
            if (UpHdr->Origin.HostInstanceKey)
            {
                INK_TRY_ASSIGN(MutHdr->Origin.HostInstanceKey, Self.importMonomorphKey(OriginSnap, UpHdr->Origin.HostInstanceKey));
            }
        }

        INK_TRY(hydrateAttributes(Self, OriginSnap, {OriginDef, nullptr}, {ConsumerDef, nullptr}));

        // Preserve @wrap original implementation chain & layer depth across sessions.
        if (const auto UpOrigChain = UpSess.findLoweredOriginalImplChain(OriginDef); !UpOrigChain.empty())
        {
            std::vector<hir::DefId> MappedChain;
            MappedChain.reserve(UpOrigChain.size());
            for (const hir::DefId OrigImplDef : UpOrigChain)
            {
                INK_TRY_ASSIGN(const auto MappedOrig, Self.importDecl(OriginSnap, OrigImplDef));
                MappedChain.push_back(MappedOrig);
            }
            Consumer.recordLoweredOriginalImplChain(ConsumerDef, std::move(MappedChain));
        }
        if (const std::uint32_t Depth = UpSess.findWrapLayerDepth(OriginDef); Depth != 0U)
        {
            Consumer.setWrapLayerDepth(ConsumerDef, Depth);
        }

        // Function detail.
        if (const sema::SemFunctionDetail* UpFn = UpSess.findFunctionDetail(OriginDef, nullptr))
        {
            sema::SemFunctionDetail Copy = *UpFn;
            if (UpFn->Signature.CanonicalSig.ReceiverType.valid())
            {
                INK_TRY_ASSIGN(Copy.Signature.CanonicalSig.ReceiverType, Self.importType(OriginSnap, UpFn->Signature.CanonicalSig.ReceiverType));
            }
            std::vector<hir::SemFuncParam> SigParams;
            for (const auto& P : UpFn->Signature.CanonicalSig.Params)
            {
                hir::SemFuncParam PC = P;
                INK_TRY_ASSIGN(PC.Type, Self.importType(OriginSnap, P.Type));
                SigParams.push_back(PC);
            }
            Copy.Signature.CanonicalSig.Params = Consumer.hirArena().copySlice<hir::SemFuncParam>(SigParams);
            if (UpFn->Signature.CanonicalSig.ReturnType.valid())
            {
                INK_TRY_ASSIGN(Copy.Signature.CanonicalSig.ReturnType, Self.importType(OriginSnap, UpFn->Signature.CanonicalSig.ReturnType));
            }
            for (auto& PD : Copy.Signature.Params)
            {
                if (PD.Type.valid())
                {
                    INK_TRY_ASSIGN(PD.Type, Self.importType(OriginSnap, PD.Type));
                }
                PD.DefinitionScope = Consumer.findLoadedDeclHeader(ConsumerDef)->LexicalScope;
            }
            if (UpFn->ExplicitInterfaceType.valid())
            {
                INK_TRY_ASSIGN(Copy.ExplicitInterfaceType, Self.importType(OriginSnap, UpFn->ExplicitInterfaceType));
            }
            if (UpFn->WrapOriginalImplDef.valid())
            {
                INK_TRY_ASSIGN(Copy.WrapOriginalImplDef, Self.importDecl(OriginSnap, UpFn->WrapOriginalImplDef));
            }
            Consumer.storeFunctionDetail(ConsumerDef, std::move(Copy), nullptr);
        }

        // Variable / field detail + comptime const / materialized init.
        if (const sema::SemVarDetail* UpVar = UpSess.findVarDetail(OriginDef, nullptr))
        {
            sema::SemVarDetail Copy = *UpVar;
            if (UpVar->Type.valid())
            {
                INK_TRY_ASSIGN(Copy.Type, Self.importType(OriginSnap, UpVar->Type));
            }
            Copy.DefinitionScope = Consumer.findLoadedDeclHeader(ConsumerDef)->LexicalScope;
            Consumer.storeVarDetail(ConsumerDef, std::move(Copy), nullptr);
        }
        if (const auto UpConst = UpSess.findComptimeConstVal(OriginDef, nullptr))
        {
            INK_TRY_ASSIGN(const auto MappedCid, Self.importConstVal(OriginSnap, *UpConst));
            Consumer.registerComptimeConstVal(ConsumerDef, nullptr, MappedCid);
        }
        if (const auto UpInit = UpSess.findMaterializedGlobalInit(OriginDef, nullptr))
        {
            INK_TRY_ASSIGN(const auto MappedCid, Self.importConstVal(OriginSnap, *UpInit));
            Consumer.registerMaterializedGlobalInit(ConsumerDef, nullptr, MappedCid);
        }

        // Type alias detail.
        if (const sema::SemTypeAliasDetail* UpAlias = UpSess.findTypeAliasDetail(OriginDef, nullptr))
        {
            sema::SemTypeAliasDetail Copy = *UpAlias;
            if (UpAlias->ResolvedTargetType.valid())
            {
                INK_TRY_ASSIGN(Copy.ResolvedTargetType, Self.importType(OriginSnap, UpAlias->ResolvedTargetType));
            }
            Copy.DefinitionScope = Consumer.findLoadedDeclHeader(ConsumerDef)->LexicalScope;
            Consumer.storeTypeAliasDetail(ConsumerDef, std::move(Copy), nullptr);
        }

        // Enum variant detail.
        if (const sema::SemEnumVariantDetail* UpVar = UpSess.findEnumVariantDetail(OriginDef, nullptr))
        {
            sema::SemEnumVariantDetail Copy = *UpVar;
            if (UpVar->PreviousVariant.valid())
            {
                INK_TRY_ASSIGN(Copy.PreviousVariant, Self.importDecl(OriginSnap, UpVar->PreviousVariant));
            }
            Consumer.storeEnumVariantDetail(ConsumerDef, std::move(Copy), nullptr);
        }

        // Custom attribute / decorator defs.
        if (const sema::AttributeDef* UpAttr = UpSess.findAttributeDef(OriginDef))
        {
            sema::AttributeDef Copy = *UpAttr;
            Copy.AttrDefId = ConsumerDef;
            if (UpAttr->CompanionRecordStructDef.valid())
            {
                INK_TRY_ASSIGN(Copy.CompanionRecordStructDef, Self.importDecl(OriginSnap, UpAttr->CompanionRecordStructDef));
            }
            if (UpAttr->MetaRecordType.valid())
            {
                INK_TRY_ASSIGN(Copy.MetaRecordType, Self.importType(OriginSnap, UpAttr->MetaRecordType));
            }
            static_cast<void>(Consumer.registerCustomAttribute(Copy));
        }
        if (const sema::DecoratorDef* UpDec = UpSess.findDecoratorDef(OriginDef))
        {
            sema::DecoratorDef Copy = *UpDec;
            Copy.DecoratorDefId = ConsumerDef;
            if (UpDec->FirstParamType.valid())
            {
                INK_TRY_ASSIGN(Copy.FirstParamType, Self.importType(OriginSnap, UpDec->FirstParamType));
            }
            if (UpDec->ReturnType.valid())
            {
                INK_TRY_ASSIGN(Copy.ReturnType, Self.importType(OriginSnap, UpDec->ReturnType));
            }
            Consumer.registerDecoratorDef(ConsumerDef, Copy);
        }

        // Expanded container (struct/class/union/enum/interface/extend members).
        if (const sema::ExpandedContainer* UpCont = UpSess.findExpandedContainer(OriginDef, nullptr))
        {
            sema::ExpandedContainer Copy;
            Copy.ContainerDef = ConsumerDef;
            Copy.Kind = UpCont->Kind;
            Copy.ExpansionCompleted = UpCont->ExpansionCompleted;
            const sema::ScopeKind SK = UpCont->Kind == sema::DeclContainerKind::InterfaceBody ? sema::ScopeKind::InterfaceBody : (UpCont->Kind == sema::DeclContainerKind::ExtendBody ? sema::ScopeKind::ExtendBody : sema::ScopeKind::NominalBody);
            Copy.ContainerScope = Consumer.nameResolver().createScope(Consumer.findLoadedDeclHeader(ConsumerDef)->LexicalScope, sema::ModuleId{ConsumerDef.ModuleIndex}, SK, ConsumerDef);
            for (const hir::DefId MemberDef : UpCont->OrderedDecls)
            {
                INK_TRY_ASSIGN(const auto MappedMember, Self.importDecl(OriginSnap, MemberDef));
                Copy.OrderedDecls.push_back(MappedMember);
                if (const auto* MHdr = Consumer.findLoadedDeclHeader(MappedMember); MHdr && MHdr->Name != core::NAME_None)
                {
                    sema::ScopeBindingEntry Entry;
                    Entry.Def = MappedMember;
                    Entry.Hygiene = MHdr->Hygiene;
                    Consumer.nameResolver().scope(Copy.ContainerScope).Symbols[MHdr->Name].push_back(Entry);
                }
            }
            for (const auto& Base : UpCont->ExpandedBases)
            {
                sema::ExpandedBaseItem BC = Base;
                INK_TRY_ASSIGN(BC.Hygiene, Self.importHygiene(OriginSnap, Base.Hygiene));
                INK_TRY_ASSIGN(BC.ExpansionChain, remapExpansionChain(OriginSnap, Base.ExpansionChain));
                Copy.ExpandedBases.push_back(BC);
            }
            Copy.DeferredPendingDecls = UpCont->DeferredPendingDecls;
            INK_TRY(importPositions(Self, OriginSnap, *UpCont, Copy));
            Consumer.storeExpandedContainer(ConsumerDef, nullptr, std::move(Copy));
        }

        // Template skeleton (including Phase1Bindings & VisibleExtensionsAtDef!).
        if (const sema::TemplateSkeleton* UpSkel = UpSess.findTemplateSkeleton(OriginDef))
        {
            sema::TemplateSkeleton Copy;
            Copy.TemplateDef = ConsumerDef;
            INK_TRY_ASSIGN(Copy.OriginModule, resolveConsumerModuleForOrigin(OriginSnap, UpSkel->OriginModule));
            Copy.DefinitionScope = Consumer.findLoadedDeclHeader(ConsumerDef)->LexicalScope;
            Copy.TemplateParamScope = Consumer.nameResolver().createScope(Copy.DefinitionScope, Copy.OriginModule, sema::ScopeKind::TemplateParams, ConsumerDef);
            Copy.WhereAst = UpSkel->WhereAst;
            Copy.AstDecl = UpSkel->AstDecl;
            Copy.SignatureSyntax = Consumer.findLoadedDeclHeader(ConsumerDef)->SignatureSyntax;
            for (const auto& P : UpSkel->Params)
            {
                sema::TemplateParamDesc PC = P;
                if (P.ResolvedValueParamType.valid())
                {
                    INK_TRY_ASSIGN(PC.ResolvedValueParamType, Self.importType(OriginSnap, P.ResolvedValueParamType));
                }
                Copy.Params.push_back(PC);
            }
            Copy.Phase1Bindings.Roots = UpSkel->Phase1Bindings.Roots;
            for (auto& Root : Copy.Phase1Bindings.Roots)
            {
                Root.Source = importSource(OriginSnap, Root.Source);
            }
            Copy.Phase1Bindings.AstNodeIndex = UpSkel->Phase1Bindings.AstNodeIndex;
            Copy.Phase1Bindings.Entries.reserve(UpSkel->Phase1Bindings.Entries.size());
            for (const auto& Binding : UpSkel->Phase1Bindings.Entries)
            {
                sema::Phase1Binding BC = Binding;
                if (Binding.ResolvedDef.valid())
                {
                    INK_TRY_ASSIGN(BC.ResolvedDef, Self.importDecl(OriginSnap, Binding.ResolvedDef));
                }
                BC.Candidates.clear();
                for (const hir::DefId Cand : Binding.Candidates)
                {
                    INK_TRY_ASSIGN(const auto MappedCand, Self.importDecl(OriginSnap, Cand));
                    BC.Candidates.push_back(MappedCand);
                }
                INK_TRY_ASSIGN(BC.RefHygiene, Self.importHygiene(OriginSnap, Binding.RefHygiene));
                BC.LexicalScope = Copy.DefinitionScope;
                Copy.Phase1Bindings.Entries.push_back(std::move(BC));
            }
            for (const hir::DefId ExtDef : UpSkel->VisibleExtensionsAtDef)
            {
                INK_TRY_ASSIGN(const auto MappedExt, Self.importDecl(OriginSnap, ExtDef));
                Copy.VisibleExtensionsAtDef.push_back(MappedExt);
            }
            for (const hir::DefId MemDef : UpSkel->KnownDeductibleMembers)
            {
                INK_TRY_ASSIGN(const auto MappedMem, Self.importDecl(OriginSnap, MemDef));
                Copy.KnownDeductibleMembers.push_back(MappedMem);
            }
            Consumer.storeTemplateSkeleton(ConsumerDef, std::move(Copy));
        }

        // Validated extend detail.
        if (const sema::ValidatedExtend* UpExt = UpSess.findValidatedExtend(OriginDef))
        {
            sema::ValidatedExtend Copy = *UpExt;
            Copy.ExtendDef = ConsumerDef;
            if (UpExt->ConcreteTargetType.valid())
            {
                INK_TRY_ASSIGN(Copy.ConcreteTargetType, Self.importType(OriginSnap, UpExt->ConcreteTargetType));
            }
            if (UpExt->Template != nullptr)
            {
                Copy.Template = Consumer.findTemplateSkeleton(ConsumerDef);
            }
            Consumer.storeValidatedExtend(ConsumerDef, std::move(Copy));
        }

        // Non-generic nominal type metadata & layout, plus pre-bound template shapes (e.g. Task/Generator/AsyncGenerator).
        if (UpHdr->Kind == sema::SemDeclKind::Struct || UpHdr->Kind == sema::SemDeclKind::Class || UpHdr->Kind == sema::SemDeclKind::Union || UpHdr->Kind == sema::SemDeclKind::Enum || UpHdr->Kind == sema::SemDeclKind::Interface)
        {
            if (UpSess.wellKnownItems().identify(OriginDef) == sema::WellKnownItemKind::StringType)
            {
                Consumer.typeTable().bindBuiltinStringDef(ConsumerDef);
                INK_TRY_ASSIGN(const auto MappedStr, Self.importType(OriginSnap, UpSess.typeTable().builtinString()));
                static_cast<void>(MappedStr);
            }
            else if (const auto UpNom = UpSess.typeTable().findNominal(OriginDef); UpNom.has_value())
            {
                if (!UpHdr->IsTemplate || UpSess.layoutTable().findNominalInfo(*UpNom) != nullptr)
                {
                    INK_TRY_ASSIGN(const auto MappedNom, Self.importType(OriginSnap, *UpNom));
                    static_cast<void>(MappedNom);
                }
            }
        }

        // Evaluatable HIR body (for concrete functions/methods/constructors/deinits).
        if (!UpHdr->IsTemplate)
        {
            const auto UpBodyKey = UpSess.functionBodyKey(OriginDef);
            if (const hir::HirFuncBody* UpBody = UpSess.findLoweredBody(UpBodyKey))
            {
                INK_TRY_ASSIGN(const auto* MappedBody, Self.importFuncBody(OriginSnap, UpBody));
                if (MappedBody != nullptr)
                {
                    Consumer.registerLoweredBody(Consumer.functionBodyKey(ConsumerDef), MappedBody);
                }
            }
        }

        return {};
    }

    std::expected<hir::ConstructPlan, sema::ModuleLoadError> CrossSessionIdentityMap::ImplState::cloneConstructPlan(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::ConstructPlan& Plan)
    {
        hir::ConstructPlan Out = Plan;
        if (Plan.ConstructedType.valid())
        {
            INK_TRY_ASSIGN(Out.ConstructedType, Self.importType(Snap, Plan.ConstructedType));
        }
        INK_TRY_ASSIGN(Out.SelectedCtorOrCopy, remapMethodRef(Self, Snap, Plan.SelectedCtorOrCopy));
        std::vector<hir::ResolvedMethodRef> Hooks;
        Hooks.reserve(Plan.InitHooksToRun.size());
        for (const auto& H : Plan.InitHooksToRun)
        {
            INK_TRY_ASSIGN(const auto MappedH, remapMethodRef(Self, Snap, H));
            Hooks.push_back(MappedH);
        }
        Out.InitHooksToRun = Consumer.hirArena().copySlice<hir::ResolvedMethodRef>(Hooks);
        return Out;
    }

    std::expected<hir::AssignmentUpdate, sema::ModuleLoadError> CrossSessionIdentityMap::ImplState::cloneAssignUpdate(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::AssignmentUpdate& Update)
    {
        hir::AssignmentUpdate Out;
        Out.Kind = Update.Kind;
        INK_TRY_ASSIGN(Out.Method, remapMethodRef(Self, Snap, Update.Method));
        std::vector<hir::AssignmentUpdate> Elems;
        Elems.reserve(Update.Elements.size());
        for (const auto& E : Update.Elements)
        {
            INK_TRY_ASSIGN(const auto MappedE, cloneAssignUpdate(Self, Snap, E));
            Elems.push_back(MappedE);
        }
        Out.Elements = Consumer.hirArena().copySlice<hir::AssignmentUpdate>(Elems);
        return Out;
    }

    std::expected<const hir::HirExpr*, sema::ModuleLoadError> CrossSessionIdentityMap::ImplState::cloneExpr(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::HirExpr* Expr, std::unordered_map<const hir::HirExpr*, const hir::HirExpr*>& ExprMap)
    {
        if (Expr == nullptr)
        {
            return nullptr;
        }
        if (const auto It = ExprMap.find(Expr); It != ExprMap.end())
        {
            return It->second;
        }
        INK_TRY_ASSIGN(const hir::TypeId Ty, Self.importType(Snap, Expr->type()));
        const core::SourceId Src = importSource(Snap, Expr->source());
        const core::SourceRange Spn = Expr->span();
        INK_TRY_ASSIGN(const auto Orig, importHirOrigin(Self, Snap, Expr->origin()));
        auto& Arena = Consumer.hirArena();

        const auto CloneDest = [&](const hir::HirDestination& D) -> std::expected<hir::HirDestination, sema::ModuleLoadError>
        {
            if (D.isPlace())
            {
                INK_TRY_ASSIGN(const auto* P, cloneExpr(Self, Snap, D.placeExpr(), ExprMap));
                return hir::HirDestination::place(P);
            }
            return D;
        };

        const auto CloneExprList = [&](std::span<const hir::HirExpr* const> List) -> std::expected<std::span<const hir::HirExpr* const>, sema::ModuleLoadError>
        {
            std::vector<const hir::HirExpr*> Out;
            Out.reserve(List.size());
            for (const auto* E : List)
            {
                INK_TRY_ASSIGN(const auto* CE, cloneExpr(Self, Snap, E, ExprMap));
                Out.push_back(CE);
            }
            return Arena.copySlice<const hir::HirExpr*>(Out);
        };

        const hir::HirExpr* Result = nullptr;
        switch (Expr->kind())
        {
        case hir::HirExprKind::ConstVal:
            {
                const auto& E = *hir::cast<hir::HirConstValExpr>(Expr);
                auto* N = Arena.create<hir::HirConstValExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Value, Self.importConstVal(Snap, E.Value));
                Result = N;
                break;
            }
        case hir::HirExprKind::SlotRef:
            {
                const auto& E = *hir::cast<hir::HirSlotRefExpr>(Expr);
                auto* N = Arena.create<hir::HirSlotRefExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->Slot = E.Slot;
                Result = N;
                break;
            }
        case hir::HirExprKind::GlobalRef:
            {
                const auto& E = *hir::cast<hir::HirGlobalRefExpr>(Expr);
                auto* N = Arena.create<hir::HirGlobalRefExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->GlobalDef, Self.importDecl(Snap, E.GlobalDef));
                INK_TRY_ASSIGN(N->HostInstance, Self.importMonomorphKey(Snap, E.HostInstance));
                Result = N;
                break;
            }
        case hir::HirExprKind::FuncRef:
            {
                const auto& E = *hir::cast<hir::HirFuncRefExpr>(Expr);
                auto* N = Arena.create<hir::HirFuncRefExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->FuncDef, Self.importDecl(Snap, E.FuncDef));
                INK_TRY_ASSIGN(N->InstanceKey, Self.importMonomorphKey(Snap, E.InstanceKey));
                Result = N;
                break;
            }
        case hir::HirExprKind::FieldAccess:
            {
                const auto& E = *hir::cast<hir::HirFieldAccessExpr>(Expr);
                auto* N = Arena.create<hir::HirFieldAccessExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Base, cloneExpr(Self, Snap, E.Base, ExprMap));
                N->FieldIndex = E.FieldIndex;
                Result = N;
                break;
            }
        case hir::HirExprKind::TupleElement:
            {
                const auto& E = *hir::cast<hir::HirTupleElementExpr>(Expr);
                auto* N = Arena.create<hir::HirTupleElementExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Base, cloneExpr(Self, Snap, E.Base, ExprMap));
                N->ElementIndex = E.ElementIndex;
                Result = N;
                break;
            }
        case hir::HirExprKind::ArrayOrSliceIndex:
            {
                const auto& E = *hir::cast<hir::HirArrayOrSliceIndexExpr>(Expr);
                auto* N = Arena.create<hir::HirArrayOrSliceIndexExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Base, cloneExpr(Self, Snap, E.Base, ExprMap));
                INK_TRY_ASSIGN(N->IndexExpr, cloneExpr(Self, Snap, E.IndexExpr, ExprMap));
                N->Unchecked = E.Unchecked;
                Result = N;
                break;
            }
        case hir::HirExprKind::SliceRange:
            {
                const auto& E = *hir::cast<hir::HirSliceRangeExpr>(Expr);
                auto* N = Arena.create<hir::HirSliceRangeExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Base, cloneExpr(Self, Snap, E.Base, ExprMap));
                INK_TRY_ASSIGN(N->StartExpr, cloneExpr(Self, Snap, E.StartExpr, ExprMap));
                INK_TRY_ASSIGN(N->EndExpr, cloneExpr(Self, Snap, E.EndExpr, ExprMap));
                N->Inclusive = E.Inclusive;
                Result = N;
                break;
            }
        case hir::HirExprKind::Deref:
            {
                const auto& E = *hir::cast<hir::HirDerefExpr>(Expr);
                auto* N = Arena.create<hir::HirDerefExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->PtrExpr, cloneExpr(Self, Snap, E.PtrExpr, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::BindRef:
            {
                const auto& E = *hir::cast<hir::HirBindRefExpr>(Expr);
                auto* N = Arena.create<hir::HirBindRefExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->TargetPlace, cloneExpr(Self, Snap, E.TargetPlace, ExprMap));
                N->IsConstRef = E.IsConstRef;
                Result = N;
                break;
            }
        case hir::HirExprKind::MoveSlot:
            {
                const auto& E = *hir::cast<hir::HirMoveSlotExpr>(Expr);
                auto* N = Arena.create<hir::HirMoveSlotExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->Slot = E.Slot;
                N->PartialMovePath = Arena.copySlice<hir::PartialMoveStep>(E.PartialMovePath);
                Result = N;
                break;
            }
        case hir::HirExprKind::AddressOf:
            {
                const auto& E = *hir::cast<hir::HirAddressOfExpr>(Expr);
                auto* N = Arena.create<hir::HirAddressOfExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->PlaceExpr, cloneExpr(Self, Snap, E.PlaceExpr, ExprMap));
                N->IsDirectUnionFieldAddr = E.IsDirectUnionFieldAddr;
                Result = N;
                break;
            }
        case hir::HirExprKind::UnaryArith:
            {
                const auto& E = *hir::cast<hir::HirUnaryArithExpr>(Expr);
                auto* N = Arena.create<hir::HirUnaryArithExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->Op = E.Op;
                INK_TRY_ASSIGN(N->Operand, cloneExpr(Self, Snap, E.Operand, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::BinaryArith:
            {
                const auto& E = *hir::cast<hir::HirBinaryArithExpr>(Expr);
                auto* N = Arena.create<hir::HirBinaryArithExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->Op = E.Op;
                INK_TRY_ASSIGN(N->Lhs, cloneExpr(Self, Snap, E.Lhs, ExprMap));
                INK_TRY_ASSIGN(N->Rhs, cloneExpr(Self, Snap, E.Rhs, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::ShortCircuitLogical:
            {
                const auto& E = *hir::cast<hir::HirShortCircuitLogicalExpr>(Expr);
                auto* N = Arena.create<hir::HirShortCircuitLogicalExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->Op = E.Op;
                INK_TRY_ASSIGN(N->Lhs, cloneExpr(Self, Snap, E.Lhs, ExprMap));
                INK_TRY_ASSIGN(N->Rhs, cloneExpr(Self, Snap, E.Rhs, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::Cast:
            {
                const auto& E = *hir::cast<hir::HirCastExpr>(Expr);
                auto* N = Arena.create<hir::HirCastExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->CastKind = E.CastKind;
                INK_TRY_ASSIGN(N->Operand, cloneExpr(Self, Snap, E.Operand, ExprMap));
                if (E.TestedTargetType.valid())
                {
                    INK_TRY_ASSIGN(N->TestedTargetType, Self.importType(Snap, E.TestedTargetType));
                }
                Result = N;
                break;
            }
        case hir::HirExprKind::CheckCast:
            {
                const auto& E = *hir::cast<hir::HirCheckCastExpr>(Expr);
                auto* N = Arena.create<hir::HirCheckCastExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Operand, cloneExpr(Self, Snap, E.Operand, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::Call:
            {
                const auto& E = *hir::cast<hir::HirCallExpr>(Expr);
                hir::HirCallDesc Desc;
                Desc.ResultType = Ty;
                Desc.Category = Expr->category();
                Desc.IsUnalignedPacked = Expr->isUnalignedPacked();
                Desc.Span = Spn;
                Desc.SretTargetKind = E.SretTargetKind;
                Desc.IsNoReturn = E.IsNoReturn;
                if (const auto* Direct = E.directTarget())
                {
                    hir::HirDirectCallTarget DT;
                    INK_TRY_ASSIGN(DT.Callee, Self.importDecl(Snap, Direct->Callee));
                    INK_TRY_ASSIGN(DT.Instance, Self.importMonomorphKey(Snap, Direct->Instance));
                    INK_TRY_ASSIGN(DT.Receiver, cloneExpr(Self, Snap, Direct->Receiver, ExprMap));
                    Desc.Target = DT;
                }
                else if (const auto* Indirect = E.indirectTarget())
                {
                    hir::HirIndirectCallTarget IT = *Indirect;
                    INK_TRY_ASSIGN(IT.Callee, cloneExpr(Self, Snap, Indirect->Callee, ExprMap));
                    Desc.Target = IT;
                }
                else if (const auto* Virtual = E.virtualTarget())
                {
                    hir::HirVirtualCallTarget VT = *Virtual;
                    INK_TRY_ASSIGN(VT.Receiver, cloneExpr(Self, Snap, Virtual->Receiver, ExprMap));
                    if (Virtual->InterfaceType.has_value())
                    {
                        INK_TRY_ASSIGN(const auto MappedIf, Self.importType(Snap, *Virtual->InterfaceType));
                        VT.InterfaceType = MappedIf;
                    }
                    Desc.Target = VT;
                }
                else if (const auto* Intr = E.intrinsicTarget())
                {
                    hir::HirIntrinsicCallTarget IT = *Intr;
                    if (Intr->TargetType.valid())
                    {
                        INK_TRY_ASSIGN(IT.TargetType, Self.importType(Snap, Intr->TargetType));
                    }
                    INK_TRY_ASSIGN(IT.ElementInit, cloneExpr(Self, Snap, Intr->ElementInit, ExprMap));
                    if (Intr->DirectCallee.valid())
                    {
                        INK_TRY_ASSIGN(IT.DirectCallee, Self.importDecl(Snap, Intr->DirectCallee));
                    }
                    INK_TRY_ASSIGN(IT.CalleeInstance, Self.importMonomorphKey(Snap, Intr->CalleeInstance));
                    Desc.Target = IT;
                }
                INK_TRY_ASSIGN(Desc.OrderedEvalArgs, CloneExprList(E.OrderedEvalArgs));
                Desc.ParamToEvalOrderMap = Arena.copySlice<std::uint32_t>(E.ParamToEvalOrderMap);
                Desc.VariadicEvalIndices = Arena.copySlice<std::uint32_t>(E.VariadicEvalIndices);
                INK_TRY_ASSIGN(Desc.SretDestination, CloneDest(E.SretDestination));
                Result = Arena.create<hir::HirCallExpr>(Desc, Src, Orig);
                break;
            }
        case hir::HirExprKind::Construct:
            {
                const auto& E = *hir::cast<hir::HirConstructExpr>(Expr);
                auto* N = Arena.create<hir::HirConstructExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Plan, cloneConstructPlan(Self, Snap, E.Plan));
                INK_TRY_ASSIGN(N->Destination, CloneDest(E.Destination));
                N->ArrayMode = E.ArrayMode;
                N->ArrayProjections = Arena.copySlice<hir::HirArrayProjection>(E.ArrayProjections);
                INK_TRY_ASSIGN(N->OrderedEvalArgs, CloneExprList(E.OrderedEvalArgs));
                N->ParamToEvalOrderMap = Arena.copySlice<std::uint32_t>(E.ParamToEvalOrderMap);
                Result = N;
                break;
            }
        case hir::HirExprKind::HeapNew:
            {
                const auto& E = *hir::cast<hir::HirHeapNewExpr>(Expr);
                auto* N = Arena.create<hir::HirHeapNewExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Plan, cloneConstructPlan(Self, Snap, E.Plan));
                INK_TRY_ASSIGN(N->OrderedEvalArgs, CloneExprList(E.OrderedEvalArgs));
                N->ParamToEvalOrderMap = Arena.copySlice<std::uint32_t>(E.ParamToEvalOrderMap);
                Result = N;
                break;
            }
        case hir::HirExprKind::PlacementNew:
            {
                const auto& E = *hir::cast<hir::HirPlacementNewExpr>(Expr);
                auto* N = Arena.create<hir::HirPlacementNewExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Plan, cloneConstructPlan(Self, Snap, E.Plan));
                INK_TRY_ASSIGN(N->PlacementAddress, cloneExpr(Self, Snap, E.PlacementAddress, ExprMap));
                N->IsDirectUnionFieldAddr = E.IsDirectUnionFieldAddr;
                INK_TRY_ASSIGN(N->OrderedEvalArgs, CloneExprList(E.OrderedEvalArgs));
                N->ParamToEvalOrderMap = Arena.copySlice<std::uint32_t>(E.ParamToEvalOrderMap);
                Result = N;
                break;
            }
        case hir::HirExprKind::HeapDelete:
            {
                const auto& E = *hir::cast<hir::HirHeapDeleteExpr>(Expr);
                auto* N = Arena.create<hir::HirHeapDeleteExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->PtrExpr, cloneExpr(Self, Snap, E.PtrExpr, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::MovePlace:
            {
                const auto& E = *hir::cast<hir::HirMovePlaceExpr>(Expr);
                auto* N = Arena.create<hir::HirMovePlaceExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->PlaceExpr, cloneExpr(Self, Snap, E.PlaceExpr, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::ExplicitDeinit:
            {
                const auto& E = *hir::cast<hir::HirExplicitDeinitExpr>(Expr);
                auto* N = Arena.create<hir::HirExplicitDeinitExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->PlaceExpr, cloneExpr(Self, Snap, E.PlaceExpr, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::MakeClosure:
            {
                const auto& E = *hir::cast<hir::HirMakeClosureExpr>(Expr);
                auto* N = Arena.create<hir::HirMakeClosureExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Destination, CloneDest(E.Destination));
                INK_TRY_ASSIGN(N->CaptureInits, CloneExprList(E.CaptureInits));
                Result = N;
                break;
            }
        case hir::HirExprKind::DynamicReflectQuery:
            {
                const auto& E = *hir::cast<hir::HirDynamicReflectQueryExpr>(Expr);
                auto* N = Arena.create<hir::HirDynamicReflectQueryExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->QueryKind = E.QueryKind;
                INK_TRY_ASSIGN(N->Operand, cloneExpr(Self, Snap, E.Operand, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::EvalQuote:
            {
                const auto& E = *hir::cast<hir::HirEvalQuoteExpr>(Expr);
                auto* N = Arena.create<hir::HirEvalQuoteExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->SlotKind = E.SlotKind;
                const std::pair<std::uint64_t, std::uint64_t> TplKey{Snap.identity().SnapshotId, E.QuoteTemplateId};
                if (const auto It = QuoteTemplateForward.find(TplKey); It != QuoteTemplateForward.end())
                {
                    N->QuoteTemplateId = It->second;
                }
                else if (const sema::QuoteTemplateRecord* UpTpl = Snap.session().findQuoteTemplate(E.QuoteTemplateId))
                {
                    sema::QuoteTemplateRecord Copy = *UpTpl;
                    Copy.Source = importSource(Snap, UpTpl->Source);
                    INK_TRY_ASSIGN(Copy.DefinitionHygiene, Self.importHygiene(Snap, UpTpl->DefinitionHygiene));
                    if (UpTpl->OriginModule.valid())
                    {
                        INK_TRY_ASSIGN(Copy.OriginModule, resolveConsumerModuleForOrigin(Snap, UpTpl->OriginModule));
                    }
                    INK_TRY_ASSIGN(Copy.Tokens, importQuoteTokens(Self, Snap, UpTpl->Tokens));
                    const std::uint32_t NewTplId = Consumer.registerQuoteTemplate(std::move(Copy));
                    QuoteTemplateForward.emplace(TplKey, NewTplId);
                    N->QuoteTemplateId = NewTplId;
                }
                else
                {
                    return std::unexpected(sema::ModuleLoadError{sema::ModuleLoadErrorKind::InvalidRecordPayload, "missing quote template"});
                }
                std::vector<hir::HirQuoteArg> Args;
                for (const auto& A : E.OrderedArgs)
                {
                    hir::HirQuoteArg Copy = A;
                    INK_TRY_ASSIGN(Copy.Expr, cloneExpr(Self, Snap, A.Expr, ExprMap));
                    Args.push_back(Copy);
                }
                N->OrderedArgs = Arena.copySlice<hir::HirQuoteArg>(Args);
                Result = N;
                break;
            }
        case hir::HirExprKind::ConstructMetaType:
            {
                const auto& E = *hir::cast<hir::HirConstructMetaTypeExpr>(Expr);
                auto* N = Arena.create<hir::HirConstructMetaTypeExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->ConstructKind = E.ConstructKind;
                N->Qual = E.Qual;
                N->IsCVariadic = E.IsCVariadic;
                if (E.TemplateDef.valid())
                {
                    INK_TRY_ASSIGN(N->TemplateDef, Self.importDecl(Snap, E.TemplateDef));
                }
                INK_TRY_ASSIGN(N->ParentMetaTypeExpr, cloneExpr(Self, Snap, E.ParentMetaTypeExpr, ExprMap));
                N->FuncAbi = E.FuncAbi;
                N->FuncSpelling = E.FuncSpelling;
                INK_TRY_ASSIGN(N->TypeOrValueOperands, CloneExprList(E.TypeOrValueOperands));
                N->ParamIndexMap = Arena.copySlice<std::uint32_t>(E.ParamIndexMap);
                Result = N;
                break;
            }
        case hir::HirExprKind::MetaTypeIs:
            {
                const auto& E = *hir::cast<hir::HirMetaTypeIsExpr>(Expr);
                auto* N = Arena.create<hir::HirMetaTypeIsExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->LhsTypeExpr, cloneExpr(Self, Snap, E.LhsTypeExpr, ExprMap));
                INK_TRY_ASSIGN(N->RhsTypeExpr, cloneExpr(Self, Snap, E.RhsTypeExpr, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::ComptimeTypeQuery:
            {
                const auto& E = *hir::cast<hir::HirComptimeTypeQueryExpr>(Expr);
                auto* N = Arena.create<hir::HirComptimeTypeQueryExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->QueryKind = E.QueryKind;
                INK_TRY_ASSIGN(N->TypeExpr, cloneExpr(Self, Snap, E.TypeExpr, ExprMap));
                if (const auto MappedM = resolveConsumerModuleForOrigin(Snap, sema::ModuleId{E.QueryingModuleIndex}))
                {
                    N->QueryingModuleIndex = MappedM->Index;
                }
                if (E.TemplateDefModuleIndex.has_value())
                {
                    if (const auto MappedT = resolveConsumerModuleForOrigin(Snap, sema::ModuleId{*E.TemplateDefModuleIndex}))
                    {
                        N->TemplateDefModuleIndex = MappedT->Index;
                    }
                }
                Result = N;
                break;
            }
        case hir::HirExprKind::CompileDiag:
            {
                const auto& E = *hir::cast<hir::HirCompileDiagExpr>(Expr);
                auto* N = Arena.create<hir::HirCompileDiagExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->IsWarning = E.IsWarning;
                INK_TRY_ASSIGN(N->MessageExpr, cloneExpr(Self, Snap, E.MessageExpr, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::Conditional:
            {
                const auto& E = *hir::cast<hir::HirConditionalExpr>(Expr);
                auto* N = Arena.create<hir::HirConditionalExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Cond, cloneExpr(Self, Snap, E.Cond, ExprMap));
                INK_TRY_ASSIGN(N->ThenExpr, cloneExpr(Self, Snap, E.ThenExpr, ExprMap));
                INK_TRY_ASSIGN(N->ElseExpr, cloneExpr(Self, Snap, E.ElseExpr, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::StmtExpr:
            {
                const auto& E = *hir::cast<hir::HirStmtExpr>(Expr);
                auto* N = Arena.create<hir::HirStmtExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(const auto* Blk, cloneStmt(Self, Snap, E.Block, ExprMap));
                N->Block = hir::cast<hir::HirBlockStmt>(Blk);
                INK_TRY_ASSIGN(N->ResultExpr, cloneExpr(Self, Snap, E.ResultExpr, ExprMap));
                Result = N;
                break;
            }
        case hir::HirExprKind::Await:
            {
                const auto& E = *hir::cast<hir::HirAwaitExpr>(Expr);
                auto* N = Arena.create<hir::HirAwaitExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Operand, cloneExpr(Self, Snap, E.Operand, ExprMap));
                N->TaskSlot = E.TaskSlot;
                N->SuspendId = E.SuspendId;
                Result = N;
                break;
            }
        case hir::HirExprKind::GeneratorNext:
            {
                const auto& E = *hir::cast<hir::HirGeneratorNextExpr>(Expr);
                auto* N = Arena.create<hir::HirGeneratorNextExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->SelfSlot = E.SelfSlot;
                INK_TRY_ASSIGN(N->TaskCtor, remapMethodRef(Self, Snap, E.TaskCtor));
                INK_TRY_ASSIGN(N->EmptyCtor, remapMethodRef(Self, Snap, E.EmptyCtor));
                INK_TRY_ASSIGN(N->ValueCtor, remapMethodRef(Self, Snap, E.ValueCtor));
                Result = N;
                break;
            }
        case hir::HirExprKind::Trap:
            {
                const auto& E = *hir::cast<hir::HirTrapExpr>(Expr);
                auto* N = Arena.create<hir::HirTrapExpr>(Expr->kind(), Ty, Expr->category(), Expr->isUnalignedPacked(), Src, Spn, Orig);
                N->TrapKind = E.TrapKind;
                Result = N;
                break;
            }
        }
        ExprMap.emplace(Expr, Result);
        return Result;
    }

    std::expected<const hir::HirStmt*, sema::ModuleLoadError> CrossSessionIdentityMap::ImplState::cloneStmt(CrossSessionIdentityMap& Self, const CheckedPackage& Snap, const hir::HirStmt* Stmt, std::unordered_map<const hir::HirExpr*, const hir::HirExpr*>& ExprMap)
    {
        if (Stmt == nullptr)
        {
            return nullptr;
        }
        const core::SourceId Src = importSource(Snap, Stmt->source());
        const core::SourceRange Spn = Stmt->span();
        INK_TRY_ASSIGN(const auto Orig, importHirOrigin(Self, Snap, Stmt->origin()));
        auto& Arena = Consumer.hirArena();

        const auto CloneStmtList = [&](std::span<const hir::HirStmt* const> List) -> std::expected<std::span<const hir::HirStmt* const>, sema::ModuleLoadError>
        {
            std::vector<const hir::HirStmt*> Out;
            Out.reserve(List.size());
            for (const auto* S : List)
            {
                INK_TRY_ASSIGN(const auto* CS, cloneStmt(Self, Snap, S, ExprMap));
                Out.push_back(CS);
            }
            return Arena.copySlice<const hir::HirStmt*>(Out);
        };

        switch (Stmt->kind())
        {
        case hir::HirStmtKind::Block:
            {
                const auto& S = *hir::cast<hir::HirBlockStmt>(Stmt);
                auto* N = Arena.create<hir::HirBlockStmt>(Stmt->kind(), Src, Spn, Orig);
                N->Scope = S.Scope;
                N->BreakTargetId = S.BreakTargetId;
                INK_TRY_ASSIGN(N->Statements, CloneStmtList(S.Statements));
                return N;
            }
        case hir::HirStmtKind::SlotInit:
            {
                const auto& S = *hir::cast<hir::HirSlotInitStmt>(Stmt);
                auto* N = Arena.create<hir::HirSlotInitStmt>(Stmt->kind(), Src, Spn, Orig);
                N->Slot = S.Slot;
                INK_TRY_ASSIGN(N->InitValue, cloneExpr(Self, Snap, S.InitValue, ExprMap));
                N->StmtTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.StmtTemporaries);
                N->RetainDirectBorrow = S.RetainDirectBorrow;
                return N;
            }
        case hir::HirStmtKind::Assign:
            {
                const auto& S = *hir::cast<hir::HirAssignStmt>(Stmt);
                auto* N = Arena.create<hir::HirAssignStmt>(Stmt->kind(), Src, Spn, Orig);
                N->Mode = S.Mode;
                INK_TRY_ASSIGN(N->Target, cloneExpr(Self, Snap, S.Target, ExprMap));
                INK_TRY_ASSIGN(N->Value, cloneExpr(Self, Snap, S.Value, ExprMap));
                if (S.OriginalSourceType.valid())
                {
                    INK_TRY_ASSIGN(N->OriginalSourceType, Self.importType(Snap, S.OriginalSourceType));
                }
                N->BorrowsOwnedSubobject = S.BorrowsOwnedSubobject;
                N->Plan.Init = S.Plan.Init;
                INK_TRY_ASSIGN(N->Plan.CopyCtorMethod, remapMethodRef(Self, Snap, S.Plan.CopyCtorMethod));
                INK_TRY_ASSIGN(N->Plan.Update, cloneAssignUpdate(Self, Snap, S.Plan.Update));
                N->Plan.OwnedSourceSlot = S.Plan.OwnedSourceSlot;
                N->Plan.TargetDropFlag = S.Plan.TargetDropFlag;
                N->CompoundOp = S.CompoundOp;
                N->OriginalSourceCategory = S.OriginalSourceCategory;
                N->StmtTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.StmtTemporaries);
                return N;
            }
        case hir::HirStmtKind::Expr:
            {
                const auto& S = *hir::cast<hir::HirExprStmt>(Stmt);
                auto* N = Arena.create<hir::HirExprStmt>(Stmt->kind(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Expr, cloneExpr(Self, Snap, S.Expr, ExprMap));
                N->StmtTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.StmtTemporaries);
                return N;
            }
        case hir::HirStmtKind::SetDropFlag:
            {
                const auto& S = *hir::cast<hir::HirSetDropFlagStmt>(Stmt);
                auto* N = Arena.create<hir::HirSetDropFlagStmt>(Stmt->kind(), Src, Spn, Orig);
                N->Flag = S.Flag;
                N->Value = S.Value;
                return N;
            }
        case hir::HirStmtKind::If:
            {
                const auto& S = *hir::cast<hir::HirIfStmt>(Stmt);
                auto* N = Arena.create<hir::HirIfStmt>(Stmt->kind(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Cond, cloneExpr(Self, Snap, S.Cond, ExprMap));
                N->CondTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.CondTemporaries);
                INK_TRY_ASSIGN(const auto* T, cloneStmt(Self, Snap, S.ThenBlock, ExprMap));
                INK_TRY_ASSIGN(const auto* E, cloneStmt(Self, Snap, S.ElseBlock, ExprMap));
                N->ThenBlock = hir::cast<hir::HirBlockStmt>(T);
                N->ElseBlock = E ? hir::cast<hir::HirBlockStmt>(E) : nullptr;
                return N;
            }
        case hir::HirStmtKind::While:
            {
                const auto& S = *hir::cast<hir::HirWhileStmt>(Stmt);
                auto* N = Arena.create<hir::HirWhileStmt>(Stmt->kind(), Src, Spn, Orig);
                N->OuterScope = S.OuterScope;
                INK_TRY_ASSIGN(N->Cond, cloneExpr(Self, Snap, S.Cond, ExprMap));
                N->CondTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.CondTemporaries);
                N->CondIsLiteralTrue = S.CondIsLiteralTrue;
                INK_TRY_ASSIGN(const auto* B, cloneStmt(Self, Snap, S.BodyBlock, ExprMap));
                N->BodyBlock = hir::cast<hir::HirBlockStmt>(B);
                N->LoopTargetId = S.LoopTargetId;
                return N;
            }
        case hir::HirStmtKind::DoWhile:
            {
                const auto& S = *hir::cast<hir::HirDoWhileStmt>(Stmt);
                auto* N = Arena.create<hir::HirDoWhileStmt>(Stmt->kind(), Src, Spn, Orig);
                N->OuterScope = S.OuterScope;
                INK_TRY_ASSIGN(const auto* B, cloneStmt(Self, Snap, S.BodyBlock, ExprMap));
                N->BodyBlock = hir::cast<hir::HirBlockStmt>(B);
                INK_TRY_ASSIGN(N->Cond, cloneExpr(Self, Snap, S.Cond, ExprMap));
                N->CondTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.CondTemporaries);
                N->CondIsLiteralTrue = S.CondIsLiteralTrue;
                N->LoopTargetId = S.LoopTargetId;
                return N;
            }
        case hir::HirStmtKind::ForClassic:
            {
                const auto& S = *hir::cast<hir::HirForClassicStmt>(Stmt);
                auto* N = Arena.create<hir::HirForClassicStmt>(Stmt->kind(), Src, Spn, Orig);
                N->InitScope = S.InitScope;
                INK_TRY_ASSIGN(N->InitStmts, CloneStmtList(S.InitStmts));
                INK_TRY_ASSIGN(N->Cond, cloneExpr(Self, Snap, S.Cond, ExprMap));
                N->CondTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.CondTemporaries);
                N->CondIsLiteralTrue = S.CondIsLiteralTrue;
                INK_TRY_ASSIGN(const auto* B, cloneStmt(Self, Snap, S.BodyBlock, ExprMap));
                INK_TRY_ASSIGN(const auto* St, cloneStmt(Self, Snap, S.StepBlock, ExprMap));
                N->BodyBlock = hir::cast<hir::HirBlockStmt>(B);
                N->StepBlock = St ? hir::cast<hir::HirBlockStmt>(St) : nullptr;
                N->LoopTargetId = S.LoopTargetId;
                return N;
            }
        case hir::HirStmtKind::Switch:
            {
                const auto& S = *hir::cast<hir::HirSwitchStmt>(Stmt);
                auto* N = Arena.create<hir::HirSwitchStmt>(Stmt->kind(), Src, Spn, Orig);
                N->InitScope = S.InitScope;
                INK_TRY_ASSIGN(N->InitStmts, CloneStmtList(S.InitStmts));
                N->ScrutineeScope = S.ScrutineeScope;
                INK_TRY_ASSIGN(N->Scrutinee, cloneExpr(Self, Snap, S.Scrutinee, ExprMap));
                N->IsStringSwitch = S.IsStringSwitch;
                N->CasesCoverFullDomain = S.CasesCoverFullDomain;
                std::vector<hir::HirSwitchArm> Arms;
                for (const auto& Arm : S.Arms)
                {
                    std::vector<hir::HirSwitchPattern> Pats;
                    for (const auto& Pat : Arm.Patterns)
                    {
                        hir::HirSwitchPattern PC = Pat;
                        INK_TRY_ASSIGN(PC.LowOrSingle, Self.importConstVal(Snap, Pat.LowOrSingle));
                        INK_TRY_ASSIGN(PC.HighBound, Self.importConstVal(Snap, Pat.HighBound));
                        Pats.push_back(PC);
                    }
                    INK_TRY_ASSIGN(const auto* AB, cloneStmt(Self, Snap, Arm.Body, ExprMap));
                    Arms.push_back(hir::HirSwitchArm{Arena.copySlice<hir::HirSwitchPattern>(Pats), AB ? hir::cast<hir::HirBlockStmt>(AB) : nullptr});
                }
                N->Arms = Arena.copySlice<hir::HirSwitchArm>(Arms);
                INK_TRY_ASSIGN(const auto* DB, cloneStmt(Self, Snap, S.DefaultBlock, ExprMap));
                N->DefaultBlock = DB ? hir::cast<hir::HirBlockStmt>(DB) : nullptr;
                N->SwitchTargetId = S.SwitchTargetId;
                return N;
            }
        case hir::HirStmtKind::Yield:
            {
                const auto& S = *hir::cast<hir::HirYieldStmt>(Stmt);
                auto* N = Arena.create<hir::HirYieldStmt>(Stmt->kind(), Src, Spn, Orig);
                INK_TRY_ASSIGN(N->Value, cloneExpr(Self, Snap, S.Value, ExprMap));
                N->SuspendId = S.SuspendId;
                N->StmtTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.StmtTemporaries);
                return N;
            }
        case hir::HirStmtKind::Return:
            {
                const auto& S = *hir::cast<hir::HirReturnStmt>(Stmt);
                auto* N = Arena.create<hir::HirReturnStmt>(Stmt->kind(), Src, Spn, Orig);
                N->FromScope = S.FromScope;
                INK_TRY_ASSIGN(N->Value, cloneExpr(Self, Snap, S.Value, ExprMap));
                N->TransferKind = S.TransferKind;
                INK_TRY_ASSIGN(N->CopyCtorMethod, remapMethodRef(Self, Snap, S.CopyCtorMethod));
                N->StmtTemporaries = Arena.copySlice<hir::StmtTemporaryCleanup>(S.StmtTemporaries);
                return N;
            }
        case hir::HirStmtKind::Break:
        case hir::HirStmtKind::Continue:
            {
                const auto& S = *hir::cast<hir::HirJumpStmt>(Stmt);
                auto* N = Arena.create<hir::HirJumpStmt>(Stmt->kind(), Src, Spn, Orig);
                N->FromScope = S.FromScope;
                N->TargetScope = S.TargetScope;
                N->TargetLoopOrSwitchId = S.TargetLoopOrSwitchId;
                return N;
            }
        case hir::HirStmtKind::DeferReg:
            {
                const auto& S = *hir::cast<hir::HirDeferRegStmt>(Stmt);
                auto* N = Arena.create<hir::HirDeferRegStmt>(Stmt->kind(), Src, Spn, Orig);
                N->Scope = S.Scope;
                N->ActionIndex = S.ActionIndex;
                return N;
            }
        case hir::HirStmtKind::RollbackClassVptr:
            {
                const auto& S = *hir::cast<hir::HirRollbackClassVptrStmt>(Stmt);
                auto* N = Arena.create<hir::HirRollbackClassVptrStmt>(Stmt->kind(), Src, Spn, Orig);
                N->SelfSlot = S.SelfSlot;
                if (S.TargetBaseClass.valid())
                {
                    INK_TRY_ASSIGN(N->TargetBaseClass, Self.importType(Snap, S.TargetBaseClass));
                }
                return N;
            }
        case hir::HirStmtKind::Unreachable:
            return Arena.create<hir::HirUnreachableStmt>(Stmt->kind(), Src, Spn, Orig);
        }
        return nullptr;
    }

    std::expected<const hir::HirFuncBody*, sema::ModuleLoadError> CrossSessionIdentityMap::importFuncBody(const CheckedPackage& SourceSnapshot, const hir::HirFuncBody* UpstreamBody)
    {
        // The adapter imports interpretable bodies only. Coroutine plans own frame-local
        // edges which cannot be installed in the consumer as an ordinary finalized body.
        if (UpstreamBody == nullptr || UpstreamBody->CoroutinePlan != nullptr)
        {
            return nullptr;
        }
        // Importing the owner can itself request this body. Resolve that edge
        // first, so hydration can never register our unfinished placeholder.
        hir::DefId Owner;
        if (UpstreamBody->OwnerDef.valid())
        {
            INK_TRY_ASSIGN(Owner, importDecl(SourceSnapshot, UpstreamBody->OwnerDef));
        }
        INK_TRY_ASSIGN(const auto* Instance, importMonomorphKey(SourceSnapshot, UpstreamBody->InstanceKey));
        const BodyCacheKey Key{SourceSnapshot.identity().SnapshotId, UpstreamBody};
        if (const auto It = State->FuncBodyForward.find(Key); It != State->FuncBodyForward.end())
        {
            return It->second;
        }
        auto& Arena = State->Consumer.hirArena();
        auto* Body = Arena.create<hir::HirFuncBody>();
        Body->OwnerDef = Owner;
        Body->InstanceKey = Instance;
        Body->WrapLayerDepth = UpstreamBody->WrapLayerDepth;
        Body->SynthTag = UpstreamBody->SynthTag;
        Body->Signature = UpstreamBody->Signature;
        if (UpstreamBody->Signature.ReceiverType.valid())
        {
            INK_TRY_ASSIGN(Body->Signature.ReceiverType, importType(SourceSnapshot, UpstreamBody->Signature.ReceiverType));
        }
        std::vector<hir::SemFuncParam> Params;
        for (const auto& P : UpstreamBody->Signature.Params)
        {
            hir::SemFuncParam Copy = P;
            INK_TRY_ASSIGN(Copy.Type, importType(SourceSnapshot, P.Type));
            Params.push_back(Copy);
        }
        Body->Signature.Params = Arena.copySlice<hir::SemFuncParam>(Params);
        if (UpstreamBody->Signature.ReturnType.valid())
        {
            INK_TRY_ASSIGN(Body->Signature.ReturnType, importType(SourceSnapshot, UpstreamBody->Signature.ReturnType));
        }
        Body->InlineHint = UpstreamBody->InlineHint;
        Body->IsComptimeOnly = UpstreamBody->IsComptimeOnly;
        Body->IsDelegatingConstructor = UpstreamBody->IsDelegatingConstructor;
        Body->HasClosureEnvParam = UpstreamBody->HasClosureEnvParam;
        Body->IsCold = UpstreamBody->IsCold;
        Body->IsNoReturn = UpstreamBody->IsNoReturn;
        Body->InheritedAllowLintMask = UpstreamBody->InheritedAllowLintMask;
        Body->Source = State->importSource(SourceSnapshot, UpstreamBody->Source);
        Body->Span = UpstreamBody->Span;
        INK_TRY_ASSIGN(Body->Origin, State->importHirOrigin(*this, SourceSnapshot, UpstreamBody->Origin));
        Body->ParamCleanupScope = UpstreamBody->ParamCleanupScope;
        Body->DropFlagCount = UpstreamBody->DropFlagCount;

        std::vector<hir::HirLocalSlot> Slots;
        Slots.reserve(UpstreamBody->LocalSlots.size());
        for (const auto& Slot : UpstreamBody->LocalSlots)
        {
            hir::HirLocalSlot Copy = Slot;
            if (Slot.Type.valid())
            {
                INK_TRY_ASSIGN(Copy.Type, importType(SourceSnapshot, Slot.Type));
            }
            Copy.Source = State->importSource(SourceSnapshot, Slot.Source);
            INK_TRY_ASSIGN(Copy.Origin, State->importHirOrigin(*this, SourceSnapshot, Slot.Origin));
            Slots.push_back(Copy);
        }
        Body->LocalSlots = Arena.copySlice<hir::HirLocalSlot>(Slots);

        std::unordered_map<const hir::HirExpr*, const hir::HirExpr*> ExprMap;
        std::vector<hir::HirCleanupScope> Scopes;
        Scopes.reserve(UpstreamBody->CleanupScopes.size());
        for (const auto& Sc : UpstreamBody->CleanupScopes)
        {
            hir::HirCleanupScope Copy = Sc;
            std::vector<hir::HirCleanupAction> Actions;
            for (const auto& Act : Sc.Actions)
            {
                hir::HirCleanupAction AC = Act;
                AC.Source = State->importSource(SourceSnapshot, Act.Source);
                INK_TRY_ASSIGN(AC.Origin, State->importHirOrigin(*this, SourceSnapshot, Act.Origin));
                if (Act.DeferBody != nullptr)
                {
                    INK_TRY_ASSIGN(const auto* DB, State->cloneStmt(*this, SourceSnapshot, Act.DeferBody, ExprMap));
                    AC.DeferBody = hir::cast<hir::HirBlockStmt>(DB);
                }
                std::vector<hir::PartialMovePath> Excl;
                for (const auto& P : Act.PartialMoveExclusions)
                {
                    Excl.push_back(hir::PartialMovePath{Arena.copySlice<hir::PartialMoveStep>(P.Steps)});
                }
                AC.PartialMoveExclusions = Arena.copySlice<hir::PartialMovePath>(Excl);
                Actions.push_back(AC);
            }
            Copy.Actions = Arena.copySlice<hir::HirCleanupAction>(Actions);
            Scopes.push_back(Copy);
        }
        Body->CleanupScopes = Arena.copySlice<hir::HirCleanupScope>(Scopes);

        if (UpstreamBody->RootBlock != nullptr)
        {
            INK_TRY_ASSIGN(const auto* RB, State->cloneStmt(*this, SourceSnapshot, UpstreamBody->RootBlock, ExprMap));
            Body->RootBlock = hir::cast<hir::HirBlockStmt>(RB);
        }
        Body->IsFinalized = UpstreamBody->IsFinalized;
        State->FuncBodyForward.emplace(Key, Body);
        return Body;
    }

    FrozenOriginTable CrossSessionIdentityMap::freezeOrigins(std::uint64_t NewSnapshotId) const
    {
        FrozenOriginTable Table;
        Table.SelfSnapshotId = NewSnapshotId;
        Table.DeclOrigins = State->DeclReverse;
        Table.ReadonlySlotOrigins = State->ReadonlySlotReverse;
        Table.ReadonlyBytesOrigins = State->ReadonlyBytesReverse;
        Table.AttrRecordSlotOrigins = State->AttrRecordSlotReverse;
        Table.CodeFragmentOrigins = State->CodeFragmentReverse;
        Table.StageViewOrigins = State->StageViewReverse;
        Table.HygieneOrigins = State->HygieneReverse;
        return Table;
    }

    // Memory-backed ModuleInterface adapter bound to a single consumer SemaSession.
    // Returns isLoadedFromMetadata() == false and never mutates the underlying readonly CheckedPackage.
    class CheckedPackageModuleAdapter final : public sema::ModuleInterface
    {
        public:
            CheckedPackageModuleAdapter(sema::SemaSession& Consumer, sema::ModuleId ConsumerModId, std::shared_ptr<const CheckedPackage> Snapshot, std::optional<sema::ModuleId> UpstreamModId, std::string PackageName, std::string CanonicalPath, bool IsConcrete, bool IsDirectoryMod, std::shared_ptr<CrossSessionIdentityMap> SharedMap)
                : Consumer(Consumer),
                  ConsumerModId(ConsumerModId),
                  Snapshot(std::move(Snapshot)),
                  UpstreamModId(UpstreamModId),
                  PackageName(std::move(PackageName)),
                  CanonicalPath(std::move(CanonicalPath)),
                  IsConcrete(IsConcrete),
                  IsDirectory(IsDirectoryMod),
                  SharedMap(std::move(SharedMap))
            {
            }

            sema::ModuleId moduleId() const noexcept override
            {
                return ConsumerModId;
            }

            std::string_view packageName() const noexcept override
            {
                return PackageName;
            }

            std::string_view canonicalPath() const noexcept override
            {
                return CanonicalPath;
            }

            bool isConcreteModule() const noexcept override
            {
                return IsConcrete;
            }

            bool isDirectoryModule() const noexcept override
            {
                return IsDirectory;
            }

            bool isLoadedFromMetadata() const noexcept override
            {
                return false;
            }

            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> lookupExportedDecls(core::Name SymbolName) override
            {
                auto* Source = sourceModule();
                INK_RETURN_IF(!Source, std::vector<hir::DefId>{});
                INK_TRY_ASSIGN(auto Decls, Source->lookupExportedDecls(SymbolName));
                INK_TRY(importDecls(Decls));
                return Decls;
            }

            std::expected<sema::ModuleRootLookupResult, sema::ModuleLoadError> lookupInModuleRootScope(core::Name SymbolName, sema::ModuleRootLookupMode Mode) override
            {
                auto* Source = sourceModule();
                INK_RETURN_IF(!Source, sema::ModuleRootLookupResult{});
                INK_TRY_ASSIGN(auto Root, Source->lookupInModuleRootScope(SymbolName, Mode));
                INK_TRY(importDecls(Root.Decls));
                if (Root.AliasTargetModule)
                {
                    INK_TRY_ASSIGN(Root.AliasTargetModule, SharedMap->State->resolveConsumerModuleForOrigin(*Snapshot, *Root.AliasTargetModule));
                }
                // syncMountedBindings already rebuilt this tree with consumer identities.
                Root.NamespaceNode = nullptr;
                if (const auto* Tree = Consumer.nameResolver().moduleNamespaceTree(ConsumerModId))
                {
                    if (const auto It = Tree->Children.find(SymbolName); It != Tree->Children.end())
                    {
                        Root.NamespaceNode = It->second.get();
                    }
                }
                return Root;
            }

            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> allExportedDecls() override
            {
                auto* Source = sourceModule();
                INK_RETURN_IF(!Source, std::vector<hir::DefId>{});
                INK_TRY_ASSIGN(auto Decls, Source->allExportedDecls());
                INK_TRY(importDecls(Decls));
                return Decls;
            }

            std::expected<sema::HiddenDeclPresence, sema::ModuleLoadError> probeHiddenDeclPresence(core::Name SymbolName) override
            {
                auto* Source = sourceModule();
                INK_RETURN_IF(!Source, sema::HiddenDeclPresence::None);
                return Source->probeHiddenDeclPresence(SymbolName);
            }

            std::expected<std::optional<sema::ModuleId>, sema::ModuleLoadError> probeChildModule(core::Name Segment) override
            {
                if (auto* Source = sourceModule())
                {
                    INK_TRY_ASSIGN(const auto Child, Source->probeChildModule(Segment));
                    INK_RETURN_IF(!Child, std::nullopt);
                    INK_TRY_ASSIGN(const auto Mapped, SharedMap->State->resolveConsumerModuleForOrigin(*Snapshot, *Child));
                    return Mapped;
                }
                const auto Name = core::NamePool::instance().text(Segment);
                INK_RETURN_IF(Name.empty() || Name == core::DirectoryModuleName || !IsDirectory, std::nullopt);
                return Consumer.findModuleByPath(CanonicalPath + "." + std::string(Name));
            }

            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> ownedPublicExtensions() override
            {
                auto* Source = sourceModule();
                INK_RETURN_IF(!Source, std::vector<hir::DefId>{});
                INK_TRY_ASSIGN(auto Decls, Source->ownedPublicExtensions());
                INK_TRY(importDecls(Decls));
                return Decls;
            }

            std::expected<std::vector<sema::ModuleImportEdgeSummary>, sema::ModuleLoadError> moduleImportEdges() override
            {
                auto* Source = sourceModule();
                INK_RETURN_IF(!Source, std::vector<sema::ModuleImportEdgeSummary>{});
                INK_TRY_ASSIGN(auto Edges, Source->moduleImportEdges());
                for (auto& Edge : Edges)
                {
                    INK_TRY_ASSIGN(Edge.TargetModule, SharedMap->State->resolveConsumerModuleForOrigin(*Snapshot, Edge.TargetModule));
                }
                return Edges;
            }

            std::expected<std::optional<sema::GlobalAllocatorRef>, sema::ModuleLoadError> globalAllocator() override
            {
                auto* Source = sourceModule();
                INK_RETURN_IF(!Source, std::nullopt);
                INK_TRY_ASSIGN(auto Alloc, Source->globalAllocator());
                if (Alloc)
                {
                    INK_TRY_ASSIGN(Alloc->DeclDef, SharedMap->importDecl(*Snapshot, Alloc->DeclDef));
                    if (Alloc->InstanceKey)
                    {
                        INK_TRY_ASSIGN(Alloc->InstanceKey, SharedMap->importMonomorphKey(*Snapshot, Alloc->InstanceKey));
                    }
                }
                return Alloc;
            }

            std::expected<std::vector<hir::HirInitHookEntry>, sema::ModuleLoadError> startupInitHooks() override
            {
                auto* Source = sourceModule();
                INK_RETURN_IF(!Source, std::vector<hir::HirInitHookEntry>{});
                INK_TRY_ASSIGN(auto Hooks, Source->startupInitHooks());
                for (auto& Hook : Hooks)
                {
                    INK_TRY_ASSIGN(Hook.HookFuncDef, SharedMap->importDecl(*Snapshot, Hook.HookFuncDef));
                    Hook.OwnerModuleIndex = ConsumerModId.Index;
                }
                return Hooks;
            }

            std::expected<const sema::SemDeclHeader*, sema::ModuleLoadError> loadDeclHeader(hir::DefId Def) override
            {
                return Consumer.findLoadedDeclHeader(Def);
            }

            std::expected<const sema::InstantiatedDeclAttrs*, sema::ModuleLoadError> loadInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) override
            {
                return Consumer.findInstantiatedAttrs(Def, Instance);
            }

            std::expected<const sema::SemFunctionDetail*, sema::ModuleLoadError> loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance) override
            {
                return Consumer.findFunctionDetail(FuncDef, Instance);
            }

            std::expected<const sema::SemVarDetail*, sema::ModuleLoadError> loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance) override
            {
                return Consumer.findVarDetail(VarDef, Instance);
            }

            std::expected<const sema::SemTypeAliasDetail*, sema::ModuleLoadError> loadTypeAliasDetail(hir::DefId AliasDef, const hir::MonomorphKey* Instance) override
            {
                return Consumer.findTypeAliasDetail(AliasDef, Instance);
            }

            std::expected<const sema::SemEnumVariantDetail*, sema::ModuleLoadError> loadEnumVariantDetail(hir::DefId VariantDef, const hir::MonomorphKey* Instance) override
            {
                return Consumer.findEnumVariantDetail(VariantDef, Instance);
            }

            std::expected<const hir::NominalTypeInfo*, sema::ModuleLoadError> loadNominalTypeInfo(hir::TypeId Type) override
            {
                return Consumer.layoutTable().findNominalInfo(Type);
            }

            std::expected<const hir::TypeLayout*, sema::ModuleLoadError> loadTypeLayout(hir::TypeId Type) override
            {
                return Consumer.layoutTable().findLayout(Type);
            }

            std::expected<const hir::VTableLayout*, sema::ModuleLoadError> loadClassVTable(hir::TypeId ClassType) override
            {
                return Consumer.layoutTable().findClassVTable(ClassType);
            }

            std::expected<const hir::InterfaceTableLayout*, sema::ModuleLoadError> loadInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) override
            {
                return Consumer.layoutTable().findInterfaceTable(ImplType, InterfaceType);
            }

            std::expected<const sema::ValidatedExtend*, sema::ModuleLoadError> loadExtendDetail(hir::DefId ExtendDef) override
            {
                return Consumer.findValidatedExtend(ExtendDef);
            }

            std::expected<const sema::ExpandedContainer*, sema::ModuleLoadError> loadDeclShape(hir::DefId TargetDef, const hir::MonomorphKey* Instance) override
            {
                return Consumer.findExpandedContainer(TargetDef, Instance);
            }

            std::expected<const sema::TemplateSkeleton*, sema::ModuleLoadError> loadTemplateSkeleton(hir::DefId TemplateDef) override
            {
                return Consumer.findTemplateSkeleton(TemplateDef);
            }

            std::expected<const hir::HirFuncBody*, sema::ModuleLoadError> loadEvaluatableBody(const sema::BodyLookupKey& Key) override
            {
                return Consumer.findLoweredBody(Key);
            }

            std::expected<std::optional<hir::ConstValId>, sema::ModuleLoadError> loadMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance) override
            {
                return Consumer.findMaterializedGlobalInit(GlobalDef, HostInstance);
            }

            std::expected<std::optional<hir::ConstValId>, sema::ModuleLoadError> loadComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* HostInstance) override
            {
                return Consumer.findComptimeConstVal(ConstDef, HostInstance);
            }

            std::expected<const sema::AttributeDef*, sema::ModuleLoadError> loadAttributeDef(hir::DefId AttrDef) override
            {
                return Consumer.findAttributeDef(AttrDef);
            }

            std::expected<const sema::DecoratorDef*, sema::ModuleLoadError> loadDecoratorDef(hir::DefId DecDef) override
            {
                return Consumer.findDecoratorDef(DecDef);
            }

            std::expected<bool, sema::ModuleLoadError> hydrateWellKnownItems(sema::WellKnownItems& OutItems) override
            {
                INK_RETURN_IF(!IsConcrete || !UpstreamModId.has_value(), true);
                const auto& UpItems = Snapshot->session().wellKnownItems();
                for (std::size_t I = 0U; I < static_cast<std::size_t>(sema::WellKnownItemKind::Count); ++I)
                {
                    const auto Kind = static_cast<sema::WellKnownItemKind>(I);
                    const auto Def = UpItems.tryGet(Kind);
                    if (!Def.has_value() || Def->ModuleIndex != UpstreamModId->Index)
                    {
                        continue;
                    }
                    INK_TRY_ASSIGN(const auto MappedDef, SharedMap->importDecl(*Snapshot, *Def));
                    if (!OutItems.isBound(Kind))
                    {
                        static_cast<void>(OutItems.bind(Kind, MappedDef));
                    }
                    if (Kind == sema::WellKnownItemKind::StringType)
                    {
                        Consumer.typeTable().bindBuiltinStringDef(MappedDef);
                    }
                    else if (Kind == sema::WellKnownItemKind::MutSliceType)
                    {
                        if (const auto SliceDef = OutItems.tryGet(sema::WellKnownItemKind::SliceType))
                        {
                            Consumer.typeTable().bindBuiltinSliceDefs(*SliceDef, MappedDef);
                        }
                    }
                }
                // For std.builtin, ensure built-in attributes and primitives are hydrated into consumer session.
                if (CanonicalPath == "std.builtin")
                {
                    for (const auto& Hdr : Snapshot->session().declHeadersInModule(*UpstreamModId))
                    {
                        if (Hdr.Kind == sema::SemDeclKind::Attribute || Hdr.Kind == sema::SemDeclKind::BuiltinIntrinsic)
                        {
                            INK_TRY_ASSIGN(const auto Mapped, SharedMap->importDecl(*Snapshot, Hdr.Def));
                            static_cast<void>(Mapped);
                        }
                    }
                }
                return true;
            }

        private:
            sema::SourceModuleProvider* sourceModule() const
            {
                return UpstreamModId ? Snapshot->session().getSourceModule(*UpstreamModId) : nullptr;
            }

            std::expected<void, sema::ModuleLoadError> importDecls(std::span<hir::DefId> Decls)
            {
                for (auto& Def : Decls)
                {
                    INK_TRY_ASSIGN(Def, SharedMap->importDecl(*Snapshot, Def));
                }
                return {};
            }

            sema::SemaSession& Consumer;
            sema::ModuleId ConsumerModId;
            std::shared_ptr<const CheckedPackage> Snapshot;
            std::optional<sema::ModuleId> UpstreamModId;
            std::string PackageName;
            std::string CanonicalPath;
            bool IsConcrete = false;
            bool IsDirectory = false;
            std::shared_ptr<CrossSessionIdentityMap> SharedMap;
    };

    std::expected<void, core::Diagnostic> WorkspaceChecker::mountCheckedPackage(sema::SemaSession& ConsumerSession, const std::shared_ptr<const CheckedPackage>& Snapshot, const std::shared_ptr<CrossSessionIdentityMap>& SharedMap)
    {
        return mountDependencies(ConsumerSession, {&Snapshot, 1U}, SharedMap);
    }

    std::expected<void, core::Diagnostic> WorkspaceChecker::mountDependencies(sema::SemaSession& ConsumerSession, std::span<const std::shared_ptr<const CheckedPackage>> Dependencies, const std::shared_ptr<CrossSessionIdentityMap>& SharedMap)
    {
        const auto Incompatible = [](std::string_view Package, std::string_view Reason)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, Package, Reason));
        };
        if (!SharedMap || &SharedMap->State->Consumer != &ConsumerSession)
        {
            return Incompatible("", "invalid consumer identity map");
        }
        auto& State = *SharedMap->State;
        std::vector<std::shared_ptr<const CheckedPackage>> Pending;
        std::unordered_set<std::uint64_t> Seen;
        std::unordered_set<std::string_view> Packages;
        std::unordered_set<std::string_view> Modules;
        for (const auto& [Id, Mounted] : State.MountedSnapshots)
        {
            Packages.insert(Mounted->packageName());
        }
        std::vector<std::shared_ptr<const CheckedPackage>> Work(Dependencies.begin(), Dependencies.end());
        while (!Work.empty())
        {
            const auto Snapshot = std::move(Work.back());
            Work.pop_back();
            if (!Snapshot)
            {
                return Incompatible("", "dependency snapshot is unavailable");
            }
            const auto Id = Snapshot->identity().SnapshotId;
            if (State.MountedSnapshots.contains(Id) || !Seen.insert(Id).second)
            {
                continue;
            }
            if (Snapshot->target() != ConsumerSession.target())
            {
                return Incompatible(Snapshot->packageName(), "dependency target differs from consumer target");
            }
            if (!Packages.insert(Snapshot->packageName()).second)
            {
                return Incompatible(Snapshot->packageName(), "conflicting package snapshots");
            }
            for (const auto& Path : Snapshot->modulePaths())
            {
                if (!Modules.insert(Path).second || ConsumerSession.findModuleByPath(Path))
                {
                    return Incompatible(Snapshot->packageName(), "conflicting module ownership");
                }
            }
            const auto Deps = Snapshot->pinnedDependencies();
            Work.insert(Work.end(), Deps.begin(), Deps.end());
            Pending.push_back(Snapshot);
        }

        // Allocate the validated closure before binding any imports. Directory-only
        // prefixes may be shared, concrete modules always have exactly one owner.
        std::reverse(Pending.begin(), Pending.end());
        for (const auto& Snapshot : Pending)
        {
            State.MountedSnapshots.emplace(Snapshot->identity().SnapshotId, Snapshot);
            for (const auto& Path : Snapshot->intermediateDirectories())
            {
                if (Modules.contains(Path) || ConsumerSession.findModuleByPath(Path))
                {
                    continue;
                }
                const sema::ModuleId NextId{static_cast<std::uint32_t>(ConsumerSession.moduleCount())};
                auto Adapter = std::make_unique<CheckedPackageModuleAdapter>(ConsumerSession, NextId, Snapshot, std::nullopt, std::string(Snapshot->packageName()), Path, false, true, SharedMap);
                INK_TRY_ASSIGN(const auto Attached, ConsumerSession.attachMetadataModule(std::move(Adapter)));
                static_cast<void>(Attached);
            }
            const auto& UpSess = Snapshot->session();
            for (const auto& Path : Snapshot->modulePaths())
            {
                const auto UpModId = *UpSess.findModuleByPath(Path);
                const auto* SrcMod = UpSess.getSourceModule(UpModId);
                const sema::ModuleId NextId{static_cast<std::uint32_t>(ConsumerSession.moduleCount())};
                auto Adapter = std::make_unique<CheckedPackageModuleAdapter>(ConsumerSession, NextId, Snapshot, UpModId, std::string(SrcMod->packageName()), Path, true, SrcMod->isDirectoryModule(), SharedMap);
                INK_TRY_ASSIGN(const auto Attached, ConsumerSession.attachMetadataModule(std::move(Adapter)));
                State.ModuleMap.emplace(std::make_pair(Snapshot->identity().SnapshotId, UpModId.Index), Attached);
            }
        }
        for (const auto& Snapshot : Pending)
        {
            ConsumerSession.bindBorrowedQuoteContext(Snapshot->session().syntheticAstContext(), [SharedMap, Snapshot](const frontend::ast::QuoteSubstitution& Binding, bool IsDynamicIdent)
                                                     {
                                                         return SharedMap->State->importBoundFragment(*SharedMap, *Snapshot, Binding, IsDynamicIdent);
                                                     });
            SharedMap->syncMountedBindings(*Snapshot);
        }
        return {};
    }

    PackageCheckOutcome WorkspaceChecker::checkPackage(const PackageCheckRequest& Request)
    {
        PackageCheckOutcome Outcome;
        Outcome.NodeIndex = Request.Node.NodeIndex;
        Outcome.PackageName = Request.Node.PackageName;

        if (Request.Cancel.isCancelled())
        {
            Outcome.Cancelled = true;
            return Outcome;
        }

        auto Store = std::make_unique<CheckedPackage::Storage>();
        Store->Identity = SnapshotIdentity{NextSnapshotId.fetch_add(1U, std::memory_order_relaxed), Request.Node.PackageName};
        Store->PackageName = Request.Node.PackageName;
        Store->PackageRootDir = pathToUtf8(Request.Node.PackageRootDir);
        Store->Mode = toSemaBootstrapMode(Request.Node.BootstrapMode);
        Store->Sources = std::make_shared<core::SourceManager>();
        Store->Collector = std::make_unique<core::CollectingDiagnosticConsumer>();
        Store->Diagnostics = std::make_unique<core::DiagnosticEngine>(*Store->Sources);
        Store->Subscription = std::make_unique<core::ScopedDiagnosticConsumer>(*Store->Diagnostics, *Store->Collector);
        Store->Frontend = std::make_unique<frontend::FrontendContext>(*Store->Sources, *Store->Diagnostics, Request.FrontendLimits);
        Outcome.DiagnosticSources = Store->Sources;

        if (Request.Target == nullptr)
        {
            Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>(core::SourceRange{}, "", "WorkspaceChecker::checkPackage requires a valid TargetContext"));
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }
        Store->Target.emplace(*Request.Target);

        Store->PinnedDependencies.assign(Request.PinnedDependencies.begin(), Request.PinnedDependencies.end());

        // Load, tokenize, preprocess, and parse all source files of this package.
        struct LoadedModuleFile
        {
                std::string CanonicalPath;
                std::string PhysicalKey;
                bool IsDirectoryMod = false;
                core::SourceId Source;
                std::size_t UnitIndex = 0;
        };

        std::vector<LoadedModuleFile> LoadedFiles;
        LoadedFiles.reserve(Request.Node.SourceFiles.size());

        if (Request.Preprocessor && Request.Preprocessor->Target != *Store->Target)
        {
            Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>({}, Request.NormalizedTriple, "preprocessor and package targets differ"));
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }
        const frontend::preprocessor::PreprocessorStandardOptions Defaults{.Target = *Store->Target};
        const auto PreprocEnvRes = frontend::preprocessor::PreprocessorEnvironment::createStandard(Request.Preprocessor ? *Request.Preprocessor : Defaults);
        if (!PreprocEnvRes)
        {
            Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>(core::SourceRange{}, "target", PreprocEnvRes.error().Message));
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }
        const auto& PreprocEnv = *PreprocEnvRes;

        core::PhysicalFileSet PhysicalFiles;
        bool FrontendOk = true;
        for (const auto& File : Request.Node.SourceFiles)
        {
            if (Request.Cancel.isCancelled())
            {
                Outcome.Cancelled = true;
                return Outcome;
            }
            std::string Content;
            if (File.InMemoryContent.has_value())
            {
                Content = *File.InMemoryContent;
            }
            else
            {
                auto ReadRes = readFileText(File.PhysicalPath);
                if (!ReadRes)
                {
                    Store->Diagnostics->report(std::move(ReadRes.error()));
                    FrontendOk = false;
                    continue;
                }
                const auto Inserted = PhysicalFiles.insert(File.PhysicalPath);
                if (!Inserted || !*Inserted)
                {
                    const auto Name = pathToUtf8(File.PhysicalPath);
                    Store->Diagnostics->report(Inserted ? core::makeDiagnostic<core::DiagnosticKind::SemaModulePhysicalFileAlias>({}, File.CanonicalModulePath, Name) : core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, Name, "unable to compare source file identities"));
                    FrontendOk = false;
                    continue;
                }
                Content = std::move(*ReadRes);
            }
            const std::string DisplayName = File.PhysicalPath.empty() ? (File.CanonicalModulePath + ".ink") : pathToUtf8(File.PhysicalPath);
            const auto Added = Store->Sources->tryAddSource(DisplayName, std::move(Content));
            if (!Added.has_value())
            {
                Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, DisplayName, "failed to register source buffer"));
                FrontendOk = false;
                continue;
            }
            const auto Tokens = frontend::tokenizer::tokenizeSource(*Store->Frontend, *Added);
            if (!Tokens.succeeded())
            {
                FrontendOk = false;
                continue;
            }
            const auto Preproc = frontend::preprocessor::preprocess(*Store->Frontend, Tokens, PreprocEnv);
            if (!Preproc.succeeded())
            {
                FrontendOk = false;
                continue;
            }
            const std::size_t UnitIdx = Store->ParsedUnits.size();
            const auto& Unit = Store->ParsedUnits.emplace_back(frontend::parser::parse(*Store->Frontend, Preproc));
            if (!Unit.Succeeded || Unit.Root == nullptr)
            {
                FrontendOk = false;
                continue;
            }
            LoadedFiles.push_back(LoadedModuleFile{File.CanonicalModulePath, canonicalPhysicalKey(File.PhysicalPath, DisplayName), File.IsDirectoryMod, *Added, UnitIdx});
        }

        if (Request.Cancel.isCancelled())
        {
            Outcome.Cancelled = true;
            return Outcome;
        }
        if (!FrontendOk)
        {
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }

        // Compute concrete module paths and intermediate empty directory modules.
        std::set<std::string> ConcretePaths;
        for (const auto& LF : LoadedFiles)
        {
            ConcretePaths.insert(LF.CanonicalPath);
        }
        std::set<std::string> IntermediateDirs;
        for (const std::string& Path : ConcretePaths)
        {
            std::size_t Pos = Path.find('.');
            while (Pos != std::string::npos)
            {
                const std::string Prefix = Path.substr(0U, Pos);
                if (!ConcretePaths.contains(Prefix))
                {
                    IntermediateDirs.insert(Prefix);
                }
                Pos = Path.find('.', Pos + 1U);
            }
        }
        Store->ModulePaths.assign(ConcretePaths.begin(), ConcretePaths.end());
        Store->IntermediateDirectories.assign(IntermediateDirs.begin(), IntermediateDirs.end());

        // Construct independent SemaContext and SemaSession for this package.
        Store->Context = Request.ValidatedLints != nullptr ? std::make_unique<sema::SemaContext>(*Store->Frontend, Request.SemaLimits, Request.ValidatedLints) : std::make_unique<sema::SemaContext>(*Store->Frontend, Request.SemaLimits);
        sema::SemaSessionOptions SemaOpts;
        SemaOpts.Cancel = Request.Cancel;
        SemaOpts.CurrentPackageName = Request.Node.PackageName;
        SemaOpts.PackageSemVer = Request.Node.PackageSemVer;
        SemaOpts.PackageRootDir = Store->PackageRootDir;
        SemaOpts.IsExecutableRoot = Request.Node.IsExecutableRoot;
        SemaOpts.IsUnitTestBuild = Request.Node.IsUnitTestBuild;
        SemaOpts.PackageResourceRoots = Request.Node.PackageResourceRoots;
        SemaOpts.Mode = Store->Mode;
        SemaOpts.ComptimeFileRequest = sema::PackageFilePermission{Request.Node.ComptimeFileRequest.AllowComptimeAbsIo, Request.Node.ComptimeFileRequest.AllowComptimeOutsideIo};
        for (const auto& [Pkg, Grant] : Request.BuildFileAccess)
        {
            SemaOpts.PackageFileAccess.emplace(Pkg, sema::PackageFilePermission{Grant.AllowComptimeAbsIo, Grant.AllowComptimeOutsideIo});
        }
        SemaOpts.LintOverrides = Request.LintOverrides;
        if (Request.EnforceDirectDependencies || !Request.DirectDependencyNames.empty())
        {
            std::unordered_set<std::string> DirectPkgs(Request.DirectDependencyNames.begin(), Request.DirectDependencyNames.end());
            DirectPkgs.insert(Request.Node.PackageName);
            DirectPkgs.insert("std.builtin");
            if (Store->Mode != sema::BootstrapMode::NoCore && Store->Mode != sema::BootstrapMode::BuildingBuiltin)
            {
                DirectPkgs.insert("std.core");
            }
            SemaOpts.DirectDependencyPackages = std::move(DirectPkgs);
        }
        Store->Session = std::make_unique<sema::SemaSession>(*Store->Context, *Store->Target, std::move(SemaOpts));
        Store->IdentityMap = std::make_shared<CrossSessionIdentityMap>(*Store->Session);

        // Mount external .inkmeta dependencies (both directly requested and inherited from pinned CheckedPackage dependencies).
        {
            std::unordered_map<std::string, ExternalMetadataDep> MergedMetaDeps;
            auto MergeOne = [&](const ExternalMetadataDep& Dep) -> std::expected<void, core::Diagnostic>
            {
                auto It = MergedMetaDeps.find(Dep.PackageName);
                if (It == MergedMetaDeps.end())
                {
                    MergedMetaDeps.emplace(Dep.PackageName, Dep);
                    return {};
                }
                if (Dep.IsDirect)
                {
                    It->second.IsDirect = true;
                }
                if (Dep.ExpectedBuildUuid.has_value())
                {
                    if (It->second.ExpectedBuildUuid.has_value() && *It->second.ExpectedBuildUuid != *Dep.ExpectedBuildUuid)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, Dep.PackageName, "conflicting pinned build UUIDs for external metadata dependency '" + Dep.PackageName + "'"));
                    }
                    It->second.ExpectedBuildUuid = Dep.ExpectedBuildUuid;
                }
                return {};
            };
            bool MetaMergeOk = true;
            for (const auto& Pinned : Store->PinnedDependencies)
            {
                if (Pinned == nullptr)
                {
                    continue;
                }
                for (const auto& Inherited : Pinned->pinnedMetadataDeps())
                {
                    ExternalMetadataDep Copy = Inherited;
                    Copy.IsDirect = false;
                    if (auto Res = MergeOne(Copy); !Res)
                    {
                        Store->Diagnostics->report(std::move(Res.error()));
                        MetaMergeOk = false;
                    }
                }
            }
            for (const auto& DirectMeta : Request.ExternalMetadataDeps)
            {
                if (auto Res = MergeOne(DirectMeta); !Res)
                {
                    Store->Diagnostics->report(std::move(Res.error()));
                    MetaMergeOk = false;
                }
            }
            if (!MetaMergeOk)
            {
                Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                return Outcome;
            }
            if (!MergedMetaDeps.empty())
            {
                inkmeta::PackageResourceRootMap ResMap;
                ResMap.PackageNameToDirectory = Request.DependencyResourceRoots;
                for (const auto& [Pkg, Dir] : Request.Node.PackageResourceRoots)
                {
                    ResMap.PackageNameToDirectory.emplace(Pkg, Dir);
                }
                Store->MountedMetadataRegistry = std::make_unique<inkmeta::PackageStoreRegistry>(ResMap);
                std::vector<ExternalMetadataDep> OrderedMetaDeps;
                OrderedMetaDeps.reserve(MergedMetaDeps.size());
                for (auto& [Name, Dep] : MergedMetaDeps)
                {
                    (void)Name;
                    OrderedMetaDeps.push_back(std::move(Dep));
                }
                std::ranges::sort(OrderedMetaDeps, {}, &ExternalMetadataDep::PackageName);

                auto ReportMetaErr = [&](const inkmeta::MetaError& Err, std::string_view Pkg)
                {
                    switch (Err.Kind)
                    {
                    case inkmeta::MetaErrorKind::Io:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, Err.ArtifactPath, Err.Message));
                        break;
                    case inkmeta::MetaErrorKind::InvalidRecordPayload:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>(core::SourceRange{}, std::string(Pkg), Err.Message));
                        break;
                    case inkmeta::MetaErrorKind::IncompatibleDependency:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, std::string(Pkg), Err.Message));
                        break;
                    case inkmeta::MetaErrorKind::CapacityExceeded:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaCapacityExceeded>(core::SourceRange{}, Err.ArtifactPath, Err.Message));
                        break;
                    case inkmeta::MetaErrorKind::ContainerCorrupted:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>(core::SourceRange{}, Err.ArtifactPath, Err.Message));
                        break;
                    }
                };

                for (const auto& Dep : OrderedMetaDeps)
                {
                    auto Loaded = Store->MountedMetadataRegistry->loadAndRegisterPackage(Dep.PackageName, Dep.InkMetaPath, Dep.IsDirect);
                    if (!Loaded)
                    {
                        ReportMetaErr(Loaded.error(), Dep.PackageName);
                        Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                        return Outcome;
                    }
                    if (Dep.ExpectedBuildUuid.has_value())
                    {
                        std::array<std::uint8_t, 16> ActualUuid{};
                        const auto Span = (*Loaded)->buildUuid();
                        std::copy(Span.begin(), Span.end(), ActualUuid.begin());
                        if (ActualUuid != *Dep.ExpectedBuildUuid)
                        {
                            Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, Dep.PackageName, "mounted prebuilt metadata build UUID does not match pinned generation"));
                            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                            return Outcome;
                        }
                    }
                }
                if (auto Wired = Store->MountedMetadataRegistry->wireAndVerifyAllDependencies(); !Wired)
                {
                    ReportMetaErr(Wired.error(), Request.Node.PackageName);
                    Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                    return Outcome;
                }
                for (const auto& MetaStore : Store->MountedMetadataRegistry->stores())
                {
                    auto Attached = MetaStore->attachModulesToSession(*Store->Session);
                    if (!Attached)
                    {
                        ReportMetaErr(Attached.error(), MetaStore->packageName());
                        Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                        return Outcome;
                    }
                    ExternalMetadataDep PinnedRec;
                    PinnedRec.PackageName = std::string(MetaStore->packageName());
                    PinnedRec.InkMetaPath = std::string(MetaStore->artifactPath());
                    PinnedRec.IsDirect = Store->MountedMetadataRegistry->isDirectDependency(MetaStore->packageName());
                    std::array<std::uint8_t, 16> Uuid{};
                    const auto Span = MetaStore->buildUuid();
                    std::copy(Span.begin(), Span.end(), Uuid.begin());
                    PinnedRec.ExpectedBuildUuid = Uuid;
                    Store->PinnedMetadataDeps.push_back(std::move(PinnedRec));
                }
            }
        }

        if (auto Mount = mountDependencies(*Store->Session, Store->PinnedDependencies, Store->IdentityMap); !Mount)
        {
            Store->Diagnostics->report(std::move(Mount.error()));
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }

        // Register this package's source modules.
        std::vector<sema::ModuleId> PackageModules;
        PackageModules.reserve(LoadedFiles.size());
        for (const auto& LF : LoadedFiles)
        {
            auto ModRes = Store->Session->registerSourceModule(Request.Node.PackageName, LF.CanonicalPath, LF.PhysicalKey, LF.IsDirectoryMod, LF.Source, Store->ParsedUnits[LF.UnitIndex].Root);
            if (!ModRes)
            {
                Store->Diagnostics->report(std::move(ModRes.error()));
                Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                return Outcome;
            }
            PackageModules.push_back(*ModRes);
        }

        // Run real SemaDriver::compilePackage (Phase 0..5 seal, zero codegen/publish/link).
        sema::SemaDriver Driver(*Store->Session);
        Store->SealedOutput = Driver.compilePackage(PackageModules);

        if (Store->SealedOutput.Cancelled || Request.Cancel.isCancelled())
        {
            Outcome.Cancelled = true;
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }
        if (Store->SealedOutput.LoadFailure.has_value())
        {
            const auto& Err = *Store->SealedOutput.LoadFailure;
            if (Err.Kind == sema::ModuleLoadErrorKind::IncompatibleDependency)
            {
                Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, Request.Node.PackageName, Err.Message));
            }
            else if (Err.Kind == sema::ModuleLoadErrorKind::InvalidRecordPayload)
            {
                Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>(core::SourceRange{}, Request.Node.PackageName, Err.Message));
            }
            else
            {
                Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>(core::SourceRange{}, Err.ArtifactPath, Err.Message));
            }
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }

        if (Store->SealedOutput.TargetFailure)
        {
            const auto& Target = *Store->Target;
            const auto Triple = Request.NormalizedTriple.empty() ? std::string(target::targetArchName(Target.arch())) + "-" + std::string(target::targetOSName(Target.os())) + "-" + std::string(Target.abiEnvironment()) : Request.NormalizedTriple;
            const auto& Failure = *Store->SealedOutput.TargetFailure;
            Store->Diagnostics->report(driver::targetCapabilityDiagnostic(Failure.Source, Failure.Span, Triple, Failure.Description));
        }
        Outcome.Diagnostics = Store->Collector->takeDiagnostics();
        if (!Store->SealedOutput.Succeeded || Store->SealedOutput.TargetFailure)
        {
            // Failure never delivers a snapshot.
            return Outcome;
        }

        Store->FrozenOrigins = Store->IdentityMap->freezeOrigins(Store->Identity.SnapshotId);
        Outcome.Succeeded = true;
        Outcome.Snapshot = std::shared_ptr<const CheckedPackage>(new CheckedPackage(std::move(Store)));
        return Outcome;
    }

    std::vector<PackageCheckOutcome> WorkspaceChecker::checkGraph(const WorkspaceCheckGraph& Graph, const WorkspaceCheckOptions& Options)
    {
        std::vector<PackageCheckOutcome> Outcomes(Graph.Nodes.size());
        std::vector<std::shared_ptr<const CheckedPackage>> Snapshots(Graph.Nodes.size());
        std::vector<bool> NodeFailed(Graph.Nodes.size(), false);

        for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
        {
            const auto& Node = Graph.Nodes[NodeIdx];
            if (Options.Cancel.isCancelled())
            {
                Outcomes[NodeIdx].NodeIndex = NodeIdx;
                Outcomes[NodeIdx].PackageName = Node.PackageName;
                Outcomes[NodeIdx].Cancelled = true;
                NodeFailed[NodeIdx] = true;
                continue;
            }

            // Never fall back to any historical snapshot if an upstream dependency failed.
            // Each edge pins its direct provider. mountDependencies walks the shared DAG once per consumer.
            bool UpstreamFailed = false;
            std::string FailedDepName;
            std::vector<std::shared_ptr<const CheckedPackage>> PinnedDeps;
            PinnedDeps.reserve(Node.DirectDepIndices.size());
            for (const std::uint32_t DepIdx : Node.DirectDepIndices)
            {
                if (NodeFailed[DepIdx] || Snapshots[DepIdx] == nullptr)
                {
                    UpstreamFailed = true;
                    FailedDepName = Graph.Nodes[DepIdx].PackageName;
                    break;
                }
                PinnedDeps.push_back(Snapshots[DepIdx]);
            }
            if (UpstreamFailed)
            {
                Outcomes[NodeIdx].NodeIndex = NodeIdx;
                Outcomes[NodeIdx].PackageName = Node.PackageName;
                Outcomes[NodeIdx].Succeeded = false;
                Outcomes[NodeIdx].Diagnostics.push_back(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>(core::SourceRange{}, FailedDepName, "upstream dependency check failed; no snapshot delivered"));
                NodeFailed[NodeIdx] = true;
                continue;
            }

            PackageCheckRequest Req;
            Req.Node = Node;
            Req.PinnedDependencies = std::move(PinnedDeps);
            for (const std::uint32_t DirectDep : Node.DirectDepIndices)
            {
                Req.DirectDependencyNames.push_back(Graph.Nodes[DirectDep].PackageName);
            }
            Req.EnforceDirectDependencies = true;
            Req.Target = Options.Target;
            Req.NormalizedTriple = Options.NormalizedTriple;
            if (const auto It = Options.PackagePreprocessors.find(Node.PackageName); It != Options.PackagePreprocessors.end())
            {
                Req.Preprocessor = It->second;
            }
            Req.FrontendLimits = Options.FrontendLimits;
            Req.SemaLimits = Options.SemaLimits;
            Req.Cancel = Options.Cancel;
            Req.LintOverrides = Options.LintOverrides;
            Req.ValidatedLints = Options.ValidatedLints;
            Req.ExternalMetadataDeps = Options.ExternalMetadataDeps;
            Req.BuildFileAccess = Graph.BuildFileAccess;

            PackageCheckOutcome Res = checkPackage(Req);
            if (Res.Succeeded && Res.Snapshot != nullptr)
            {
                Snapshots[NodeIdx] = Res.Snapshot;
            }
            else
            {
                NodeFailed[NodeIdx] = true;
            }
            Outcomes[NodeIdx] = std::move(Res);
        }

        return Outcomes;
    }
} // namespace ink::toolchain::workspace
