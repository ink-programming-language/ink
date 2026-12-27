#include "ink/sema/driver/sema_driver.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/macro_utils.h"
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

        CurrentPhase = SemaPhase::SealPackage;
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
                if (Path == "std.core" || Path.starts_with("std.core."))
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
            const auto CoreRoot = Session.findModuleByPath("std.core");
            if (CoreRoot && std::ranges::contains(Scc.Modules, *CoreRoot) && Session.getSourceModule(*CoreRoot) != nullptr && !Session.wellKnownItems().isBound(WellKnownItemKind::RangeType))
            {
                Ok &= DeclExpander::bindCoreModuleDeclarations(Session, Session.coreModules());
            }
        }
        if (const auto TaskMod = Session.findModuleByPath("std.task"); TaskMod && std::ranges::contains(Scc.Modules, *TaskMod))
        {
            if (const auto* SrcMod = Session.getSourceModule(*TaskMod); SrcMod != nullptr && SrcMod->packageName() == "std.task" && !Session.wellKnownItems().isBound(WellKnownItemKind::TaskType))
            {
                Ok &= DeclExpander::bindTaskModuleDeclarations(Session, *TaskMod);
            }
        }
        if (const auto IterMod = Session.findModuleByPath("std.iter"); IterMod && std::ranges::contains(Scc.Modules, *IterMod))
        {
            if (const auto* SrcMod = Session.getSourceModule(*IterMod); SrcMod != nullptr && SrcMod->packageName() == "std.iter" && !Session.wellKnownItems().isBound(WellKnownItemKind::GeneratorType))
            {
                Ok &= DeclExpander::bindIterModuleDeclarations(Session, *IterMod);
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
            for (const hir::DefId DeclDef : concreteDeclarations(Session, *Container))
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

        // Imports within an SCC can point in either direction. Finish each pass
        // across the entire component before consumers inspect cross-module data.
        bool AllOk = true;
        Services->Types.beginNominalResolution();
        for (const auto* Header : Decls)
        {
            if (Session.options().Cancel.isCancelled())
            {
                Services->Types.finishNominalResolution();
                return false;
            }
            if (Header->Kind == SemDeclKind::TypeAlias)
            {
                const auto* OwnerHdr = Header->OwnerDef.valid() ? Session.findLoadedDeclHeader(Header->OwnerDef) : nullptr;
                if (OwnerHdr == nullptr || OwnerHdr->Kind != SemDeclKind::Extend)
                {
                    const auto Target = Services->Types.resolveTypeAlias(Header->Def, nullptr, Header->Origin.Source, Header->Origin.Span);
                    AllOk &= Target != Session.typeTable().builtinError();
                }
            }
        }
        NominalChecker Nominals(Session, Services->Types);
        AllOk &= Nominals.checkDeclarations(Decls);
        for (const auto* Header : Decls)
        {
            if (const auto Type = Session.typeTable().findNominal(Header->Def); Type && Session.layoutTable().findNominalInfo(*Type))
            {
                AllOk &= Services->Layouts.validateLayout(*Type, Header->Origin.Source, Header->Origin.Span);
            }
        }
        AllOk &= Services->Types.finishNominalResolution();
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
                AllOk &= Services->Types.resolveFuncSignature(Header->Def);
                for (const hir::DefId OrigDef : Session.findLoweredOriginalImplChain(Header->Def))
                {
                    AllOk &= Services->Types.resolveFuncSignature(OrigDef);
                }
            }
            else if (Header->Kind == SemDeclKind::GlobalVar || Header->Kind == SemDeclKind::StaticField)
            {
                AllOk &= Services->Types.resolveGlobalDeclType(Header->Def);
            }
        }
        AllOk &= Nominals.checkHierarchies(Decls);
        AllOk &= Nominals.checkExtensionConflicts(Modules, Decls);
        const DeclAttrSummary EmptySummary;
        const PostSignatureFfiChecker FfiHooks{
            .CheckExternalFunc = [this](hir::DefId Def, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
            {
                return Services->Ffi.checkExternalFuncSignature(Def, Sig, Source, Span);
            },
            .CheckFfiType = [this](hir::TypeId Type, hir::AbiKind Abi, bool, core::SourceId Source, core::SourceRange Span)
            {
                return Services->Ffi.checkExternalGlobalType(Type, Abi, Source, Span);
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
                AllOk &= Services->AttrDecoder.validatePostSignatureContext(Header->Def, nullptr, Summary, FfiHooks);
            }
            if (const auto* Members = Session.findExpandedContainer(Header->Def, nullptr))
            {
                AllOk &= Services->OverloadChecker.checkScopeOverloads(Members->ContainerScope);
            }
            AllOk &= Services->Visibility.checkPublicSignatureConsistency(InstantiatedDeclKey{Header->Def, nullptr});
        }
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
                    if (!IsConcreteFunction(Def) || (Session.findLoadedDeclHeader(Def)->Kind == SemDeclKind::DeinitMethod) != LowerDestructors)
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
                            if (OrigBody != nullptr && !std::ranges::contains(HirMod.functions(), OrigBody))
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
        // Drain MonomorphWorklist of queued generic function/method instantiations!
        while (!Services->FunctionWorklist.empty())
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const MonomorphWorkItem Item = Services->FunctionWorklist.front();
            Services->FunctionWorklist.pop_front();
            const ModuleId OwnerMod{Item.FuncDef.ModuleIndex};
            auto Inst = Services->Instantiator.instantiateFunction(Item.FuncDef, *Item.InstanceKey, OwnerMod, Item.BaseDepth, Item.BaseTrace, Item.UseSource, Item.UseSpan);
            if (!Inst.has_value() || *Inst == nullptr)
            {
                AllOk = false;
                continue;
            }
            const ModuleId TargetModId = HirModulesById.contains(OwnerMod) ? OwnerMod : Scc.Modules.front();
            auto& HirMod = HirModulesById[TargetModId];
            if (HirMod != nullptr && !std::ranges::contains(HirMod->functions(), *Inst))
            {
                HirMod->addConcreteFunction(*Inst);
            }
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
            // Referencing a comptime constant by address, including from a
            // later initializer, requests one frozen copy. Plain value reads
            // remain immediate and do not allocate a global symbol.
            for (const auto Def : Decls)
            {
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (!Header || !Header->IsComptime || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField))
                {
                    continue;
                }
                if (const auto Value = Session.findMaterializedGlobalInit(Def, nullptr))
                {
                    const auto* Detail = Session.findVarDetail(Def);
                    INK_RETURN_IF(!Detail || !Detail->Type.valid(), false);
                    const auto* Attrs = Session.findDecodedHeaderAttrs(Def);
                    HirMod.addGlobalVar({.GlobalDef = Def, .DirectFieldOrdinal = Detail->DirectFieldOrdinal, .Type = Detail->Type, .ExplicitAlign = Attrs ? Attrs->ExplicitAlign : 0U, .IsConst = true, .MaterializedInit = *Value});
                }
            }
            for (const hir::HirFuncBody* ClosureBody : Session.closureBodiesInModule(ModuleId{HirMod.moduleId()}))
            {
                if (!std::ranges::contains(HirMod.functions(), ClosureBody))
                {
                    HirMod.addConcreteFunction(ClosureBody);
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
            const auto EnqueueContainerValidations = [&](this auto&& Self, hir::DefId ContainerDef) -> void
            {
                const ExpandedContainer* Cont = Session.findExpandedContainer(ContainerDef, nullptr);
                if (Cont == nullptr)
                {
                    return;
                }
                for (const StaticValidationItem* ValItem : Cont->ValidationItems)
                {
                    ConcreteValidations.push_back(StaticValidationWorkItem{ValItem, nullptr});
                }
                for (const hir::DefId MemberDef : Cont->OrderedDecls)
                {
                    const auto* Header = Session.findLoadedDeclHeader(MemberDef);
                    if (Header != nullptr && !Header->IsTemplate)
                    {
                        Self(MemberDef);
                    }
                }
            };
            EnqueueContainerValidations(SrcMod->moduleDef());
        }
        for (auto It = ConcreteValidations.rbegin(); It != ConcreteValidations.rend(); ++It)
        {
            Services->ValidationWorklist.push_front(*It);
        }

        // Drain any transitive generic function, generic static field, instance auxiliary outputs, and Phase 4 static validation items until quiescent!
        while (!Services->FunctionWorklist.empty() || !Services->StaticFieldWorklist.empty() || !Services->InstanceOutputWorklist.empty() || !Services->ValidationWorklist.empty())
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            while (!Services->FunctionWorklist.empty())
            {
                const MonomorphWorkItem Item = Services->FunctionWorklist.front();
                Services->FunctionWorklist.pop_front();
                const ModuleId OwnerMod{Item.FuncDef.ModuleIndex};
                auto Inst = Services->Instantiator.instantiateFunction(Item.FuncDef, *Item.InstanceKey, OwnerMod, Item.BaseDepth, Item.BaseTrace, Item.UseSource, Item.UseSpan);
                if (!Inst.has_value() || *Inst == nullptr)
                {
                    AllOk = false;
                    continue;
                }
                const ModuleId TargetModId = HirModulesById.contains(OwnerMod) ? OwnerMod : Scc.Modules.front();
                auto& HirMod = HirModulesById[TargetModId];
                if (HirMod != nullptr && !std::ranges::contains(HirMod->functions(), *Inst))
                {
                    HirMod->addConcreteFunction(*Inst);
                }
            }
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
                const ModuleId TargetModId = HirModulesById.contains(OwnerMod) ? OwnerMod : Scc.Modules.front();
                if (auto& HirMod = HirModulesById[TargetModId]; HirMod != nullptr)
                {
                    HirMod->addGlobalVar(GlobalVar);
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
                const ModuleId TargetModId = HirModulesById.contains(Plan->HostDefModule) ? Plan->HostDefModule : Scc.Modules.front();
                auto& HirMod = HirModulesById[TargetModId];
                for (const hir::DefId AuxDef : Plan->Outputs)
                {
                    const SemDeclHeader* AuxHdr = Session.findLoadedDeclHeader(AuxDef);
                    if (AuxHdr == nullptr)
                    {
                        continue;
                    }
                    if (AuxHdr->Kind == SemDeclKind::Function && !AuxHdr->IsTemplate)
                    {
                        PlanOk &= Services->Types.resolveFuncSignature(AuxDef);
                        if (const auto* FnDet = Session.findFunctionDetail(AuxDef); FnDet != nullptr && FnDet->HasBody)
                        {
                            const hir::HirFuncBody* AuxBody = Services->Checker.checkAndLowerFunctionBody(AuxDef, nullptr);
                            PlanOk &= AuxBody != nullptr;
                            if (AuxBody != nullptr && HirMod != nullptr && !std::ranges::contains(HirMod->functions(), AuxBody))
                            {
                                HirMod->addConcreteFunction(AuxBody);
                            }
                        }
                    }
                    else if (AuxHdr->Kind == SemDeclKind::GlobalVar)
                    {
                        PlanOk &= Services->Types.resolveGlobalDeclType(AuxDef);
                        if (AuxHdr->IsComptime)
                        {
                            PlanOk &= Services->Checker.evalComptimeConstDecl(AuxDef);
                        }
                        else
                        {
                            hir::HirGlobalVar GlobalVar;
                            const hir::HirFuncBody* DynInit = nullptr;
                            if (Services->Checker.checkGlobalVarInit(AuxDef, GlobalVar, DynInit))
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
                const Phase4ValidationKey Key{ValWork.Item, ValWork.InstanceKey};
                if (ValWork.Item != nullptr && Services->ExecutedValidations.insert(Key).second)
                {
                    if (ValWork.Item->DecoratorAst != nullptr)
                    {
                        AllOk &= Services->Decorators.runStaticValidationDecorator(*ValWork.Item, ValWork.InstanceKey);
                    }
                    else
                    {
                        AllOk &= Services->Checker.executeComptimeBlockDecl(*ValWork.Item, ValWork.InstanceKey);
                    }
                }
            }
        }
        return AllOk;
    }

    bool SemaDriver::runPhase5SealPackage(std::span<const ModuleId> PackageModules, HirModuleMap& HirModulesById, SemaCompileOutput& Output)
    {
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        INK_RETURN_IF(!Services->TypeKeys.prepareStableDeclKeys(PackageModules), false);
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
        // 1. Global allocator validation.
        GlobalAllocatorValidator AllocValidator(Session);
        const auto AllocRes = Session.diagEmitter().unwrapOrEmitError(AllocValidator.validatePackageAllocator(PackageModules, HirModPtrs));
        INK_RETURN_IF(!AllocRes || Session.firstModuleLoadFailure() != nullptr || Session.options().Cancel.isCancelled(), false);

        // 2. FFI symbol conflict validation.
        FfiSymbolConflictChecker FfiChecker(Session);
        auto ExplicitSymbols = FfiChecker.validatePackageFfiSymbols(PackageModules, Services->TypeKeys, Preflight);
        INK_RETURN_IF(!ExplicitSymbols || Session.options().Cancel.isCancelled(), false);
        Output.ExplicitSymbols = std::move(*ExplicitSymbols);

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
                    if (G.InitKind == hir::GlobalInitKind::DynamicRuntime && G.DynamicInitBody != nullptr)
                    {
                        std::vector<std::uint32_t> DeclPath;
                        hir::DefId Cursor = G.GlobalDef;
                        for (std::size_t Depth = 0U; Cursor.valid() && Depth < 64U; ++Depth)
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
                if (Header.Kind == SemDeclKind::Function && Header.isInitHook() && Header.Origin.HostInstanceKey == nullptr)
                {
                    HookCandidates.push_back(InitHookCandidate{Header.Def, ModId, Header.DecodedAttrs->InitPriority, Header.ExpandedOrder, Header.Origin.Source, Header.Origin.Span});
                }
            }
        }

        // Build HirInstanceStartupPlans from committed InstanceOutputRegistry plans (only formally committed plans, never speculative ones).
        for (const InstanceOutputPlan* Plan : Session.instanceOutputRegistry().committedPlans())
        {
            if (Plan == nullptr || Plan->Invalidated || !Plan->Committed)
            {
                continue;
            }
            const ModuleInterface* HostMod = Session.getModule(Plan->HostDefModule);
            hir::HirInstanceStartupPlan StartupPlan;
            StartupPlan.CanonicalModulePath = HostMod ? std::string(HostMod->canonicalPath()) : std::string{};
            StartupPlan.HostPathBytes = Services->TypeKeys.encodeDeclPath(Plan->HostDeclDef, Plan->HostKey);
            for (const hir::DefId AuxDef : Plan->Outputs)
            {
                const SemDeclHeader* AuxHdr = Session.findLoadedDeclHeader(AuxDef);
                if (AuxHdr == nullptr)
                {
                    continue;
                }
                if (AuxHdr->Kind == SemDeclKind::Function && AuxHdr->isInitHook())
                {
                    hir::HirInstanceAction Action;
                    Action.TargetDecl = AuxDef;
                    Action.ExpandedOrder = AuxHdr->ExpandedOrder;
                    Action.MangledActionSymbol = Services->Mangler.mangleFunction(AuxDef, nullptr);
                    Action.Priority = AuxHdr->DecodedAttrs->InitPriority;
                    StartupPlan.Actions.push_back(std::move(Action));
                }
                else if (AuxHdr->Kind == SemDeclKind::GlobalVar && !AuxHdr->IsComptime)
                {
                    const auto ModIt = HirModulesById.find(Plan->HostDefModule);
                    if (ModIt != HirModulesById.end() && ModIt->second != nullptr)
                    {
                        for (const hir::HirGlobalVar& G : ModIt->second->globals())
                        {
                            if (G.GlobalDef == AuxDef && G.InitKind == hir::GlobalInitKind::DynamicRuntime && G.DynamicInitBody != nullptr)
                            {
                                hir::HirInstanceAction Action;
                                Action.TargetDecl = AuxDef;
                                Action.ExpandedOrder = AuxHdr->ExpandedOrder;
                                Action.MangledActionSymbol = Services->Mangler.mangleFunction(AuxDef, nullptr);
                                Action.Priority = std::nullopt;
                                StartupPlan.Actions.push_back(std::move(Action));
                                break;
                            }
                        }
                    }
                }
            }
            if (!StartupPlan.Actions.empty())
            {
                Output.InstanceStartupPlans.push_back(std::move(StartupPlan));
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
            const bool IsIface = hir::hasTypeFlag(Session.typeTable().get(Type).Flags, hir::TypeFlags::IsInterface);
            if (!IsIface && Session.typeTable().requiresTargetLayout(Type) && !Session.findComputedLayout(Type))
            {
                const auto* Hdr = Session.typeTable().get(Type).NominalDef.valid() ? Session.findLoadedDeclHeader(Session.typeTable().get(Type).NominalDef) : nullptr;
                static_cast<void>(Services->Layouts.computeLayout(Type, Hdr ? Hdr->Origin.Source : core::SourceId{}, Hdr ? Hdr->Origin.Span : core::SourceRange{}));
            }
        };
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
        Output.CompactSymbols = collectCompactSymbols(Session, Services->Mangler, Output.Reachability->symbolPlans());
        return true;
    }
} // namespace ink::sema
