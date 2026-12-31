#include "ink/sema/driver/sema_driver.h"

#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/layout.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/reflect/runtime_reflect_planner.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/nominal_checker.h"
#include "phase_services.h"

#include <algorithm>
#include <unordered_map>

namespace ink::sema
{
    SemaCompileOutput::SemaCompileOutput() = default;
    SemaCompileOutput::SemaCompileOutput(SemaCompileOutput&&) noexcept = default;
    SemaCompileOutput& SemaCompileOutput::operator=(SemaCompileOutput&&) noexcept = default;
    SemaCompileOutput::~SemaCompileOutput() = default;

    namespace
    {
        // Preserve expansion order, including nested declarations, without
        // descending into generic bodies that have no concrete owner yet.
        std::vector<hir::DefId> concreteDeclarations(SemaSession& Session, const ExpandedContainer& Root)
        {
            std::vector<hir::DefId> Result;
            std::vector<hir::DefId> Work(Root.OrderedDecls.rbegin(), Root.OrderedDecls.rend());
            while (!Work.empty())
            {
                const auto Def = Work.back();
                Work.pop_back();
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (!Header || Header->IsTemplate)
                {
                    continue;
                }
                Result.push_back(Def);
                if (const auto* Members = Session.findExpandedContainer(Def, nullptr))
                {
                    Work.insert(Work.end(), Members->OrderedDecls.rbegin(), Members->OrderedDecls.rend());
                }
            }
            return Result;
        }

        void appendConcreteHeaders(SemaSession& Session, const ExpandedContainer& Container, std::vector<const SemDeclHeader*>& Decls)
        {
            for (const hir::DefId DeclDef : concreteDeclarations(Session, Container))
            {
                const auto* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header && !Header->IsTemplate)
                {
                    Decls.push_back(Header);
                    if (Header->Kind == SemDeclKind::Attribute)
                    {
                        if (const auto* AttrDef = Session.findAttributeDef(Header->Def); AttrDef != nullptr && AttrDef->CompanionRecordStructDef.valid())
                        {
                            if (const auto* CompHdr = Session.findLoadedDeclHeader(AttrDef->CompanionRecordStructDef); CompHdr != nullptr && !CompHdr->IsTemplate)
                            {
                                Decls.push_back(CompHdr);
                            }
                        }
                    }
                }
            }
        }

        bool checkConcreteSignatures(SemaSession& Session, PhaseServices& Services, const std::vector<const SemDeclHeader*>& Decls, std::span<const ModuleId> Modules)
        {
            bool AllOk = true;
            Services.Types.beginNominalResolution();
            for (const auto* Header : Decls)
            {
                if (Session.options().Cancel.isCancelled())
                {
                    Services.Types.finishNominalResolution();
                    return false;
                }
                if (Header->Kind == SemDeclKind::TypeAlias)
                {
                    const auto* OwnerHdr = Header->OwnerDef.valid() ? Session.findLoadedDeclHeader(Header->OwnerDef) : nullptr;
                    if (OwnerHdr == nullptr || OwnerHdr->Kind != SemDeclKind::Extend)
                    {
                        const auto Target = Services.Types.resolveTypeAlias(Header->Def, Header->Origin.HostInstanceKey, Header->Origin.Source, Header->Origin.Span);
                        AllOk &= Target != Session.typeTable().builtinError();
                    }
                }
            }
            NominalChecker Nominals(Session, Services.Types);
            AllOk &= Nominals.checkDeclarations(Decls);
            for (const auto* Header : Decls)
            {
                if (const auto Type = Session.typeTable().findNominal(Header->Def); Type && Session.layoutTable().findNominalInfo(*Type))
                {
                    AllOk &= Services.Layouts.validateLayout(*Type, Header->Origin.Source, Header->Origin.Span);
                }
            }
            AllOk &= Services.Types.finishNominalResolution();
            std::vector<const SemDeclHeader*> AllExtendsAndDecls = Decls;
            for (const ModuleId ModId : Modules)
            {
                for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
                {
                    if (Header.Kind == SemDeclKind::Extend && Header.IsTemplate)
                    {
                        AllExtendsAndDecls.push_back(&Header);
                    }
                }
            }
            AllOk &= Nominals.validateExtensions(AllExtendsAndDecls);
            for (const auto* Header : Decls)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                if (Header->AstDecl && Header->AstDecl->getKind() == frontend::ast::DeclKind::Func)
                {
                    AllOk &= Services.Types.resolveFuncSignature(Header->Def, Header->Origin.HostInstanceKey, Header->Origin.HostInstanceKey ? Header->LexicalScope : ScopeId{});
                    for (const hir::DefId OrigDef : Session.findLoweredOriginalImplChain(Header->Def))
                    {
                        AllOk &= Services.Types.resolveFuncSignature(OrigDef, Header->Origin.HostInstanceKey, Header->Origin.HostInstanceKey ? Header->LexicalScope : ScopeId{});
                    }
                }
                else if (Header->Kind == SemDeclKind::GlobalVar || Header->Kind == SemDeclKind::StaticField)
                {
                    AllOk &= Services.Types.resolveGlobalDeclType(Header->Def, Header->Origin.HostInstanceKey, Header->Origin.HostInstanceKey ? Header->LexicalScope : ScopeId{});
                }
            }
            AllOk &= Nominals.checkHierarchies(Decls);
            if (AllOk)
            {
                for (const auto* Header : Decls)
                {
                    if (Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum)
                    {
                        Services.enqueueRequiredMethods(Header->Def, nullptr);
                    }
                }
            }
            if (!Modules.empty())
            {
                AllOk &= Nominals.checkExtensionConflicts(Modules, Decls);
            }
            const DeclAttrSummary EmptySummary;
            const PostSignatureFfiChecker FfiHooks{
                .CheckExternalFunc = [&Services](hir::DefId Def, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
                {
                    return Services.Ffi.checkExternalFuncSignature(Def, Sig, Source, Span);
                },
                .CheckFfiType = [&Services](hir::TypeId Type, hir::AbiKind Abi, bool, core::SourceId Source, core::SourceRange Span)
                {
                    return Services.Ffi.checkExternalGlobalType(Type, Abi, Source, Span);
                },
            };
            for (const auto* Header : Decls)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                if (Header->requiresAttributeDecode() && Header->DecodedAttrs == nullptr)
                {
                    AllOk = false;
                }
                else
                {
                    const auto& Summary = Header->DecodedAttrs ? *Header->DecodedAttrs : EmptySummary;
                    AllOk &= Services.AttrDecoder.validatePostSignatureContext(Header->Def, Header->Origin.HostInstanceKey, Summary, FfiHooks);
                }
                if (const auto* Members = Session.findExpandedContainer(Header->Def, nullptr))
                {
                    AllOk &= Services.OverloadChecker.checkScopeOverloads(Members->ContainerScope);
                }
                AllOk &= Services.Visibility.checkPublicSignatureConsistency(InstantiatedDeclKey{Header->Def, Header->Origin.HostInstanceKey});
            }
            return AllOk;
        }

        // A mounted validator occupies its target's position. Interleave the
        // nested containers here so that a later sibling block cannot run first.
        void collectValidations(SemaSession& Session, const ExpandedContainer& Cont, const hir::MonomorphKey* Instance, std::vector<StaticValidationWorkItem>& Out)
        {
            auto It = Cont.ValidationItems.begin();
            const auto AppendThrough = [&](std::uint32_t Order)
            {
                while (It != Cont.ValidationItems.end())
                {
                    const StaticValidationItem* Item = *It;
                    if (Item->Position && Item->Position->ExpandedOrder.value_or(UINT32_MAX) > Order)
                    {
                        break;
                    }
                    ++It;
                    const auto* Target = Item->TargetDeclDef.valid() ? Session.findLoadedDeclHeader(Item->TargetDeclDef) : nullptr;
                    if (Instance || !Target || !Target->IsTemplate)
                    {
                        Out.push_back({Item, Instance});
                    }
                }
            };
            for (std::size_t I = 0; I < Cont.OrderedDecls.size(); ++I)
            {
                if (I < Cont.DeclarationPositions.size())
                {
                    AppendThrough(Cont.DeclarationPositions[I].ExpandedOrder.value_or(UINT32_MAX));
                }
                const auto Def = Cont.OrderedDecls[I];
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (Header && !Header->IsTemplate)
                {
                    if (const auto* Nested = Session.findExpandedContainer(Def, nullptr))
                    {
                        collectValidations(Session, *Nested, Instance, Out);
                    }
                }
            }
            AppendThrough(UINT32_MAX);
        }

        // Input indices are canonical path ranks. Module IDs only identify graph vertices.
        std::vector<ModuleScc> buildTopologicalSccs(const ModuleGraph& Graph, std::span<const ModuleId> PackageModules)
        {
            const std::size_t N = PackageModules.size();
            std::unordered_map<ModuleId, std::size_t> IndexByMod;
            for (std::size_t I = 0; I < N; ++I)
            {
                IndexByMod[PackageModules[I]] = I;
            }

            // Intra-package edges (Dep -> User so dependencies come first).
            std::vector<std::vector<std::size_t>> Adj(N);
            for (std::size_t I = 0; I < N; ++I)
            {
                for (const ModuleDepEdge& Edge : Graph.dependenciesOf(PackageModules[I]))
                {
                    if (const auto It = IndexByMod.find(Edge.Target); It != IndexByMod.end() && It->second != I)
                    {
                        Adj[It->second].push_back(I);
                    }
                }
            }

            const core::CondensationGraph Condensation = core::computeCondensationGraph(N, Adj);
            const std::vector<std::size_t> CompOrder = core::topologicalOrderCondensation(Condensation, [&](std::size_t Left, std::size_t Right)
                                                                                          {
                                                                                              return Condensation.Components[Left].front() < Condensation.Components[Right].front();
                                                                                          });

            std::vector<ModuleScc> Ordered;
            Ordered.reserve(CompOrder.size());
            std::uint32_t SccIdx = 0U;
            for (const std::size_t Cid : CompOrder)
            {
                ModuleScc Scc;
                Scc.SccIndex = SccIdx++;
                for (const std::size_t M : Condensation.Components[Cid])
                {
                    Scc.Modules.push_back(PackageModules[M]);
                }
                Ordered.push_back(std::move(Scc));
            }
            return Ordered;
        }

        bool forEachHirModule(SemaSession& Session, const ModuleScc& Scc, auto& HirModulesById, const auto& ProcessModule)
        {
            bool AllOk = true;
            for (const ModuleId ModId : Scc.Modules)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                const SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
                if (SrcMod == nullptr)
                {
                    continue;
                }

                // Even a source module with no expanded declarations participates in package sealing.
                auto& HirMod = HirModulesById[ModId];
                if (HirMod == nullptr)
                {
                    HirMod = std::make_unique<hir::HirModule>(ModId.Index, std::string(SrcMod->canonicalPath()));
                }
                if (const ExpandedContainer* Container = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr))
                {
                    AllOk &= ProcessModule(*HirMod, concreteDeclarations(Session, *Container));
                }
            }
            return AllOk;
        }

        std::string paramStackBytesFailureReason(hir::ParamStackBytesError Error)
        {
            switch (Error)
            {
            case hir::ParamStackBytesError::MissingLayout:
                return "Win32 decorated parameter stack byte count requires resolved parameter layouts";
            case hir::ParamStackBytesError::UnsupportedCallingConvention:
                return "calling convention is not supported by the active target";
            case hir::ParamStackBytesError::InvalidType:
                return "Win32 decorated parameter signature contains an invalid runtime type";
            case hir::ParamStackBytesError::Overflow:
                return "Win32 decorated parameter stack byte count exceeds representable limit";
            }
            return "Win32 decorated parameter stack byte count exceeds representable limit";
        }
    } // namespace

    SemaDriver::SemaDriver(SemaSession& Session)
        : Session(Session),
          Services(std::make_unique<PhaseServices>(Session))
    {
    }

    SemaDriver::~SemaDriver() = default;

    SemaPasses SemaDriver::passes() noexcept
    {
        return {Services->AttrDecoder, Services->Ffi, Services->Expander, Services->Services, Services->Types, Services->Evaluator, Services->Checker};
    }

    void SemaDriver::setMemberBindingObserver(MemberBindingObserver* Observer) noexcept
    {
        Services->Checker.setMemberBindingObserver(Observer);
    }

    const SymbolMangler& SemaDriver::mangler() const noexcept
    {
        return Services->Mangler;
    }

    SemaPhase SemaDriver::currentPhase() const noexcept
    {
        return CurrentPhase;
    }

    bool SemaDriver::shouldStop(SemaCompileOutput& Output) const noexcept
    {
        if (Session.options().Cancel.isCancelled())
        {
            Output.Cancelled = true;
            return true;
        }
        if (const ModuleLoadError* Err = Session.firstModuleLoadFailure())
        {
            Output.LoadFailure = *Err;
            return true;
        }
        return false;
    }

    SemaCompileOutput SemaDriver::compilePackage(std::span<const ModuleId> PackageModules)
    {
        // Resolve ties in every phase by canonical path, including import diagnostics and SCC ordering.
        std::vector<ModuleId> SortedMods(PackageModules.begin(), PackageModules.end());
        std::sort(SortedMods.begin(), SortedMods.end(), [&](ModuleId A, ModuleId B)
                  {
                      const ModuleInterface* MA = Session.getModule(A);
                      const ModuleInterface* MB = Session.getModule(B);
                      const std::string_view PA = MA != nullptr ? MA->canonicalPath() : std::string_view{};
                      const std::string_view PB = MB != nullptr ? MB->canonicalPath() : std::string_view{};
                      return InitHookScheduler::compareCanonicalModuleSegments(PA, PB) < 0;
                  });

        SemaCompileOutput Output = compilePackageImpl(SortedMods);
        const bool Cancelled = Output.Cancelled || Session.options().Cancel.isCancelled();
        Session.diagEmitter().finishRequest(Cancelled);
        if (Cancelled)
        {
            SemaCompileOutput Empty;
            Empty.Cancelled = true;
            return Empty;
        }
        return Output;
    }

    SemaCompileOutput SemaDriver::compilePackageImpl(std::span<const ModuleId> PackageModules)
    {
        SemaCompileOutput Output;
        HirModuleMap HirModulesById;

        INK_RETURN_IF(shouldStop(Output), Output);

        // Phase 0: Initialize session, verify bootstrap, compute SCCs.
        CurrentPhase = SemaPhase::SessionInit;
        std::vector<ModuleScc> Sccs;
        if (!runPhase0InitializeSession(PackageModules, Sccs))
        {
            static_cast<void>(shouldStop(Output));
            return Output;
        }

        // Accumulate semantic errors without short-circuiting later phases.
        bool AllOk = true;
        for (const ModuleScc& Scc : Sccs)
        {
            INK_RETURN_IF(shouldStop(Output), Output);

            CurrentPhase = SemaPhase::ExpandDecls;
            AllOk &= runPhase1ExpandDecls(Scc);
            INK_RETURN_IF(shouldStop(Output), Output);

            CurrentPhase = SemaPhase::CheckSignaturesAndLayouts;
            AllOk &= runPhase2CheckSignatures(Scc);
            INK_RETURN_IF(shouldStop(Output), Output);

            CurrentPhase = SemaPhase::LowerBodiesAndFlow;
            AllOk &= runPhase3LowerBodies(Scc, HirModulesById);
            INK_RETURN_IF(shouldStop(Output), Output);

            CurrentPhase = SemaPhase::EvalGlobalsAndStaticValidate;
            AllOk &= runPhase4EvalAndValidate(Scc, HirModulesById);
            INK_RETURN_IF(shouldStop(Output), Output);
        }

        INK_RETURN_IF(!AllOk || Session.diagEmitter().hardErrorCount() > 0U || Session.diagEmitter().deniedWarningCount() > 0U, Output);

        if (!runPhase5SealPackage(PackageModules, HirModulesById, Output))
        {
            static_cast<void>(shouldStop(Output));
            return Output;
        }

        INK_RETURN_IF(shouldStop(Output), Output);

        CurrentPhase = SemaPhase::Completed;
        Output.Succeeded = Session.diagEmitter().hardErrorCount() == 0U && Session.diagEmitter().deniedWarningCount() == 0U && !Output.TargetFailure.has_value();
        if (Output.Succeeded)
        {
            Output.Owner = &Session;
        }
        return Output;
    }

    bool SemaDriver::runPhase0InitializeSession(std::span<const ModuleId> PackageModules, std::vector<ModuleScc>& OutSccs)
    {
        // Auto-discover any std.core / std.core.* modules registered in the session BEFORE creating root scopes
        // so NameResolver::bindPreludeNamespace binds std.core paths and activates core extensions immediately.
        if (Session.coreModules().empty() && Session.options().Mode != BootstrapMode::NoCore)
        {
            std::vector<ModuleId> DiscoveredCore;
            for (std::size_t I = 0U; I < Session.moduleCount(); ++I)
            {
                const ModuleId MId{static_cast<std::uint32_t>(I)};
                const ModuleInterface* Mod = Session.getModule(MId);
                if (Mod == nullptr || !Mod->isConcreteModule())
                {
                    continue;
                }
                const std::string_view Path = Mod->canonicalPath();
                if (Path == core::CoreModulePath || (Path.starts_with(core::CoreModulePath) && Path.size() > core::CoreModulePath.size() && Path[core::CoreModulePath.size()] == '.'))
                {
                    DiscoveredCore.push_back(MId);
                }
            }
            if (!DiscoveredCore.empty())
            {
                Session.setCoreModules(std::move(DiscoveredCore));
            }
        }

        // Hydrate WellKnownItems and TypeTable builtin bindings from loaded dependency modules (e.g., CheckOnly snapshots).
        for (const ModuleId DepModId : Session.loadedDependencyModules())
        {
            if (ModuleInterface* DepMod = Session.getModule(DepModId); DepMod != nullptr && DepMod->isConcreteModule())
            {
                const auto Hydrated = Session.unwrapModuleLoad(DepMod->hydrateWellKnownItems(Session.wellKnownItems()));
                INK_RETURN_IF(!Hydrated || !*Hydrated, false);
            }
        }
        {
            const auto& Items = Session.wellKnownItems();
            if (const auto StrDef = Items.tryGet(WellKnownItemKind::StringType))
            {
                Session.typeTable().bindBuiltinStringDef(*StrDef);
            }
            const auto SliceDef = Items.tryGet(WellKnownItemKind::SliceType);
            const auto MutSliceDef = Items.tryGet(WellKnownItemKind::MutSliceType);
            if (SliceDef && MutSliceDef)
            {
                Session.typeTable().bindBuiltinSliceDefs(*SliceDef, *MutSliceDef);
            }
            if (const auto TaskDef = Items.tryGet(WellKnownItemKind::TaskType))
            {
                Session.typeTable().bindTaskTemplate(*TaskDef);
            }
            if (const auto GenDef = Items.tryGet(WellKnownItemKind::GeneratorType))
            {
                Session.typeTable().bindGeneratorTemplate(*GenDef, hir::GeneratorKind::Sync);
            }
            if (const auto AsyncGenDef = Items.tryGet(WellKnownItemKind::AsyncGeneratorType))
            {
                Session.typeTable().bindGeneratorTemplate(*AsyncGenDef, hir::GeneratorKind::Async);
            }
            for (std::size_t KindIdx = 0U; KindIdx < static_cast<std::size_t>(WellKnownItemKind::Count); ++KindIdx)
            {
                const auto Kind = static_cast<WellKnownItemKind>(KindIdx);
                const auto Def = Items.tryGet(Kind);
                if (!Def.has_value())
                {
                    continue;
                }
                if (WellKnownItems::isComptimeOnlyBuiltinKind(Kind))
                {
                    const hir::TypeId Nom = Session.typeTable().internNominal(*Def, hir::TypeFlags::None);
                    Session.typeTable().updateNominalFlags(Nom, hir::TypeFlags::IsComptimeOnly);
                }
                else if (WellKnownItems::isRuntimeReflectHandleKind(Kind))
                {
                    Session.typeTable().bindRuntimeReflectHandle(*Def);
                    const hir::TypeId Nom = Session.typeTable().internNominal(*Def, hir::TypeFlags::None);
                    Session.typeTable().updateNominalFlags(Nom, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
                }
            }
        }

        // Verify pre-loaded bootstrap dependency bindings (std.builtin / std.core) in Phase 0 when present as external dependencies.
        const auto DepBuiltinMod = Session.findModuleByPath(BuiltinModulePath);
        if (DepBuiltinMod && Session.getSourceModule(*DepBuiltinMod) == nullptr && Session.options().Mode != BootstrapMode::BuildingBuiltin)
        {
            INK_RETURN_IF(!Session.wellKnownItems().verifyBuiltinModuleBindings(Session, *DepBuiltinMod), false);
        }
        if (Session.options().Mode == BootstrapMode::Normal && !Session.coreModules().empty())
        {
            const bool AllCoreExternal = std::ranges::all_of(Session.coreModules(), [&](ModuleId M)
                                                             {
                                                                 return Session.getSourceModule(M) == nullptr;
                                                             });
            if (AllCoreExternal)
            {
                INK_RETURN_IF(!Session.wellKnownItems().verifyCoreModuleBindings(Session, Session.coreModules()), false);
            }
        }

        // Initialize Prelude -> ModuleRoot scopes for all package source modules first so std.builtin
        // gets the exact same root scope structure as every other module.
        for (const ModuleId ModId : PackageModules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
            if (SrcMod != nullptr && !SrcMod->rootScope().valid())
            {
                const ScopeId PreludeScope = Session.nameResolver().createScope({}, ModId, ScopeKind::Prelude);
                const ScopeId RootScope = Session.nameResolver().createScope(PreludeScope, ModId, ScopeKind::ModuleRoot, SrcMod->moduleDef());
                SrcMod->setRootScope(RootScope);
            }
        }

        if (const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath); BuiltinMod && Session.getSourceModule(*BuiltinMod))
        {
            DeclExpander::registerBuiltinAttributes(Session, *BuiltinMod);
            DeclExpander::registerBuiltinPrimitives(Session, *BuiltinMod);
        }

        // Ingest explicit dependency edges from already-loaded external/metadata modules so cross-package cycles are detected.
        for (const ModuleId DepModId : Session.loadedDependencyModules())
        {
            if (ModuleInterface* DepMod = Session.getModule(DepModId); DepMod != nullptr && DepMod->isConcreteModule())
            {
                const auto Edges = Session.unwrapModuleLoad(DepMod->moduleImportEdges());
                INK_RETURN_IF(!Edges, false);
                for (const ModuleImportEdgeSummary& Edge : *Edges)
                {
                    Session.moduleGraph().addDependency(DepModId, ModuleDepEdge{Edge.TargetModule, Edge.IsDisambiguationProbe ? ModuleDepKind::DisambiguationProbe : ModuleDepKind::ExplicitImport, {}, {}});
                }
            }
        }

        // Record implicit dependencies on std.builtin and std.core when present.
        const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath);
        const auto Mode = Session.options().Mode;
        const bool AttachCoreDeps = Mode != BootstrapMode::NoCore && !Session.coreModules().empty();
        for (const ModuleId ModId : PackageModules)
        {
            const bool IsBuiltin = BuiltinMod.has_value() && *BuiltinMod == ModId;
            const bool IsCore = std::ranges::contains(Session.coreModules(), ModId);
            if (BuiltinMod && !IsBuiltin)
            {
                Session.moduleGraph().addDependency(ModId, ModuleDepEdge{*BuiltinMod, ModuleDepKind::ImplicitBuiltin, {}, {}});
            }
            if (AttachCoreDeps && !IsBuiltin && !IsCore)
            {
                for (const ModuleId CoreModId : Session.coreModules())
                {
                    if (CoreModId != ModId)
                    {
                        Session.moduleGraph().addDependency(ModId, ModuleDepEdge{CoreModId, ModuleDepKind::ImplicitCore, {}, {}});
                    }
                }
            }
        }

        // Verify cross-package DAG has no cycles & collect intra-package edges.
        bool ImportsValid = true;
        for (const ModuleId ModId : PackageModules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            ImportsValid = Services->Expander.collectModuleImports(ModId) && ImportsValid;
        }
        INK_RETURN_IF(!ImportsValid, false);

        std::vector<std::string> CyclePackages;
        if (Session.moduleGraph().hasPackageCycle(CyclePackages))
        {
            std::string CyclePath;
            for (std::size_t I = 0U; I < CyclePackages.size(); ++I)
            {
                if (I > 0U)
                {
                    CyclePath.append(" -> ");
                }
                CyclePath.append(CyclePackages[I]);
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaCrossPackageCycle>({}, {}, CyclePath);
            return false;
        }

        OutSccs = buildTopologicalSccs(Session.moduleGraph(), PackageModules);
        return true;
    }

    bool SemaDriver::runPhase1ExpandDecls(const ModuleScc& Scc)
    {
        bool Ok = Services->Expander.expandModuleScc(Scc.Modules);
        if (const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath); BuiltinMod && std::ranges::contains(Scc.Modules, *BuiltinMod) && Session.getSourceModule(*BuiltinMod) != nullptr)
        {
            if (Session.options().Mode == BootstrapMode::BuildingBuiltin || !Session.wellKnownItems().isBound(WellKnownItemKind::OptionalType))
            {
                Ok &= DeclExpander::bindBuiltinModuleDeclarations(Session, *BuiltinMod);
            }
        }
        if (!Session.coreModules().empty())
        {
            const auto CoreRoot = Session.findModuleByPath(core::CoreModulePath);
            if (CoreRoot && std::ranges::contains(Scc.Modules, *CoreRoot) && Session.getSourceModule(*CoreRoot) != nullptr && !Session.wellKnownItems().isBound(WellKnownItemKind::RangeType))
            {
                Ok &= DeclExpander::bindCoreModuleDeclarations(Session, Session.coreModules());
            }
        }
        if (const auto TaskMod = Session.findModuleByPath(core::TaskModulePath); TaskMod && std::ranges::contains(Scc.Modules, *TaskMod))
        {
            if (const auto* SrcMod = Session.getSourceModule(*TaskMod); SrcMod != nullptr && SrcMod->packageName() == core::TaskModulePath && !Session.wellKnownItems().isBound(WellKnownItemKind::TaskType))
            {
                Ok &= DeclExpander::bindTaskModuleDeclarations(Session, *TaskMod);
            }
        }
        if (const auto IterMod = Session.findModuleByPath(core::IterModulePath); IterMod && std::ranges::contains(Scc.Modules, *IterMod))
        {
            if (const auto* SrcMod = Session.getSourceModule(*IterMod); SrcMod != nullptr && SrcMod->packageName() == core::IterModulePath && !Session.wellKnownItems().isBound(WellKnownItemKind::GeneratorType))
            {
                Ok &= DeclExpander::bindIterModuleDeclarations(Session, *IterMod);
            }
        }
        if (const auto CollMod = Session.findModuleByPath(core::CollectionsModulePath); CollMod && std::ranges::contains(Scc.Modules, *CollMod))
        {
            if (const auto* SrcMod = Session.getSourceModule(*CollMod); SrcMod != nullptr && SrcMod->packageName() == core::CollectionsModulePath && Session.options().AuthorizedStdPackage == core::CollectionsModulePath && !Session.wellKnownItems().isBound(WellKnownItemKind::TakeBufferElementIntrinsic))
            {
                Ok &= DeclExpander::bindCollectionsModuleDeclarations(Session, *CollMod);
            }
        }
        if (const auto ConcMod = Session.findModuleByPath(core::ConcurrencyModulePath); ConcMod && std::ranges::contains(Scc.Modules, *ConcMod))
        {
            if (const auto* SrcMod = Session.getSourceModule(*ConcMod); SrcMod != nullptr && SrcMod->packageName() == core::ConcurrencyModulePath && Session.options().Mode == BootstrapMode::BuildingStdConcurrency && !Session.wellKnownItems().isBound(WellKnownItemKind::MutexType))
            {
                Ok &= DeclExpander::bindConcurrencyModuleDeclarations(Session, *ConcMod);
            }
        }
        // Register any custom AttributeDecl definitions in the SCC before Phase 1 template checks so companion record structs exist.
        const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
        for (const ModuleId ModId : Scc.Modules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.Kind == SemDeclKind::Attribute && Header.AstDecl != nullptr && Header.AstDecl->getKind() == frontend::ast::DeclKind::Attribute)
                {
                    if (Session.findAttributeDef(Header.Def) == nullptr)
                    {
                        Ok &= Services->AttrResolver.parseCustomAttributeDecl(Header.Def, *frontend::ast::cast<frontend::ast::AttributeDecl>(Header.AstDecl), Header.LexicalScope);
                    }
                }
            }
        }
        // Run Phase 1 template definition checks on every template declaration in the SCC (outer templates before nested templates so container scopes inherit outer TemplateParamScope).
        for (const ModuleId ModId : Scc.Modules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const auto* SrcMod = Session.getSourceModule(ModId);
            const hir::DefId ModDef = SrcMod != nullptr ? SrcMod->moduleDef() : hir::DefId{};
            for (const bool NestedPass : {false, true})
            {
                for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
                {
                    if (!Header.IsTemplate || Header.AstDecl == nullptr)
                    {
                        continue;
                    }
                    const bool IsNested = Header.OwnerDef.valid() && Header.OwnerDef != ModDef;
                    if (IsNested != NestedPass)
                    {
                        continue;
                    }
                    static_cast<void>(Services->Phase1.checkTemplateDefinition(Header.Def, Header.AstDecl, Header.LexicalScope));
                }
            }
        }
        return Ok && Session.diagEmitter().hardErrorCount() == ErrorsBefore;
    }

    bool SemaDriver::runPhase2CheckSignatures(const ModuleScc& Scc)
    {
        std::vector<ModuleId> Modules;
        std::vector<const SemDeclHeader*> Decls;
        for (const ModuleId ModId : Scc.Modules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
            if (SrcMod == nullptr)
            {
                continue;
            }
            const ExpandedContainer* Container = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr);
            if (Container == nullptr)
            {
                continue;
            }

            Modules.push_back(ModId);
            appendConcreteHeaders(Session, *Container, Decls);
        }

        // Imports within an SCC can point in either direction. Finish each pass
        // across the entire component before consumers inspect cross-module data.
        bool AllOk = checkConcreteSignatures(Session, *Services, Decls, Modules);
        for (const ModuleId ModId : Modules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            AllOk &= Services->OverloadChecker.checkModuleOverloads(ModId);
        }
        if (Session.options().Mode == BootstrapMode::BuildingBuiltin)
        {
            if (const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath); BuiltinMod && std::ranges::contains(Modules, *BuiltinMod))
            {
                AllOk &= Session.wellKnownItems().verifyBuiltinModuleBindings(Session, *BuiltinMod);
            }
        }
        return AllOk;
    }

    bool SemaDriver::runPhase3LowerBodies(const ModuleScc& Scc, HirModuleMap& HirModulesById)
    {
        const auto IsConcreteFunction = [this](hir::DefId Def)
        {
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def);
            return Header && !Header->IsTemplate && Header->AstDecl && Header->AstDecl->getKind() == frontend::ast::DeclKind::Func;
        };
        const auto IsConcreteDecorator = [this](hir::DefId Def)
        {
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def);
            return Header && !Header->IsTemplate && Header->Kind == SemDeclKind::Decorator && Header->AstDecl && Header->AstDecl->getKind() == frontend::ast::DeclKind::Decorator;
        };
        const auto LowerBodies = [&](hir::HirModule& HirMod, std::span<const hir::DefId> Decls)
        {
            // Validate field and parameter defaults even when no call uses them.
            bool AllOk = true;
            for (const hir::DefId DeclDef : Decls)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                if (IsConcreteFunction(DeclDef))
                {
                    AllOk &= Services->Checker.checkDefaultArguments(DeclDef);
                }
                else if (const auto* Header = Session.findLoadedDeclHeader(DeclDef); Header && Header->Kind == SemDeclKind::Field)
                {
                    AllOk &= Services->Checker.checkFieldDefault(DeclDef);
                }
            }

            // Cleanup checks consume the actual receiver reads of a concrete
            // destructor. Make those bodies available independently of source
            // order, while retaining declaration order in the published HIR.
            std::vector<const hir::HirFuncBody*> Bodies(Decls.size());
            for (bool LowerDestructors : {true, false})
            {
                for (std::size_t I = 0; I < Decls.size(); ++I)
                {
                    INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                    const auto Def = Decls[I];
                    const bool IsFunc = IsConcreteFunction(Def);
                    const bool IsDeco = !IsFunc && IsConcreteDecorator(Def);
                    if ((!IsFunc && !IsDeco) || (Session.findLoadedDeclHeader(Def)->Kind == SemDeclKind::DeinitMethod) != LowerDestructors)
                    {
                        continue;
                    }
                    const auto* Fn = Session.findFunctionDetail(Def);
                    if (Fn && Fn->HasBody)
                    {
                        for (const hir::DefId OrigDef : Session.findLoweredOriginalImplChain(Def))
                        {
                            const hir::HirFuncBody* OrigBody = Services->Checker.checkAndLowerFunctionBody(OrigDef, nullptr);
                            AllOk &= OrigBody != nullptr;
                            if (OrigBody != nullptr)
                            {
                                HirMod.addConcreteFunction(OrigBody);
                            }
                        }
                        Bodies[I] = Services->Checker.checkAndLowerFunctionBody(Def, nullptr);
                        AllOk &= Bodies[I] != nullptr;
                    }
                }
            }
            for (const auto* Body : Bodies)
            {
                if (Body)
                {
                    HirMod.addConcreteFunction(Body);
                }
            }
            AllOk &= Services->Checker.verifyConstructorDelegation(Decls);
            return AllOk;
        };
        bool AllOk = forEachHirModule(Session, Scc, HirModulesById, LowerBodies);
        AllOk &= drainFunctionWorklist(Scc.Modules.front(), HirModulesById);
        return AllOk;
    }

    bool SemaDriver::drainFunctionWorklist(ModuleId FallbackModule, HirModuleMap& HirModulesById)
    {
        bool AllOk = true;
        auto EnqueueCoroutineHandles = [&]()
        {
            const auto& Types = Session.typeTable();
            for (const auto& [RawKey, InternedKey] : Types.allInternedMonomorphKeys())
            {
                if (const auto InstTy = Types.findNominal(InternedKey->TemplateDef, InternedKey))
                {
                    if (Types.isTaskInstance(*InstTy) || Types.isGeneratorInstance(*InstTy, hir::GeneratorKind::Sync) || Types.isGeneratorInstance(*InstTy, hir::GeneratorKind::Async))
                    {
                        const auto* TplHdr = Session.findLoadedDeclHeader(InternedKey->TemplateDef);
                        const bool HasRealTemplate = TplHdr != nullptr && TplHdr->IsTemplate && (TplHdr->AstDecl != nullptr || Session.getSourceModule(ModuleId{TplHdr->Def.ModuleIndex}) == nullptr || Session.findTemplateSkeleton(TplHdr->Def) != nullptr);
                        if (HasRealTemplate)
                        {
                            Services->enqueueRequiredMethods(InternedKey->TemplateDef, InternedKey);
                        }
                    }
                }
            }
        };
        EnqueueCoroutineHandles();
        while (!Services->FunctionWorklist.empty())
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const MonomorphWorkItem Item = Services->FunctionWorklist.front();
            Services->FunctionWorklist.pop_front();
            const ModuleId OwnerMod{Item.FuncDef.ModuleIndex};
            if (Item.InstanceKey == nullptr && Session.getSourceModule(OwnerMod) == nullptr)
            {
                continue;
            }
            ExpansionResult<const hir::HirFuncBody*> Inst = Item.InstanceKey ? Services->Instantiator.instantiateFunction(Item.FuncDef, *Item.InstanceKey, OwnerMod, Item.BaseDepth, Item.BaseTrace, Item.UseSource, Item.UseSpan) : ExpansionResult<const hir::HirFuncBody*>(Services->Checker.checkAndLowerFunctionBody(Item.FuncDef, nullptr, Item.UseSource, Item.UseSpan));
            if (!Inst.has_value() || *Inst == nullptr)
            {
                AllOk = false;
                continue;
            }
            const ModuleId TargetModId = HirModulesById.contains(OwnerMod) ? OwnerMod : FallbackModule;
            auto& HirMod = HirModulesById[TargetModId];
            if (HirMod != nullptr)
            {
                HirMod->addConcreteFunction(*Inst);
            }
            EnqueueCoroutineHandles();
        }
        return AllOk;
    }

    bool SemaDriver::runPhase4EvalAndValidate(const ModuleScc& Scc, HirModuleMap& HirModulesById)
    {
        const auto EvaluateGlobals = [this](hir::HirModule& HirMod, std::span<const hir::DefId> Decls)
        {
            // Evaluate all top-level constants before checking runtime initializers.
            bool AllOk = true;
            for (const hir::DefId DeclDef : Decls)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header != nullptr && (Header->Kind == SemDeclKind::GlobalVar || Header->Kind == SemDeclKind::StaticField) && Header->IsComptime)
                {
                    AllOk &= Services->Checker.evalComptimeConstDecl(DeclDef);
                }
            }

            for (const hir::DefId DeclDef : Decls)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header == nullptr || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField) || Header->IsComptime)
                {
                    continue;
                }
                hir::HirGlobalVar GlobalVar;
                const hir::HirFuncBody* DynInit = nullptr;
                if (!Services->Checker.checkGlobalVarInit(DeclDef, GlobalVar, DynInit))
                {
                    AllOk = false;
                    continue;
                }
                HirMod.addGlobalVar(GlobalVar);
                if (DynInit != nullptr)
                {
                    HirMod.addConcreteFunction(DynInit);
                }
            }
            return AllOk;
        };
        bool AllOk = forEachHirModule(Session, Scc, HirModulesById, EvaluateGlobals);
        // Enqueue concrete container static validation items (comptime { ... }) in deterministic expansion order ahead of generic-instance validations.
        std::vector<StaticValidationWorkItem> ConcreteValidations;
        for (const ModuleId ModId : Scc.Modules)
        {
            const SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
            if (SrcMod == nullptr)
            {
                continue;
            }
            if (const auto* Cont = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr))
            {
                collectValidations(Session, *Cont, nullptr, ConcreteValidations);
            }
        }
        for (auto It = ConcreteValidations.rbegin(); It != ConcreteValidations.rend(); ++It)
        {
            Services->ValidationWorklist.push_front(*It);
        }

        AllOk &= drainDeferredWork(Scc.Modules.front(), HirModulesById);
        return AllOk;
    }

    bool SemaDriver::drainDeferredWork(ModuleId FallbackModule, HirModuleMap& HirModulesById)
    {
        bool AllOk = true;
        const auto ExecuteValidation = [&](const StaticValidationWorkItem& Work)
        {
            const Phase4ValidationKey Key{Work.Item, Work.InstanceKey};
            INK_RETURN_IF(!Work.Item || !Services->ExecutedValidations.insert(Key).second, true);
            return Work.Item->DecoratorAst ? Services->Decorators.runStaticValidationDecorator(*Work.Item, Work.InstanceKey) : Services->Checker.executeComptimeBlockDecl(*Work.Item, Work.InstanceKey);
        };
        while (!Services->FunctionWorklist.empty() || !Services->StaticFieldWorklist.empty() || !Services->InstanceOutputWorklist.empty() || !Services->ValidationWorklist.empty())
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            AllOk &= drainFunctionWorklist(FallbackModule, HirModulesById);
            while (!Services->StaticFieldWorklist.empty())
            {
                const GenericStaticFieldWorkItem FieldItem = Services->StaticFieldWorklist.front();
                Services->StaticFieldWorklist.pop_front();
                hir::HirGlobalVar GlobalVar;
                const hir::HirFuncBody* DynInit = nullptr;
                if (!Services->Checker.checkGlobalVarInit(FieldItem.FieldDef, GlobalVar, DynInit, FieldItem.InstanceKey))
                {
                    AllOk = false;
                    continue;
                }
                const ModuleId OwnerMod{FieldItem.FieldDef.ModuleIndex};
                const ModuleId TargetModId = HirModulesById.contains(OwnerMod) ? OwnerMod : FallbackModule;
                if (auto& HirMod = HirModulesById[TargetModId]; HirMod != nullptr)
                {
                    HirMod->addGlobalVar(GlobalVar);
                    if (DynInit != nullptr)
                    {
                        HirMod->addConcreteFunction(DynInit);
                    }
                }
            }
            while (!Services->InstanceOutputWorklist.empty())
            {
                const InstanceOutputWorkItem OutWork = Services->InstanceOutputWorklist.front();
                Services->InstanceOutputWorklist.pop_front();
                InstanceOutputPlan* Plan = Session.instanceOutputRegistry().findMutablePlan(OutWork.HostKey);
                if (Plan == nullptr || Plan->Invalidated || Plan->Generation != OutWork.Generation || Plan->Committed)
                {
                    continue;
                }
                bool PlanOk = Services->Expander.expandInstanceAuxiliaryPlan(*Plan);
                const ModuleId TargetModId = HirModulesById.contains(Plan->HostDefModule) ? Plan->HostDefModule : FallbackModule;
                auto& HirMod = HirModulesById[TargetModId];
                std::vector<const SemDeclHeader*> AuxDecls;
                appendConcreteHeaders(Session, Plan->Declarations, AuxDecls);
                PlanOk &= checkConcreteSignatures(Session, *Services, AuxDecls, {});
                PlanOk &= Services->OverloadChecker.checkScopeOverloads(Plan->AuxiliaryScope);
                for (const auto* AuxHdr : AuxDecls)
                {
                    const auto AuxDef = AuxHdr->Def;
                    const auto* Host = AuxHdr->Origin.HostInstanceKey;
                    if (AuxHdr->AstDecl && AuxHdr->AstDecl->getKind() == frontend::ast::DeclKind::Func)
                    {
                        if (const auto* FnDet = Session.findFunctionDetail(AuxDef, Host); FnDet != nullptr && FnDet->HasBody)
                        {
                            const auto Lower = [&](hir::DefId Def)
                            {
                                const auto* Body = Services->Checker.checkAndLowerFunctionBody(Def, Host);
                                INK_RETURN_IF(!Body, false);
                                if (HirMod)
                                {
                                    HirMod->addConcreteFunction(Body);
                                }
                                return true;
                            };
                            for (const auto Original : Session.findLoweredOriginalImplChain(AuxDef))
                            {
                                PlanOk &= Lower(Original);
                            }
                            PlanOk &= Lower(AuxDef);
                        }
                    }
                    else if (AuxHdr->Kind == SemDeclKind::GlobalVar || AuxHdr->Kind == SemDeclKind::StaticField)
                    {
                        if (AuxHdr->IsComptime)
                        {
                            PlanOk &= Services->Checker.evalComptimeConstDecl(AuxDef, {}, {}, Host);
                        }
                        else
                        {
                            hir::HirGlobalVar GlobalVar;
                            const hir::HirFuncBody* DynInit = nullptr;
                            if (Services->Checker.checkGlobalVarInit(AuxDef, GlobalVar, DynInit, Host))
                            {
                                if (HirMod != nullptr)
                                {
                                    HirMod->addGlobalVar(GlobalVar);
                                    if (DynInit != nullptr)
                                    {
                                        HirMod->addConcreteFunction(DynInit);
                                    }
                                }
                            }
                            else
                            {
                                PlanOk = false;
                            }
                        }
                    }
                }
                std::vector<StaticValidationWorkItem> Validations;
                collectValidations(Session, Plan->Declarations, Plan->HostKey, Validations);
                for (const auto& Work : Validations)
                {
                    PlanOk &= ExecuteValidation(Work);
                }
                if (PlanOk)
                {
                    Session.instanceOutputRegistry().commitPlan(OutWork.HostKey, OutWork.Generation);
                }
                else
                {
                    AllOk = false;
                }
            }
            if (!Services->ValidationWorklist.empty())
            {
                const StaticValidationWorkItem ValWork = Services->ValidationWorklist.front();
                Services->ValidationWorklist.pop_front();
                AllOk &= ExecuteValidation(ValWork);
            }
        }
        return AllOk;
    }

    bool SemaDriver::runPhase5SealPackage(std::span<const ModuleId> PackageModules, HirModuleMap& HirModulesById, SemaCompileOutput& Output)
    {
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        std::vector<const hir::HirModule*> HirModPtrs;
        HirModPtrs.reserve(HirModulesById.size());
        for (const ModuleId ModId : PackageModules)
        {
            if (const auto ModIt = HirModulesById.find(ModId); ModIt != HirModulesById.end() && ModIt->second != nullptr)
            {
                HirModPtrs.push_back(ModIt->second.get());
            }
        }

        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        // 1. Pre-seal finalization (still in Phase 4): global allocator method instantiation and unit-test dispatch synthesis.
        CurrentPhase = SemaPhase::EvalGlobalsAndStaticValidate;
        GlobalAllocatorValidator AllocValidator(Session);
        const auto AllocRes = Session.diagEmitter().unwrapOrEmitError(AllocValidator.validatePackageAllocator(PackageModules, HirModPtrs));
        INK_RETURN_IF(!AllocRes || Session.firstModuleLoadFailure() != nullptr || Session.options().Cancel.isCancelled(), false);

        // Bridge targets can be the first use of a concrete method of a generic host.
        if (*AllocRes && (*AllocRes)->DefinedInCurrentPackage)
        {
            const auto& Alloc = **AllocRes;
            const auto* Hdr = Session.findLoadedDeclHeader(Alloc.DeclDef);
            INK_RETURN_IF(!Hdr, false);
            for (const auto& Method : {Alloc.AllocMethod, Alloc.FreeMethod})
            {
                Services->enqueueFunction(Method.MethodDef, Method.InstanceKey, 0U, nullptr, Hdr->Origin.Source, Hdr->Origin.Span);
            }
            INK_RETURN_IF(!drainDeferredWork(ModuleId{Alloc.DeclDef.ModuleIndex}, HirModulesById), false);
        }

        // Synthesize per-module unit-test dispatch functions BEFORE entering read-only Phase 5 SealPackage (arch-sema-emission).
        std::vector<std::pair<hir::DefId, std::vector<hir::DefId>>> PendingUnitTestDispatches;
        if (Session.options().IsUnitTestBuild)
        {
            const hir::TypeId U32Type = hir::TypeTable::builtin(hir::BuiltinType::U32);
            const hir::TypeId BoolType = hir::TypeTable::builtin(hir::BuiltinType::Bool);
            const hir::TypeId VoidType = hir::TypeTable::builtin(hir::BuiltinType::Void);

            for (const ModuleId ModId : PackageModules)
            {
                std::vector<hir::DefId> TestFuncs;
                std::unordered_set<core::Name> UsedNames;
                std::uint32_t MaxOrder = 0U;
                for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
                {
                    UsedNames.insert(Header.Name);
                    MaxOrder = std::max(MaxOrder, Header.ExpandedOrder);
                    if (Header.Kind == SemDeclKind::Function && !Header.IsTemplate && !Header.IsComptime && !Header.IsSynthesized && Header.Origin.HostInstanceKey == nullptr && Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsUnitTest)
                    {
                        TestFuncs.push_back(Header.Def);
                    }
                }
                if (TestFuncs.empty())
                {
                    continue;
                }
                std::sort(TestFuncs.begin(), TestFuncs.end(), [&](hir::DefId A, hir::DefId B)
                          {
                              const SemDeclHeader* HA = Session.findLoadedDeclHeader(A);
                              const SemDeclHeader* HB = Session.findLoadedDeclHeader(B);
                              const std::uint32_t OA = HA != nullptr ? HA->ExpandedOrder : 0U;
                              const std::uint32_t OB = HB != nullptr ? HB->ExpandedOrder : 0U;
                              return OA != OB ? OA < OB : A.LocalDefIndex < B.LocalDefIndex;
                          });

                core::Name DispatchName = core::NAME_None;
                for (std::uint32_t Suffix = 0U;; ++Suffix)
                {
                    const core::Name Candidate = core::NamePool::instance().intern("inkTestDispatch" + std::to_string(Suffix));
                    if (!UsedNames.contains(Candidate))
                    {
                        DispatchName = Candidate;
                        break;
                    }
                }

                const SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
                SemDeclHeader DispatchHdr;
                DispatchHdr.Kind = SemDeclKind::Function;
                DispatchHdr.Name = DispatchName;
                DispatchHdr.Visibility = frontend::ast::VisibilityKind::Private;
                DispatchHdr.IsSynthesized = true;
                DispatchHdr.ExpandedOrder = MaxOrder + 1U;
                DispatchHdr.Origin.Source = SrcMod != nullptr ? SrcMod->sourceId() : core::SourceId{};
                DispatchHdr.Origin.KeywordOriginModule = ModId;
                if (SrcMod != nullptr)
                {
                    DispatchHdr.OwnerDef = SrcMod->moduleDef();
                    DispatchHdr.LexicalScope = SrcMod->rootScope();
                }
                const hir::DefId DispatchDef = Session.allocateDefId(ModId, DispatchHdr);

                const std::array<hir::SemFuncParam, 1U> DispatchParams{hir::SemFuncParam{U32Type}};
                SemFunctionDetail DispatchDetail;
                DispatchDetail.Signature.CanonicalSig.Abi = hir::AbiKind::Ink;
                DispatchDetail.Signature.CanonicalSig.Spelling = frontend::ast::FuncTypeSpelling::Func;
                DispatchDetail.Signature.CanonicalSig.Params = Session.hirArena().copySlice(std::span<const hir::SemFuncParam>(DispatchParams));
                DispatchDetail.Signature.CanonicalSig.ReturnType = VoidType;
                SemParamDetail ParamInfo;
                ParamInfo.Name = core::NamePool::instance().intern("ordinal");
                ParamInfo.Type = U32Type;
                DispatchDetail.Signature.Params.push_back(ParamInfo);
                DispatchDetail.HasBody = true;
                Session.storeFunctionDetail(DispatchDef, DispatchDetail);

                hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
                hir::HirFunctionHeader FuncHdr;
                FuncHdr.OwnerDef = DispatchDef;
                FuncHdr.Signature = DispatchDetail.Signature.CanonicalSig;
                FuncHdr.Source = DispatchHdr.Origin.Source;
                const hir::CleanupScopeId ParamScope = Builder.beginFunction(FuncHdr);
                Builder.setCurrentSource(DispatchHdr.Origin.Source, {});

                hir::HirSlotDesc OrdSlotDesc;
                OrdSlotDesc.Kind = hir::LocalSlotKind::Param;
                OrdSlotDesc.Name = ParamInfo.Name;
                OrdSlotDesc.Type = U32Type;
                OrdSlotDesc.DeclarationScope = ParamScope;
                const hir::LocalSlotId OrdSlot = Builder.allocateSlot(OrdSlotDesc);

                const hir::CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
                std::vector<const hir::HirStmt*> BodyStmts;
                BodyStmts.reserve(TestFuncs.size() + 1U);
                for (std::uint32_t Ord = 0U; Ord < static_cast<std::uint32_t>(TestFuncs.size()); ++Ord)
                {
                    const hir::DefId TestDef = TestFuncs[Ord];
                    const hir::ConstValId OrdConstId = Session.constValPool().intern(ComptimeValue::makeUnsignedInt(U32Type, *core::IntegerBits::fromUnsigned(32U, Ord)));
                    const hir::HirExpr* OrdRef = Builder.buildSlotRef(OrdSlot, U32Type, hir::PlaceCategory::ConstPlace, {});
                    const hir::HirExpr* OrdLit = Builder.buildConstVal(OrdConstId, U32Type, hir::PlaceCategory::Rvalue, {});
                    const hir::HirExpr* Cond = Builder.buildBinaryArith(hir::HirBinaryOpKind::Eq, OrdRef, OrdLit, BoolType, {});

                    const hir::CleanupScopeId ThenScope = Builder.pushCleanupScope(BodyScope);
                    hir::HirCallDesc CallDesc;
                    CallDesc.Target = hir::HirDirectCallTarget{TestDef, nullptr, nullptr};
                    CallDesc.ResultType = VoidType;
                    const hir::HirExpr* CallExpr = Builder.buildCall(CallDesc);
                    const hir::HirStmt* CallStmt = Builder.buildExprStmt(CallExpr, {}, {});
                    const hir::HirStmt* RetStmt = Builder.buildReturn(ThenScope, nullptr, {}, {});
                    const std::array<const hir::HirStmt*, 2U> ThenStmts{CallStmt, RetStmt};
                    const hir::HirBlockStmt* ThenBlock = Builder.buildBlock(ThenScope, ThenStmts, {});
                    BodyStmts.push_back(Builder.buildIf(Cond, {}, ThenBlock, nullptr, {}));
                }
                const hir::HirExpr* BadOrdTrap = Builder.buildTrap(hir::HirTrapKind::ContractAssertion, VoidType, {});
                BodyStmts.push_back(Builder.buildExprStmt(BadOrdTrap, {}, {}));
                BodyStmts.push_back(Builder.buildReturn(BodyScope, nullptr, {}, {}));
                const hir::HirBlockStmt* RootBlock = Builder.buildBlock(BodyScope, BodyStmts, {});

                hir::MutableHirFuncBody MutableBody = Builder.sealBeforeFlow(RootBlock);
                const hir::HirFuncBody* FinalBody = Builder.finalizeAfterFlow(std::move(MutableBody));
                Session.registerLoweredBody({DispatchDef}, FinalBody);
                if (auto ModIt = HirModulesById.find(ModId); ModIt != HirModulesById.end() && ModIt->second != nullptr)
                {
                    ModIt->second->addConcreteFunction(FinalBody);
                }
                PendingUnitTestDispatches.emplace_back(DispatchDef, std::move(TestFuncs));
            }
        }

        // Enter read-only Phase 5 SealPackage: no new DefIds, instantiations, or HIR bodies are created past this barrier.
        CurrentPhase = SemaPhase::SealPackage;

        // Lowering from any SCC, initializer, or instance may produce a closure in an earlier module.
        for (const ModuleId ModId : PackageModules)
        {
            auto It = HirModulesById.find(ModId);
            if (It == HirModulesById.end() || !It->second)
            {
                continue;
            }
            for (const auto* Body : Session.closureBodiesInModule(ModId))
            {
                It->second->addConcreteFunction(Body);
            }
        }
        INK_RETURN_IF(!Services->TypeKeys.prepareStableDeclKeys(PackageModules), false);
        // Specializing an imported template can create new declarations in its defining module.
        INK_RETURN_IF(!Services->TypeKeys.prepareStableDeclKeys(Session.loadedDependencyModules()), false);

        // An address taken by a later SCC, a generic instance or a bridge may be
        // the first request for a frozen copy. Value reads alone need no storage.
        std::vector<std::pair<std::vector<std::uint8_t>, hir::HirGlobalVar>> FrozenCopies;
        for (const auto& [Key, Value] : Session.allMaterializedGlobalInits())
        {
            const auto* Header = Session.findLoadedDeclHeader(Key.Def);
            if (!Header || !Header->IsComptime || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField) || !HirModulesById.contains(ModuleId{Key.Def.ModuleIndex}))
            {
                continue;
            }
            const auto* Detail = Session.findVarDetail(Key.Def, Key.Instance);
            INK_RETURN_IF(!Detail || !Detail->Type.valid(), false);
            const auto* Attrs = Session.effectiveDecodedAttrs(Key.Def, Key.Instance);
            FrozenCopies.emplace_back(Services->TypeKeys.encodeDeclPath(Key.Def, Key.Instance), hir::HirGlobalVar{.GlobalDef = Key.Def, .HostInstanceKey = Key.Instance, .DirectFieldOrdinal = Detail->DirectFieldOrdinal, .Type = Detail->Type, .ExplicitAlign = Attrs ? Attrs->ExplicitAlign : 0U, .IsConst = true, .MaterializedInit = Value});
        }
        std::ranges::sort(FrozenCopies, {}, &decltype(FrozenCopies)::value_type::first);
        for (const auto& Copy : FrozenCopies)
        {
            HirModulesById.at(ModuleId{Copy.second.GlobalDef.ModuleIndex})->addGlobalVar(Copy.second);
        }
        // Resolve exactly the pre-visibility set observed by the caller. Looking
        // up the name again here could fingerprint a later expansion instead.
        const auto Digest = [this](std::span<const LookupDeclaration> Declarations) -> std::optional<std::uint64_t>
        {
            std::vector<std::pair<std::vector<std::uint8_t>, std::uint64_t>> Entries;
            Entries.reserve(Declarations.size());
            for (const auto& Declaration : Declarations)
            {
                INK_RETURN_IF(!Declaration.ContentVersion, std::nullopt);
                auto Key = Services->TypeKeys.encodeStableDeclKey(Declaration.Def);
                INK_RETURN_IF(Key.empty(), std::nullopt);
                Entries.emplace_back(std::move(Key), *Declaration.ContentVersion);
            }
            std::ranges::sort(Entries);
            std::vector<std::uint8_t> Bytes;
            core::appendLeb128(Bytes, Entries.size());
            for (const auto& [Key, Version] : Entries)
            {
                core::appendFramed(Bytes, Key);
                core::appendLeb128(Bytes, Version);
            }
            return TypeKeyEncoder::computeFnv1a64(Bytes);
        };
        Session.queryEngine().sealLookupProbes(Digest);
        // 0. Target capability pre-check: Win32 stdcall/fastcall/vectorcall parameter stack bytes overflow (arch-sema-target-failure).
        FfiSymbolConflictChecker::DecoratedFunctions Preflight;
        for (const ModuleId ModId : PackageModules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if ((Header.Kind != SemDeclKind::Function && !(Header.Kind == SemDeclKind::Method && Header.IsStatic)) || Header.IsTemplate || Header.IsComptime)
                {
                    continue;
                }
                const bool IsExplicitFfi = Header.Kind == SemDeclKind::Function && Services->Mangler.isExplicitFfiFunction(Header.Def, nullptr);
                const SemFunctionDetail* Detail = Session.findFunctionDetail(Header.Def, nullptr);
                const auto Cc = Detail != nullptr ? hir::toCallingConvention(Detail->Signature.CanonicalSig.Abi) : target::CallingConvention::Ink;
                const bool NeedsStackCheck = IsExplicitFfi || (Detail != nullptr && (!Session.target().supportsCallingConvention(Cc) || Session.target().needsParamStackBytes(Cc)));
                if (!NeedsStackCheck)
                {
                    continue;
                }
                auto Checked = Services->Mangler.checkFfiFunctionDecoration(Header.Def, nullptr);
                if (!Checked)
                {
                    Output.TargetFailure = TargetCapabilityFailure{Header.Origin.Source, Header.Origin.Span, paramStackBytesFailureReason(Checked.error())};
                    return false;
                }
                if (IsExplicitFfi)
                {
                    Preflight.emplace(Header.Def, Services->Mangler.mangleFfiFunction(*Checked).Name);
                }
            }
        }

        // 2. FFI symbol conflict validation.
        FfiSymbolConflictChecker FfiChecker(Session);
        auto ExplicitSymbols = FfiChecker.validatePackageFfiSymbols(PackageModules, Services->TypeKeys, Preflight);
        INK_RETURN_IF(!ExplicitSymbols || Session.options().Cancel.isCancelled(), false);
        Output.ExplicitSymbols = std::move(*ExplicitSymbols);

        // Partition committed instance actions before constructing ordinary module startup lists.
        std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> DynamicGlobals;
        std::unordered_set<hir::DefId, hir::DefIdHash> InstanceActions;
        for (const auto* Module : HirModPtrs)
        {
            for (const auto& Global : Module->globals())
            {
                if (Global.InitKind == hir::GlobalInitKind::DynamicRuntime && Global.DynamicInitBody)
                {
                    DynamicGlobals.insert({Global.GlobalDef, Global.HostInstanceKey});
                }
            }
        }
        for (const auto* Plan : Session.instanceOutputRegistry().committedPlans())
        {
            if (!Plan || Plan->Invalidated || !Plan->Committed)
            {
                continue;
            }
            const auto* Host = Session.getModule(Plan->HostDefModule);
            INK_RETURN_IF(!Host, false);
            hir::HirInstanceStartupPlan Startup;
            Startup.CanonicalModulePath = Host->canonicalPath();
            Startup.HostPathBytes = Services->TypeKeys.encodeDeclPath(Plan->HostDeclDef, Plan->HostKey);
            for (const auto Def : concreteDeclarations(Session, Plan->Declarations))
            {
                const auto* Header = Session.findLoadedDeclHeader(Def);
                const bool Hook = Header->Kind == SemDeclKind::Function && Header->isInitHook();
                if (!Hook && !DynamicGlobals.contains({Def, Header->Origin.HostInstanceKey}))
                {
                    continue;
                }
                const auto Tag = Hook ? hir::SynthLifecycleTag::None : hir::SynthLifecycleTag::DynamicGlobalInit;
                hir::HirInstanceAction Action;
                Action.TargetDecl = Def;
                Action.ExpandedOrder = static_cast<std::uint32_t>(Startup.Actions.size());
                Action.MangledActionSymbol = Services->Mangler.mangleFunction(Def, Header->Origin.HostInstanceKey, 0U, Tag);
                if (Hook)
                {
                    Action.Priority = Header->DecodedAttrs->InitPriority;
                }
                INK_RETURN_IF(Action.MangledActionSymbol.empty(), false);
                InstanceActions.insert(Def);
                Startup.Actions.push_back(std::move(Action));
            }
            if (!Startup.Actions.empty())
            {
                Output.InstanceStartupPlans.push_back(std::move(Startup));
            }
        }
        std::ranges::sort(Output.InstanceStartupPlans, {}, &hir::HirInstanceStartupPlan::HostPathBytes);

        // 3. Init hooks & dynamic init entries.
        InitHookScheduler Scheduler(Session);
        std::vector<InitHookCandidate> HookCandidates;
        for (const ModuleId ModId : PackageModules)
        {
            if (const auto ModIt = HirModulesById.find(ModId); ModIt != HirModulesById.end() && ModIt->second != nullptr)
            {
                std::vector<DynamicInitCandidate> DynCands;
                std::uint32_t FallbackOrd = 0U;
                for (const hir::HirGlobalVar& G : ModIt->second->globals())
                {
                    if (!InstanceActions.contains(G.GlobalDef) && DynamicGlobals.contains({G.GlobalDef, G.HostInstanceKey}))
                    {
                        std::vector<std::uint32_t> DeclPath;
                        hir::DefId Cursor = G.GlobalDef;
                        while (Cursor.valid())
                        {
                            const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Cursor);
                            if (Hdr == nullptr || Hdr->Kind == SemDeclKind::Module)
                            {
                                break;
                            }
                            DeclPath.push_back(Hdr->ExpandedOrder);
                            if (!Hdr->OwnerDef.valid() || Hdr->OwnerDef == Cursor)
                            {
                                break;
                            }
                            Cursor = Hdr->OwnerDef;
                        }
                        if (DeclPath.empty())
                        {
                            DeclPath.push_back(FallbackOrd);
                        }
                        else
                        {
                            std::reverse(DeclPath.begin(), DeclPath.end());
                        }
                        ++FallbackOrd;
                        DynCands.push_back(DynamicInitCandidate{&G, std::move(DeclPath)});
                    }
                }
                INK_RETURN_IF(!DynCands.empty() && !Session.diagEmitter().checkOrEmitError(Scheduler.buildModuleDynamicInitEntries(*ModIt->second, DynCands)), false);
            }

            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.Kind == SemDeclKind::Function && Header.isInitHook() && !Header.Origin.HostInstanceKey && !InstanceActions.contains(Header.Def))
                {
                    HookCandidates.push_back(InitHookCandidate{Header.Def, ModId, Header.DecodedAttrs->InitPriority, Header.ExpandedOrder, Header.Origin.Source, Header.Origin.Span});
                }
            }
        }

        const auto InitHooksRes = Session.diagEmitter().unwrapOrEmitError(Scheduler.validateAndCollectPackageInitHooks(PackageModules, HookCandidates, Output.InstanceStartupPlans));
        INK_RETURN_IF(!InitHooksRes, false);

        for (const hir::HirInitHookEntry& Hook : *InitHooksRes)
        {
            const ModuleId ModId{Hook.HookFuncDef.ModuleIndex};
            if (const auto It = HirModulesById.find(ModId); It != HirModulesById.end() && It->second != nullptr)
            {
                It->second->addInitHook(Hook);
            }
        }

        // 3.5. Record unit-test dispatch symbols synthesized before Phase 5 sealing (arch-sema-emission).
        for (const auto& [DispatchDef, TestFuncs] : PendingUnitTestDispatches)
        {
            const std::string DispatchSym = Services->Mangler.mangleFunction(DispatchDef, nullptr, 0U, hir::SynthLifecycleTag::None);
            for (std::uint32_t Ord = 0U; Ord < static_cast<std::uint32_t>(TestFuncs.size()); ++Ord)
            {
                Session.recordUnitTest(UnitTestEntry{TestFuncs[Ord], DispatchDef, Ord, DispatchSym});
            }
        }

        // 4. Reachability collection.
        Output.Reachability = std::make_unique<ReachabilityCollector>(Session);
        INK_RETURN_IF(!Output.Reachability->collectPackageReachability(PackageModules, HirModPtrs, *InitHooksRes, Output.InstanceStartupPlans, *AllocRes), false);

        // 5. Build complete RuntimeReflectPlan (TypeDesc + #[reflect] RuntimeTypeMetadataRecord tables) via RuntimeReflectPlanner.
        const auto MapReflectLinkage = [](MachineLinkageKind Kind) -> ReflectMetadataLinkage
        {
            switch (Kind)
            {
            case MachineLinkageKind::ExternalStrong:
                return ReflectMetadataLinkage::ExternalStrong;
            case MachineLinkageKind::LinkOnceOdr:
                return ReflectMetadataLinkage::ExternalWeak;
            case MachineLinkageKind::ExternalDecl:
                return ReflectMetadataLinkage::ExternalDecl;
            default:
                return ReflectMetadataLinkage::LocalInternal;
            }
        };
        const auto EnsureLayoutForPlannedType = [&](hir::TypeId Type)
        {
            if (!Type.valid())
            {
                return;
            }
            const bool IsIface = hir::hasTypeFlag(Session.typeTable().get(Type).Flags, hir::TypeFlags::IsInterface);
            if (!IsIface && Session.typeTable().requiresTargetLayout(Type) && !Session.findComputedLayout(Type))
            {
                const auto* Hdr = Session.typeTable().get(Type).NominalDef.valid() ? Session.findLoadedDeclHeader(Session.typeTable().get(Type).NominalDef) : nullptr;
                static_cast<void>(Services->Layouts.computeLayout(Type, Hdr ? Hdr->Origin.Source : core::SourceId{}, Hdr ? Hdr->Origin.Span : core::SourceRange{}));
            }
        };
        for (const ModuleId ModId : PackageModules)
        {
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.IsTemplate)
                {
                    continue;
                }
                if (Header.Kind == SemDeclKind::Struct || Header.Kind == SemDeclKind::Class || Header.Kind == SemDeclKind::Union || Header.Kind == SemDeclKind::Enum)
                {
                    if (const auto NomType = Session.typeTable().findNominal(Header.Def); NomType && Session.layoutTable().findNominalInfo(*NomType))
                    {
                        EnsureLayoutForPlannedType(*NomType);
                    }
                }
            }
        }
        for (const EmittedSymbolPlan& Plan : Output.Reachability->symbolPlans())
        {
            const auto* Body = Output.Reachability->findBody({Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag});
            const auto* Detail = Body ? nullptr : Session.findFunctionDetail(Plan.Def, Plan.InstanceKey);
            const hir::SemFuncSig* Sig = Body ? &Body->Signature : (Detail ? &Detail->Signature.CanonicalSig : nullptr);
            if (Sig != nullptr)
            {
                EnsureLayoutForPlannedType(Sig->ReturnType);
                EnsureLayoutForPlannedType(Sig->ReceiverType);
                for (const hir::SemFuncParam& Param : Sig->Params)
                {
                    EnsureLayoutForPlannedType(Param.Type);
                }
            }
        }
        std::vector<PlannedTypeEntry> RuntimeEntries;
        RuntimeEntries.reserve(Output.Reachability->reachableRuntimeTypes().size());
        for (const EmittedTypePlan& TypePlan : Output.Reachability->reachableRuntimeTypes())
        {
            EnsureLayoutForPlannedType(TypePlan.Type);
            RuntimeEntries.push_back({TypePlan.Type, MapReflectLinkage(TypePlan.Linkage)});
        }
        std::vector<PlannedTypeEntry> ReflectEntries;
        ReflectEntries.reserve(Output.Reachability->reachableReflectTypes().size());
        for (const EmittedTypePlan& TypePlan : Output.Reachability->reachableReflectTypes())
        {
            EnsureLayoutForPlannedType(TypePlan.Type);
            ReflectEntries.push_back({TypePlan.Type, MapReflectLinkage(TypePlan.Linkage)});
        }
        const auto SortByTypeKey = [&](std::vector<PlannedTypeEntry>& Entries)
        {
            std::sort(Entries.begin(), Entries.end(), [&](const PlannedTypeEntry& A, const PlannedTypeEntry& B)
                      {
                          const auto KA = Services->TypeKeys.encodeAndCacheType(A.Type);
                          const auto KB = Services->TypeKeys.encodeAndCacheType(B.Type);
                          INK_RETURN_IF(KA.Hash64 != KB.Hash64, KA.Hash64 < KB.Hash64);
                          return KA.Bytes < KB.Bytes;
                      });
        };
        SortByTypeKey(RuntimeEntries);
        SortByTypeKey(ReflectEntries);

        RuntimeReflectPlanner ReflectPlanner(Session);
        Output.ReflectPlan = ReflectPlanner.buildPlan(RuntimeEntries, ReflectEntries);
        INK_RETURN_IF(Output.ReflectPlan == nullptr, false);
        Output.HirModules.reserve(HirModPtrs.size());
        for (const ModuleId ModId : PackageModules)
        {
            if (auto It = HirModulesById.find(ModId); It != HirModulesById.end() && It->second != nullptr)
            {
                Output.HirModules.push_back(std::move(It->second));
            }
        }

        // 6. Compact symbol table.
        Output.CompactSymbols = collectCompactSymbols(Session, Services->Mangler, Output.Reachability->symbolPlans(), Output.Reachability.get(), PackageModules);
        return true;
    }

    SemaCompileOutput SemaDriver::sealSyntheticPackage(SemaSession& Session, std::span<const ModuleId> PackageModules, std::vector<std::unique_ptr<hir::HirModule>> HirModules)
    {
        SemaCompileOutput Output;
        std::vector<const hir::HirModule*> HirPtrs;
        HirPtrs.reserve(HirModules.size());
        for (const auto& Mod : HirModules)
        {
            if (Mod != nullptr)
            {
                HirPtrs.push_back(Mod.get());
            }
        }
        Output.Reachability = std::make_unique<ReachabilityCollector>(Session);
        if (!Output.Reachability->collectPackageReachability(PackageModules, HirPtrs, {}, {}, std::nullopt))
        {
            return Output;
        }

        LayoutCalculator Layouts(Session);
        const auto EnsureLayout = [&](hir::TypeId Type)
        {
            if (!Type.valid())
            {
                return;
            }
            const bool IsIface = hir::hasTypeFlag(Session.typeTable().get(Type).Flags, hir::TypeFlags::IsInterface);
            if (!IsIface && Session.typeTable().requiresTargetLayout(Type) && !Session.findComputedLayout(Type))
            {
                static_cast<void>(Layouts.computeLayout(Type, {}, {}));
            }
        };

        for (const hir::HirModule* Mod : HirPtrs)
        {
            for (const hir::HirFuncBody* Body : Mod->functions())
            {
                if (Body == nullptr)
                {
                    continue;
                }
                EnsureLayout(Body->Signature.ReturnType);
                EnsureLayout(Body->Signature.ReceiverType);
                for (const hir::SemFuncParam& Param : Body->Signature.Params)
                {
                    EnsureLayout(Param.Type);
                }
                for (const hir::HirLocalSlot& Slot : Body->LocalSlots)
                {
                    EnsureLayout(Slot.Type);
                }
            }
        }
        for (const EmittedSymbolPlan& Plan : Output.Reachability->symbolPlans())
        {
            if (const SemFunctionDetail* Detail = Session.findFunctionDetail(Plan.Def, Plan.InstanceKey); Detail != nullptr)
            {
                EnsureLayout(Detail->Signature.CanonicalSig.ReturnType);
                EnsureLayout(Detail->Signature.CanonicalSig.ReceiverType);
                for (const hir::SemFuncParam& Param : Detail->Signature.CanonicalSig.Params)
                {
                    EnsureLayout(Param.Type);
                }
            }
        }

        const auto MapReflectLinkage = [](MachineLinkageKind Kind) -> ReflectMetadataLinkage
        {
            switch (Kind)
            {
            case MachineLinkageKind::ExternalStrong:
                return ReflectMetadataLinkage::ExternalStrong;
            case MachineLinkageKind::LinkOnceOdr:
                return ReflectMetadataLinkage::ExternalWeak;
            case MachineLinkageKind::ExternalDecl:
                return ReflectMetadataLinkage::ExternalDecl;
            default:
                return ReflectMetadataLinkage::LocalInternal;
            }
        };
        std::vector<PlannedTypeEntry> RuntimeEntries;
        for (const EmittedTypePlan& TypePlan : Output.Reachability->reachableRuntimeTypes())
        {
            EnsureLayout(TypePlan.Type);
            RuntimeEntries.push_back({TypePlan.Type, MapReflectLinkage(TypePlan.Linkage)});
        }

        RuntimeReflectPlanner ReflectPlanner(Session);
        Output.ReflectPlan = ReflectPlanner.buildPlan(RuntimeEntries, {});
        if (Output.ReflectPlan == nullptr)
        {
            return Output;
        }
        Output.HirModules = std::move(HirModules);
        Output.Owner = &Session;
        Output.Succeeded = true;
        return Output;
    }
} // namespace ink::sema
