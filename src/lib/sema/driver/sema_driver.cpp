#include "ink/sema/driver/sema_driver.h"

#include "ink/core/support/graph_scc.h"
#include "ink/hir/layout.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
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

    bool SemaDriver::checkCancelled(SemaCompileOutput& Output) const noexcept
    {
        if (Session.options().Cancel.isCancelled())
        {
            Output.Cancelled = true;
            Output.Succeeded = false;
            return true;
        }
        return false;
    }

    bool SemaDriver::checkLoadFailure(SemaCompileOutput& Output) const noexcept
    {
        if (const ModuleLoadError* Err = Session.firstModuleLoadFailure())
        {
            Output.LoadFailure = *Err;
            Output.Succeeded = false;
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

        if (checkCancelled(Output) || checkLoadFailure(Output))
        {
            return Output;
        }

        // Phase 0: Initialize session, verify bootstrap, compute SCCs.
        CurrentPhase = SemaPhase::SessionInit;
        std::vector<ModuleScc> Sccs;
        if (!runPhase0InitializeSession(PackageModules, Sccs))
        {
            static_cast<void>(checkCancelled(Output) || checkLoadFailure(Output));
            Output.Succeeded = false;
            return Output;
        }

        // Phases 1-4 per SCC.
        bool HadSemanticErrors = false;
        for (const ModuleScc& Scc : Sccs)
        {
            if (checkCancelled(Output) || checkLoadFailure(Output))
            {
                return Output;
            }

            CurrentPhase = SemaPhase::ExpandDecls;
            if (!runPhase1ExpandDecls(Scc))
            {
                HadSemanticErrors = true;
            }
            if (checkCancelled(Output) || checkLoadFailure(Output))
            {
                return Output;
            }

            CurrentPhase = SemaPhase::CheckSignaturesAndLayouts;
            if (!runPhase2CheckSignatures(Scc))
            {
                HadSemanticErrors = true;
            }
            if (checkCancelled(Output) || checkLoadFailure(Output))
            {
                return Output;
            }

            CurrentPhase = SemaPhase::LowerBodiesAndFlow;
            if (!runPhase3LowerBodies(Scc, HirModulesById))
            {
                HadSemanticErrors = true;
            }
            if (checkCancelled(Output) || checkLoadFailure(Output))
            {
                return Output;
            }

            CurrentPhase = SemaPhase::EvalGlobalsAndStaticValidate;
            if (!runPhase4EvalAndValidate(Scc, HirModulesById))
            {
                HadSemanticErrors = true;
            }
            if (checkCancelled(Output) || checkLoadFailure(Output))
            {
                return Output;
            }
        }

        if (HadSemanticErrors || Session.diagEmitter().hardErrorCount() > 0U || Session.diagEmitter().deniedWarningCount() > 0U)
        {
            Output.Succeeded = false;
            return Output;
        }

        // Phase 5: Package sealing (only when Phases 0-4 succeeded with zero errors!).
        CurrentPhase = SemaPhase::SealPackage;
        if (!runPhase5SealPackage(PackageModules, HirModulesById, Output))
        {
            static_cast<void>(checkCancelled(Output) || checkLoadFailure(Output));
            Output.Succeeded = false;
            return Output;
        }

        if (checkCancelled(Output) || checkLoadFailure(Output))
        {
            return Output;
        }

        CurrentPhase = SemaPhase::Completed;
        Output.Succeeded = Session.diagEmitter().hardErrorCount() == 0U && Session.diagEmitter().deniedWarningCount() == 0U && !Output.TargetFailure.has_value();
        return Output;
    }

    bool SemaDriver::runPhase0InitializeSession(std::span<const ModuleId> PackageModules, std::vector<ModuleScc>& OutSccs)
    {
        // Initialize Prelude -> ModuleRoot scopes for all package source modules first so std.builtin
        // gets the exact same root scope structure as every other module.
        for (const ModuleId ModId : PackageModules)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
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
        }

        // Verify cross-package DAG has no cycles & collect intra-package edges.
        bool ImportsValid = true;
        for (const ModuleId ModId : PackageModules)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            ImportsValid = Services->Expander.collectModuleImports(ModId) && ImportsValid;
        }
        if (!ImportsValid)
        {
            return false;
        }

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
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaCrossPackageCycle>({}, {}, {}, CyclePath));
            return false;
        }

        OutSccs = buildTopologicalSccs(Session.moduleGraph(), PackageModules);
        return true;
    }

    bool SemaDriver::runPhase1ExpandDecls(const ModuleScc& Scc)
    {
        return Services->Expander.expandModuleScc(Scc.Modules);
    }

    bool SemaDriver::runPhase2CheckSignatures(const ModuleScc& Scc)
    {
        std::vector<ModuleId> Modules;
        std::vector<const SemDeclHeader*> Decls;
        for (const ModuleId ModId : Scc.Modules)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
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
            for (const hir::DefId DeclDef : Container->OrderedDecls)
            {
                const auto* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header && !Header->IsTemplate)
                {
                    Decls.push_back(Header);
                }
            }
        }

        // Imports within an SCC can point in either direction. Finish each pass
        // across the entire component before consumers inspect cross-module data.
        bool AllOk = true;
        for (const auto* Header : Decls)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            if (Header->Kind == SemDeclKind::TypeAlias)
            {
                const auto Target = Services->Types.resolveTypeAlias(Header->Def, nullptr, Header->Origin.Source, Header->Origin.Span);
                AllOk &= Target != Session.typeTable().builtinError();
            }
        }
        for (const auto* Header : Decls)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            if (Header->Kind == SemDeclKind::Function)
            {
                AllOk &= Services->Types.resolveFuncSignature(Header->Def);
            }
            else if (Header->Kind == SemDeclKind::GlobalVar)
            {
                AllOk &= Services->Types.resolveGlobalDeclType(Header->Def);
            }
        }
        const DeclAttrSummary EmptySummary;
        const PostSignatureFfiChecker FfiHooks{
            .CheckExternalFunc = [this](hir::DefId Def, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
            {
                return Services->Ffi.checkExternalFuncSignature(Def, Sig, Source, Span);
            },
            .CheckFfiType = [this](hir::TypeId Type, hir::AbiKind Abi, bool IsReturn, core::SourceId Source, core::SourceRange Span)
            {
                return Services->Ffi.checkFfiSafety(Type, Abi, IsReturn, Source, Span);
            },
        };
        for (const auto* Header : Decls)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            const auto& Summary = Header->DecodedAttrs ? *Header->DecodedAttrs : EmptySummary;
            AllOk &= Services->AttrDecoder.validatePostSignatureContext(Header->Def, nullptr, Summary, FfiHooks);
            AllOk &= Services->Visibility.checkPublicSignatureConsistency(InstantiatedDeclKey{Header->Def, nullptr});
        }
        for (const ModuleId ModId : Modules)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            AllOk &= Services->OverloadChecker.checkModuleOverloads(ModId);
        }
        return AllOk;
    }

    bool SemaDriver::runPhase3LowerBodies(const ModuleScc& Scc, HirModuleMap& HirModulesById)
    {
        bool AllOk = true;
        for (const ModuleId ModId : Scc.Modules)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            const SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
            if (SrcMod == nullptr)
            {
                continue;
            }
            auto& HirMod = HirModulesById[ModId];
            if (HirMod == nullptr)
            {
                HirMod = std::make_unique<hir::HirModule>(ModId.Index, std::string(SrcMod->canonicalPath()));
            }

            const ExpandedContainer* Container = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr);
            if (Container == nullptr)
            {
                continue;
            }

            // 1. Validate default argument expressions at their declaration sites before lowering bodies.
            for (const hir::DefId DeclDef : Container->OrderedDecls)
            {
                if (Session.options().Cancel.isCancelled())
                {
                    return false;
                }
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header == nullptr || Header->Kind != SemDeclKind::Function || Header->IsTemplate)
                {
                    continue;
                }
                if (!Services->Checker.checkDefaultArguments(DeclDef))
                {
                    AllOk = false;
                }
            }

            // 2. Check and lower concrete function bodies.
            for (const hir::DefId DeclDef : Container->OrderedDecls)
            {
                if (Session.options().Cancel.isCancelled())
                {
                    return false;
                }
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header == nullptr || Header->Kind != SemDeclKind::Function || Header->IsTemplate)
                {
                    continue;
                }
                const SemFunctionDetail* Fn = Session.findFunctionDetail(DeclDef);
                if (Fn == nullptr || !Fn->HasBody)
                {
                    continue;
                }
                const hir::HirFuncBody* Body = Services->Checker.checkAndLowerFunctionBody(DeclDef, nullptr);
                if (Body != nullptr)
                {
                    HirMod->addConcreteFunction(Body);
                }
                else
                {
                    AllOk = false;
                }
            }
        }
        return AllOk;
    }

    bool SemaDriver::runPhase4EvalAndValidate(const ModuleScc& Scc, HirModuleMap& HirModulesById)
    {
        bool AllOk = true;
        for (const ModuleId ModId : Scc.Modules)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            const SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
            if (SrcMod == nullptr)
            {
                continue;
            }
            auto& HirMod = HirModulesById[ModId];
            if (HirMod == nullptr)
            {
                HirMod = std::make_unique<hir::HirModule>(ModId.Index, std::string(SrcMod->canonicalPath()));
            }

            const ExpandedContainer* Container = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr);
            if (Container == nullptr)
            {
                continue;
            }

            // 1. Evaluate all top-level comptime const declarations.
            for (const hir::DefId DeclDef : Container->OrderedDecls)
            {
                if (Session.options().Cancel.isCancelled())
                {
                    return false;
                }
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header != nullptr && Header->Kind == SemDeclKind::GlobalVar && Header->IsComptime)
                {
                    if (!Services->Checker.evalComptimeConstDecl(DeclDef))
                    {
                        AllOk = false;
                    }
                }
            }

            // 2. Check all runtime top-level global variables.
            for (const hir::DefId DeclDef : Container->OrderedDecls)
            {
                if (Session.options().Cancel.isCancelled())
                {
                    return false;
                }
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header == nullptr || Header->Kind != SemDeclKind::GlobalVar || Header->IsComptime)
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
                HirMod->addGlobalVar(GlobalVar);
                if (DynInit != nullptr)
                {
                    HirMod->addConcreteFunction(DynInit);
                }
            }
        }
        return AllOk;
    }

    bool SemaDriver::runPhase5SealPackage(std::span<const ModuleId> PackageModules, HirModuleMap& HirModulesById, SemaCompileOutput& Output)
    {
        if (Session.options().Cancel.isCancelled())
        {
            return false;
        }
        if (!Services->TypeKeys.prepareStableDeclKeys(PackageModules))
        {
            Output.Succeeded = false;
            return false;
        }
        // 0. Target capability pre-check: Win32 stdcall/fastcall/vectorcall parameter stack bytes overflow (arch-sema-target-failure).
        FfiSymbolConflictChecker::DecoratedFunctions Preflight;
        for (const ModuleId ModId : PackageModules)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.Kind != SemDeclKind::Function)
                {
                    continue;
                }
                const bool IsExplicitFfi = Services->Mangler.isExplicitFfiFunction(Header.Def, nullptr);
                const SemFunctionDetail* Detail = Session.findFunctionDetail(Header.Def, nullptr);
                const bool NeedsStackCheck = IsExplicitFfi || (Detail != nullptr && Session.target().needsParamStackBytes(hir::toCallingConvention(Detail->Signature.CanonicalSig.Abi)));
                if (!NeedsStackCheck)
                {
                    continue;
                }
                auto Checked = Services->Mangler.checkFfiFunctionDecoration(Header.Def, nullptr);
                if (!Checked)
                {
                    Output.TargetFailure = TargetCapabilityFailure{Header.Origin.Source, Header.Origin.Span, paramStackBytesFailureReason(Checked.error())};
                    Output.Succeeded = false;
                    return false;
                }
                if (IsExplicitFfi)
                {
                    Preflight.emplace(Header.Def, Services->Mangler.mangleFfiFunction(*Checked).Name);
                }
            }
        }

        if (Session.options().Cancel.isCancelled())
        {
            return false;
        }
        // 1. Global allocator validation.
        GlobalAllocatorValidator AllocValidator(Session);
        const auto AllocRes = Session.diagEmitter().unwrapOrEmitError(AllocValidator.validatePackageAllocator(PackageModules));
        if (!AllocRes || Session.firstModuleLoadFailure() != nullptr || Session.options().Cancel.isCancelled())
        {
            return false;
        }

        // 2. FFI symbol conflict validation.
        FfiSymbolConflictChecker FfiChecker(Session);
        if (!FfiChecker.validatePackageFfiSymbols(PackageModules, Services->TypeKeys, Preflight) || Session.options().Cancel.isCancelled())
        {
            return false;
        }

        // 3. Init hooks & dynamic init entries.
        InitHookScheduler Scheduler(Session);
        std::vector<InitHookCandidate> HookCandidates;
        for (const ModuleId ModId : PackageModules)
        {
            auto ModIt = HirModulesById.find(ModId);
            if (ModIt != HirModulesById.end() && ModIt->second != nullptr)
            {
                std::vector<DynamicInitCandidate> DynCands;
                std::uint32_t Ord = 0U;
                for (const hir::HirGlobalVar& G : ModIt->second->globals())
                {
                    if (G.InitKind == hir::GlobalInitKind::DynamicRuntime && G.DynamicInitBody != nullptr)
                    {
                        DynCands.push_back(DynamicInitCandidate{&G, {Ord++}});
                    }
                }
                if (!DynCands.empty() && !Session.diagEmitter().checkOrEmitError(Scheduler.buildModuleDynamicInitEntries(*ModIt->second, DynCands)))
                {
                    return false;
                }
            }

            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.Kind == SemDeclKind::Function && Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsInitHook)
                {
                    HookCandidates.push_back(InitHookCandidate{Header.Def, ModId, Header.DecodedAttrs->InitPriority, Header.ExpandedOrder, Header.Origin.Source, Header.Origin.Span});
                }
            }
        }

        const auto InitHooksRes = Session.diagEmitter().unwrapOrEmitError(Scheduler.validateAndCollectPackageInitHooks(PackageModules, HookCandidates, Output.InstanceStartupPlans));
        if (!InitHooksRes)
        {
            return false;
        }

        std::vector<const hir::HirModule*> HirModPtrs;
        for (const ModuleId ModId : PackageModules)
        {
            if (auto It = HirModulesById.find(ModId); It != HirModulesById.end() && It->second != nullptr)
            {
                for (const hir::HirInitHookEntry& Hook : *InitHooksRes)
                {
                    if (Hook.HookFuncDef.ModuleIndex == ModId.Index)
                    {
                        It->second->addInitHook(Hook);
                    }
                }
                HirModPtrs.push_back(It->second.get());
            }
        }

        // 4. Reachability collection.
        Output.Reachability = std::make_unique<ReachabilityCollector>(Session);
        if (!Output.Reachability->collectPackageReachability(PackageModules, HirModPtrs, *InitHooksRes, Output.InstanceStartupPlans, *AllocRes))
        {
            return false;
        }

        // 5. Empty RuntimeReflectPlan for Phase 1 & move HirModules into Output.
        Output.ReflectPlan = std::make_unique<RuntimeReflectPlan>();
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
