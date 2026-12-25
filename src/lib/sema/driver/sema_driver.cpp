#include "../resolve/builtin_names.h"
#include "ink/core/support/hash.h"
#include "ink/sema/driver/sema_driver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "phase_services.h"
#include "ink/hir/layout.h"
#include "ink/sema/check/type_checker.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace ink::sema
{
    std::size_t Phase4HookKey::hash() const noexcept
    {
        std::size_t Seed = std::hash<const void*>{}(Item);
        Seed = core::hashCombine(Seed, std::hash<const void*>{}(InstanceKey));
        return Seed;
    }

    std::size_t MonomorphWorklist::TaskDedupKey::hash() const noexcept
    {
        std::size_t Seed = static_cast<std::size_t>(Kind);
        Seed = core::hashCombine(Seed, std::hash<const void*>{}(InstanceKey));
        Seed = core::hashCombine(Seed, hir::DefIdHash{}(MemberDef));
        Seed = core::hashCombine(Seed, std::hash<const void*>{}(ValidationItem));
        Seed = core::hashCombine(Seed, OutputGeneration);
        return Seed;
    }

    bool MonomorphWorklist::enqueue(PendingMonomorphTask Task)
    {
        const TaskDedupKey Key{Task.Kind, Task.Key, Task.SpecificMemberDef, Task.ValidationItem, Task.OutputGeneration};
        if (!Enqueued.insert(Key).second)
        {
            return false;
        }
        Queue.push_back(std::move(Task));
        return true;
    }

    bool MonomorphWorklist::empty() const noexcept
    {
        return Queue.empty();
    }

    std::vector<PendingMonomorphTask> MonomorphWorklist::takeBatch(MonomorphTaskKind Kind)
    {
        std::vector<PendingMonomorphTask> Batch;
        std::deque<PendingMonomorphTask> Remaining;
        while (!Queue.empty())
        {
            PendingMonomorphTask Item = std::move(Queue.front());
            Queue.pop_front();
            if (Item.Kind == Kind)
            {
                Batch.push_back(std::move(Item));
            }
            else
            {
                Remaining.push_back(std::move(Item));
            }
        }
        Queue = std::move(Remaining);
        return Batch;
    }

    PendingMonomorphTask MonomorphWorklist::popNext()
    {
        PendingMonomorphTask Front = std::move(Queue.front());
        Queue.pop_front();
        return Front;
    }

    std::size_t MonomorphWorklist::pendingCount() const noexcept
    {
        return Queue.size();
    }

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
            std::unordered_map<std::uint32_t, std::size_t> IndexByMod;
            for (std::size_t I = 0; I < N; ++I)
            {
                IndexByMod[PackageModules[I].Index] = I;
            }

            // Tarjan SCC on intra-package edges (Dep -> User so dependencies come first).
            std::vector<std::vector<std::size_t>> Adj(N);
            for (std::size_t I = 0; I < N; ++I)
            {
                for (const ModuleDepEdge& Edge : Graph.dependenciesOf(PackageModules[I]))
                {
                    if (const auto It = IndexByMod.find(Edge.Target.Index); It != IndexByMod.end() && It->second != I)
                    {
                        Adj[It->second].push_back(I);
                    }
                }
            }

            std::vector<int> Disc(N, -1);
            std::vector<int> Low(N, 0);
            std::vector<bool> OnStack(N, false);
            std::vector<std::size_t> Stack;
            std::vector<std::size_t> CompOf(N, 0U);
            std::vector<std::vector<std::size_t>> Comps;
            int Timer = 0;

            auto Dfs = [&](auto&& Self, std::size_t U) -> void
            {
                Disc[U] = Low[U] = Timer++;
                Stack.push_back(U);
                OnStack[U] = true;
                for (const std::size_t V : Adj[U])
                {
                    if (Disc[V] == -1)
                    {
                        Self(Self, V);
                        Low[U] = std::min(Low[U], Low[V]);
                    }
                    else if (OnStack[V])
                    {
                        Low[U] = std::min(Low[U], Disc[V]);
                    }
                }
                if (Low[U] == Disc[U])
                {
                    const std::size_t Cid = Comps.size();
                    Comps.emplace_back();
                    while (true)
                    {
                        const std::size_t W = Stack.back();
                        Stack.pop_back();
                        OnStack[W] = false;
                        CompOf[W] = Cid;
                        Comps.back().push_back(W);
                        if (W == U)
                        {
                            break;
                        }
                    }
                    std::sort(Comps.back().begin(), Comps.back().end());
                }
            };

            for (std::size_t I = 0; I < N; ++I)
            {
                if (Disc[I] == -1)
                {
                    Dfs(Dfs, I);
                }
            }

            // Kahn topological sort over condensation DAG.
            const std::size_t C = Comps.size();
            std::vector<std::vector<std::size_t>> CompAdj(C);
            std::vector<std::size_t> InDeg(C, 0U);
            for (std::size_t U = 0; U < N; ++U)
            {
                for (const std::size_t V : Adj[U])
                {
                    if (CompOf[U] != CompOf[V])
                    {
                        CompAdj[CompOf[U]].push_back(CompOf[V]);
                    }
                }
            }
            for (std::size_t I = 0; I < C; ++I)
            {
                std::sort(CompAdj[I].begin(), CompAdj[I].end());
                CompAdj[I].erase(std::unique(CompAdj[I].begin(), CompAdj[I].end()), CompAdj[I].end());
                for (const std::size_t V : CompAdj[I])
                {
                    ++InDeg[V];
                }
            }

            auto CmpComp = [&](std::size_t A, std::size_t B)
            {
                return Comps[A].front() > Comps[B].front();
            };
            std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(CmpComp)> Heap(CmpComp);
            for (std::size_t I = 0; I < C; ++I)
            {
                if (InDeg[I] == 0U)
                {
                    Heap.push(I);
                }
            }

            std::vector<ModuleScc> Ordered;
            std::uint32_t SccIdx = 0U;
            while (!Heap.empty())
            {
                const std::size_t Cid = Heap.top();
                Heap.pop();
                ModuleScc Scc;
                Scc.SccIndex = SccIdx++;
                for (const std::size_t M : Comps[Cid])
                {
                    Scc.Modules.push_back(PackageModules[M]);
                }
                Ordered.push_back(std::move(Scc));
                for (const std::size_t V : CompAdj[Cid])
                {
                    if (--InDeg[V] == 0U)
                    {
                        Heap.push(V);
                    }
                }
            }
            return Ordered;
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

    const hir::HirFuncBody* SemaDriver::demandLowerConcreteFunction(const BodyLookupKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        if (Key.SynthTag == hir::SynthLifecycleTag::None && Key.WrapLayerDepth == 0U)
        {
            return Services->Checker.checkAndLowerFunctionBody(Key.OwnerDef, Key.InstanceKey, TriggerSource, TriggerSpan);
        }
        // Synthesized bodies are registered by their producer. Never lower an ordinary body under a different key.
        auto Query = QueryKey::makeDecl(QueryKind::LowerFuncBody, Key.OwnerDef, Key.InstanceKey);
        Query.Body = Key;
        QueryGuard Guard(Session.queryEngine(), Query, TriggerSource, TriggerSpan);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            return Session.findLoweredBody(Key);
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return nullptr;
        }
        const auto* Body = Session.findLoweredBody(Key);
        return Guard.finish(Body ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed ? Body : nullptr;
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
            HirModulesById.clear();
            SemaCompileOutput Empty;
            Empty.Cancelled = true;
            return Empty;
        }
        return Output;
    }

    SemaCompileOutput SemaDriver::compilePackageImpl(std::span<const ModuleId> PackageModules)
    {
        SemaCompileOutput Output;
        HirModulesById.clear();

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
            if (!runPhase3LowerBodies(Scc))
            {
                HadSemanticErrors = true;
            }
            if (checkCancelled(Output) || checkLoadFailure(Output))
            {
                return Output;
            }

            CurrentPhase = SemaPhase::EvalGlobalsAndStaticValidate;
            if (!runPhase4EvalAndValidate(Scc))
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
        if (!runPhase5SealPackage(PackageModules, Output))
        {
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
        if (const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath); BuiltinMod && Session.getSourceModule(*BuiltinMod))
        {
            Session.registerBuiltinAttributes(*BuiltinMod);
        }

        // Verify cross-package DAG has no cycles & collect intra-package edges.
        bool ImportsValid = true;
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
            ImportsValid = Services->Expander.collectModuleImports(ModId) && ImportsValid;
        }
        if (!ImportsValid)
        {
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
            const ExpandedContainer* Container = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr);
            if (Container == nullptr)
            {
                continue;
            }

            // 1. Resolve type aliases first (so signatures can see them).
            for (const hir::DefId DeclDef : Container->OrderedDecls)
            {
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header != nullptr && Header->Kind == SemDeclKind::TypeAlias && !Header->IsTemplate)
                {
                    const hir::TypeId Target = Services->Types.resolveTypeAlias(DeclDef, nullptr, Header->Origin.Source, Header->Origin.Span);
                    if (Target == Session.typeTable().builtinError())
                    {
                        AllOk = false;
                    }
                }
            }

            // 2. Resolve function signatures and global variable declared types.
            for (const hir::DefId DeclDef : Container->OrderedDecls)
            {
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header == nullptr || Header->IsTemplate)
                {
                    continue;
                }

                if (Header->Kind == SemDeclKind::Function && Header->AstDecl != nullptr && Header->AstDecl->getKind() == frontend::ast::DeclKind::Func)
                {
                    const auto* FnAst = frontend::ast::cast<frontend::ast::FuncDecl>(Header->AstDecl);
                    const QueryKey QKey = QueryKey::makeDecl(QueryKind::DeclSignature, DeclDef, nullptr);
                    QueryGuard Guard(Session.queryEngine(), QKey, Header->Origin.Source, Header->Origin.Span);
                    if (Guard.enterResult() != QueryEnterResult::Entered)
                    {
                        continue;
                    }

                    if (Header->IsAsync || Header->IsGenerator)
                    {
                        if (Header->IsGenerator)
                        {
                            Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidGeneratorDeclaration>(Header->Origin.Source, FnAst->modifiers().GeneratorSpan, {}, "generator signatures require a generator type");
                        }
                        else
                        {
                            Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidAsyncDeclaration>(Header->Origin.Source, FnAst->modifiers().AsyncSpan, {}, "async signatures require a task type");
                        }
                        static_cast<void>(Guard.finish(QueryOutcome::Failure));
                        AllOk = false;
                        continue;
                    }
                    bool SigOk = true;
                    SemFunctionDetail Detail;
                    Detail.HasBody = FnAst->Body != nullptr;
                    Detail.IsComptimeOnly = Header->IsComptime;
                    Detail.IsNoReturn = Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsNoReturn;
                    Detail.Signature.CanonicalSig.Abi = (Header->DecodedAttrs != nullptr && Header->DecodedAttrs->HasExplicitAbi) ? Header->DecodedAttrs->ExplicitAbi : hir::AbiKind::Ink;
                    Detail.Signature.CanonicalSig.IsCVariadic = FnAst->Params.HasCVariadic;
                    Detail.IsExternAbi = Detail.Signature.CanonicalSig.Abi != hir::AbiKind::Ink;

                    std::vector<hir::SemFuncParam> CanonicalParams;
                    std::unordered_set<core::Name> SeenParamNames;
                    for (const frontend::ast::Param& ParamNode : FnAst->Params.Params)
                    {
                        const frontend::ast::NormalParam* Normal = ParamNode.normal();
                        if (Normal == nullptr)
                        {
                            continue;
                        }
                        SemParamDetail PDetail;
                        PDetail.IsAnonymous = Normal->Name.isDiscard();
                        PDetail.Name = Normal->Name.isIdentifier() ? Normal->Name.identifier() : core::NAME_None;
                        PDetail.IsForward = Normal->IsForward;
                        PDetail.IsPack = Normal->IsPack;
                        PDetail.HasDefaultExpr = Normal->DefaultValue != nullptr;
                        PDetail.TypeSyntax = Normal->Type;
                        PDetail.DefaultAst = Normal->DefaultValue;
                        PDetail.DefinitionScope = Header->LexicalScope;
                        PDetail.Span = ParamNode.Span;

                        if (!PDetail.IsAnonymous && PDetail.Name != core::NAME_None && !SeenParamNames.insert(PDetail.Name).second)
                        {
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Header->Origin.Source, Normal->Name.Span, {}, std::string(core::NamePool::instance().text(PDetail.Name))));
                            SigOk = false;
                        }

                        PDetail.Type = Services->Types.resolveTypeNode(Normal->Type, Header->LexicalScope, Header->Hygiene, TypePositionKind::ValueParam);
                        if (PDetail.Type == Session.typeTable().builtinError())
                        {
                            SigOk = false;
                        }
                        else
                        {
                            static_cast<void>(Services->Layouts.computeLayout(PDetail.Type, Header->Origin.Source, ParamNode.Span));
                            const hir::SemType& PTypeInfo = Session.typeTable().get(PDetail.Type);
                            if (PTypeInfo.Kind == hir::SemTypeKind::Reference && !PTypeInfo.IsConstQual && PDetail.HasDefaultExpr)
                            {
                                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaMutRefParamDefaultForbidden>(Header->Origin.Source, ParamNode.Span, {}, PDetail.Name != core::NAME_None ? std::string(core::NamePool::instance().text(PDetail.Name)) : std::string("_")));
                                SigOk = false;
                            }
                        }

                        hir::SemFuncParam CanParam;
                        CanParam.Type = PDetail.Type;
                        CanonicalParams.push_back(CanParam);
                        Detail.Signature.Params.push_back(std::move(PDetail));
                    }

                    Detail.Signature.CanonicalSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(CanonicalParams);
                    if (FnAst->ReturnType != nullptr)
                    {
                        Detail.Signature.CanonicalSig.ReturnType = Services->Types.resolveTypeNode(FnAst->ReturnType, Header->LexicalScope, Header->Hygiene, TypePositionKind::ReturnType);
                    }
                    else
                    {
                        Detail.Signature.CanonicalSig.ReturnType = Session.typeTable().builtinVoid();
                    }

                    if (Detail.Signature.CanonicalSig.ReturnType == Session.typeTable().builtinError())
                    {
                        SigOk = false;
                    }
                    else
                    {
                        static_cast<void>(Services->Layouts.computeLayout(Detail.Signature.CanonicalSig.ReturnType, Header->Origin.Source, Header->Origin.Span));
                    }

                    Session.storeFunctionDetail(DeclDef, std::move(Detail));
                    if (SigOk)
                    {
                        static_cast<void>(Guard.finish(QueryOutcome::Success));
                    }
                    else
                    {
                        static_cast<void>(Guard.finish(QueryOutcome::Failure));
                        AllOk = false;
                    }
                }
                else if (Header->Kind == SemDeclKind::GlobalVar)
                {
                    const SemVarDetail* Var = Session.findVarDetail(DeclDef);
                    if (Var != nullptr && Var->TypeSyntax != nullptr)
                    {
                        const QueryKey QKey = QueryKey::makeDecl(QueryKind::GlobalDeclType, DeclDef, nullptr);
                        QueryGuard Guard(Session.queryEngine(), QKey, Header->Origin.Source, Header->Origin.Span);
                        if (Guard.enterResult() == QueryEnterResult::Entered)
                        {
                            const hir::TypeId Resolved = Services->Types.resolveTypeNode(Var->TypeSyntax, Header->LexicalScope, Header->Hygiene, TypePositionKind::TopLevelOrStaticVar);
                            SemVarDetail Updated = *Var;
                            Updated.Type = Resolved;
                            Session.storeVarDetail(DeclDef, std::move(Updated));
                            if (Resolved == Session.typeTable().builtinError())
                            {
                                static_cast<void>(Guard.finish(QueryOutcome::Failure));
                                AllOk = false;
                            }
                            else
                            {
                                static_cast<void>(Services->Layouts.computeLayout(Resolved, Header->Origin.Source, Header->Origin.Span));
                                static_cast<void>(Guard.finish(QueryOutcome::Success));
                            }
                        }
                    }
                }
            }

            // 3. Post-signature builtin attribute context validation & overload coexistence checks.
            for (const hir::DefId DeclDef : Container->OrderedDecls)
            {
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header == nullptr || Header->IsTemplate)
                {
                    continue;
                }
                const DeclAttrSummary EmptySummary;
                const DeclAttrSummary& Summary = Header->DecodedAttrs != nullptr ? *Header->DecodedAttrs : EmptySummary;
                if (!Services->AttrDecoder.validatePostSignatureContext(DeclDef, nullptr, Summary, Services->Ffi))
                {
                    AllOk = false;
                }
            }

            if (!Services->OverloadChecker.checkModuleOverloads(ModId))
            {
                AllOk = false;
            }
        }
        return AllOk;
    }

    bool SemaDriver::runPhase3LowerBodies(const ModuleScc& Scc)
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
            auto& HirMod = HirModulesById[ModId.Index];
            if (HirMod == nullptr)
            {
                HirMod = std::make_unique<hir::HirModule>(ModId.Index, std::string(SrcMod->canonicalPath()));
            }

            const ExpandedContainer* Container = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr);
            if (Container == nullptr)
            {
                continue;
            }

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

    bool SemaDriver::runPhase4EvalAndValidate(const ModuleScc& Scc)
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
            auto& HirMod = HirModulesById[ModId.Index];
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

    bool SemaDriver::runPhase5SealPackage(std::span<const ModuleId> PackageModules, SemaCompileOutput& Output)
    {
        if (!Services->TypeKeys.prepareStableDeclKeys(PackageModules))
        {
            Output.Succeeded = false;
            return false;
        }
        // 0. Target capability pre-check: Win32 stdcall/fastcall/vectorcall parameter stack bytes overflow (arch-sema-target-failure).
        for (const ModuleId ModId : PackageModules)
        {
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.Kind != SemDeclKind::Function || Header.DecodedAttrs == nullptr)
                {
                    continue;
                }
                if (!Header.DecodedAttrs->IsLinkImport && !Header.DecodedAttrs->IsLinkExport)
                {
                    continue;
                }
                const SemFunctionDetail* Fn = Session.findFunctionDetail(Header.Def);
                if (Fn == nullptr)
                {
                    continue;
                }
                Fn->CheckedWin32ParamStackBytes.reset();
                const auto StackBytes = hir::computeWin32ParamStackBytes(Session.target(), Session.typeTable(), Session.layoutTable(), Fn->Signature.CanonicalSig);
                if (!StackBytes.has_value())
                {
                    Output.TargetFailure = TargetCapabilityFailure{Header.Origin.Source, Header.Origin.Span, "Win32 decorated parameter stack byte count exceeds representable limit"};
                    Output.Succeeded = false;
                    return false;
                }
                Fn->CheckedWin32ParamStackBytes = *StackBytes;
            }
        }

        // 1. Global allocator validation.
        GlobalAllocatorValidator AllocValidator(Session);
        const auto AllocRes = AllocValidator.validatePackageAllocator(PackageModules);
        if (!AllocRes.has_value())
        {
            static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(AllocRes.error()));
            return false;
        }

        // 2. FFI symbol conflict validation.
        FfiSymbolConflictChecker FfiChecker(Session);
        if (!FfiChecker.validatePackageFfiSymbols(PackageModules, Services->TypeKeys))
        {
            return false;
        }

        // 3. Init hooks & dynamic init entries.
        InitHookScheduler Scheduler(Session);
        std::vector<InitHookCandidate> HookCandidates;
        for (const ModuleId ModId : PackageModules)
        {
            auto ModIt = HirModulesById.find(ModId.Index);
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
                if (!DynCands.empty())
                {
                    const auto DynRes = Scheduler.buildModuleDynamicInitEntries(*ModIt->second, DynCands);
                    if (!DynRes.has_value())
                    {
                        static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(DynRes.error()));
                        return false;
                    }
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

        const auto InitHooksRes = Scheduler.validateAndCollectPackageInitHooks(PackageModules, HookCandidates, Output.InstanceStartupPlans);
        if (!InitHooksRes.has_value())
        {
            static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(InitHooksRes.error()));
            return false;
        }

        std::vector<const hir::HirModule*> HirModPtrs;
        for (const ModuleId ModId : PackageModules)
        {
            if (auto It = HirModulesById.find(ModId.Index); It != HirModulesById.end() && It->second != nullptr)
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
            if (auto It = HirModulesById.find(ModId.Index); It != HirModulesById.end() && It->second != nullptr)
            {
                Output.HirModules.push_back(std::move(It->second));
            }
        }

        // 6. Compact symbol table.
        Output.CompactSymbols = Services->Mangler.collectCompactSymbols(Output.Reachability->symbolPlans());
        return true;
    }
} // namespace ink::sema
