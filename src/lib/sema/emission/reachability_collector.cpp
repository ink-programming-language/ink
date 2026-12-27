#include "ink/sema/emission/reachability_collector.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/symbol_format.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/hir/hir_visitor.h"
#include "ink/hir/layout.h"
#include "ink/hir/target_helpers.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <array>
#include <deque>
#include <map>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace ink::sema
{
    ReachabilityCollector::ReachabilityCollector(SemaSession& Session)
        : Session(Session)
    {
    }

    std::optional<hir::DefId> ReachabilityCollector::programEntry() const noexcept
    {
        return ProgramEntry;
    }

    std::span<const EmittedSymbolPlan> ReachabilityCollector::symbolPlans() const noexcept
    {
        return Plans;
    }

    std::span<const EmittedClosureEntryPlan> ReachabilityCollector::closureEntryPlans() const noexcept
    {
        return ClosureEntries;
    }

    std::span<const hir::TypeId> ReachabilityCollector::sharedTypes() const noexcept
    {
        return SharedTypes;
    }

    std::span<const EmittedTypePlan> ReachabilityCollector::reachableRuntimeTypes() const noexcept
    {
        return RuntimeTypes;
    }

    std::span<const EmittedTypePlan> ReachabilityCollector::reachableReflectTypes() const noexcept
    {
        return ReflectTypes;
    }

    std::optional<ResolvedGlobalAllocator> ReachabilityCollector::globalAllocator() const noexcept
    {
        return BoundGlobalAllocator;
    }

    const hir::HirFuncBody* ReachabilityCollector::findBody(const BodyLookupKey& Key) const noexcept
    {
        const auto It = Bodies.find(Key);
        return It == Bodies.end() ? nullptr : It->second;
    }

    const hir::HirGlobalVar* ReachabilityCollector::findGlobal(const InstantiatedDeclKey& Key) const noexcept
    {
        const auto It = Globals.find(Key);
        return It == Globals.end() ? nullptr : It->second;
    }

    bool ReachabilityCollector::hasDynamicInitializers() const noexcept
    {
        return HasDynamicInitializers;
    }

    bool ReachabilityCollector::collectPackageReachability(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::span<const hir::HirInstanceStartupPlan> InstanceStartups, std::optional<ResolvedGlobalAllocator> GlobalAllocator)
    {
        BoundGlobalAllocator = GlobalAllocator;
        ProgramEntry = std::nullopt;
        Plans.clear();
        Bodies.clear();
        Globals.clear();
        HasDynamicInitializers = false;

        // Check ProgramEntry for executable roots (basic-program-entry).
        if (Session.options().IsExecutableRoot)
        {
            const std::string& RootPkg = Session.options().CurrentPackageName;
            const auto RootMod = Session.findModuleByPath(RootPkg);
            if (!RootMod.has_value())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidProgramEntry>({}, {}, RootPkg, "root module not found");
                return false;
            }
            const SourceModuleProvider* SrcMod = Session.getSourceModule(*RootMod);
            const core::Name MainName = core::NamePool::instance().intern("main");
            std::vector<hir::DefId> MainDecls;
            if (SrcMod != nullptr && SrcMod->rootScope().valid())
            {
                const auto& Syms = Session.nameResolver().scope(SrcMod->rootScope()).Symbols;
                if (const auto It = Syms.find(MainName); It != Syms.end())
                {
                    for (const ScopeBindingEntry& Entry : It->second)
                    {
                        MainDecls.push_back(Entry.Def);
                    }
                }
            }

            if (MainDecls.size() != 1U)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidProgramEntry>(SrcMod != nullptr ? SrcMod->sourceId() : core::SourceId{}, {}, RootPkg, MainDecls.empty() ? "missing 'main' function" : "'main' cannot be overloaded");
                return false;
            }

            const SemDeclHeader* MainHdr = Session.findLoadedDeclHeader(MainDecls[0]);
            const SemFunctionDetail* MainFn = Session.findFunctionDetail(MainDecls[0]);
            if (MainHdr == nullptr || MainFn == nullptr || MainHdr->Kind != SemDeclKind::Function || MainHdr->Def.ModuleIndex != RootMod->Index || !MainFn->HasBody || MainHdr->IsTemplate || MainHdr->IsComptime)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidProgramEntry>(MainHdr != nullptr ? MainHdr->Origin.Source : core::SourceId{}, MainHdr != nullptr ? MainHdr->Origin.Span : core::SourceRange{}, RootPkg, "'main' must be a non-generic, non-comptime function with a body defined in the root module");
                return false;
            }

            const hir::SemFuncSig& Sig = MainFn->Signature.CanonicalSig;
            const hir::TypeId I32 = hir::TypeTable::builtin(hir::BuiltinType::I32);
            bool ParamsOk = Sig.Params.empty();
            if (Sig.Params.size() == 1U)
            {
                const hir::SemType& ParamTy = Session.typeTable().get(Sig.Params[0].Type);
                ParamsOk = ParamTy.Kind == hir::SemTypeKind::Slice && ParamTy.IsConstQual && ParamTy.ElementType == Session.typeTable().builtinString();
            }
            const bool SigOk = Sig.Abi == hir::AbiKind::Ink && !MainFn->IsNoReturn && Sig.ReturnType == I32 && !Sig.IsCVariadic && ParamsOk;
            if (!SigOk)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidProgramEntry>(MainHdr->Origin.Source, MainHdr->Origin.Span, RootPkg, "'main' must have Ink ABI, not be #[noreturn], and have signature 'func main() -> i32' or 'func main(args: slice[string]) -> i32'");
                return false;
            }
            ProgramEntry = MainHdr->Def;
        }

        traceRuntimeRoots(PackageModules, HirModules, InitHooks, InstanceStartups, GlobalAllocator);
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        traceComptimeEvalBodyRoots(PackageModules, HirModules);
        return !Session.options().Cancel.isCancelled();
    }

    namespace
    {
        struct ReachabilityVisitState
        {
                bool External = false;
                bool PropagateExternal = false;
                bool Queued = false;
                std::optional<std::size_t> PlanIndex;
        };

        using VisitMap = std::unordered_map<BodyLookupKey, ReachabilityVisitState, BodyLookupKeyHash>;

        void enqueueReachableKey(VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, BodyLookupKey Key, bool MarkExternal, bool PropagateToCallees)
        {
            INK_RETURN_IF(!Key.OwnerDef.valid());
            auto [It, Inserted] = Visited.try_emplace(Key);
            auto& State = It->second;
            const bool Promoted = (MarkExternal && !State.External) || (PropagateToCallees && !State.PropagateExternal);
            State.External |= MarkExternal;
            State.PropagateExternal |= PropagateToCallees;
            if (!State.Queued && (Inserted || Promoted))
            {
                Worklist.push_back(Key);
                State.Queued = true;
            }
        }

        void traceConstantValue(VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, const ComptimeValue& Value, ModuleId CallerMod, bool Propagate)
        {
            if (Value.Kind == ComptimeValueKind::FuncSym)
            {
                const auto& Sym = Value.funcSymValue();
                const bool CrossMod = Sym.FuncDef.ModuleIndex != CallerMod.Index;
                enqueueReachableKey(Visited, Worklist, {Sym.FuncDef, Sym.InstanceKey}, Propagate || CrossMod, Propagate);
            }
            else if (Value.Kind == ComptimeValueKind::StaticGlobalAddr)
            {
                const auto& Addr = Value.globalAddrValue();
                const bool CrossMod = Addr.GlobalDef.ModuleIndex != CallerMod.Index;
                enqueueReachableKey(Visited, Worklist, {Addr.GlobalDef, Addr.HostInstance}, Propagate || CrossMod, Propagate);
            }
            else if (Value.Kind == ComptimeValueKind::StaticGlobalSlice)
            {
                const auto Slice = Value.globalSliceValue();
                INK_RETURN_IF(Slice.Length == 0U);
                const bool CrossMod = Slice.GlobalDef.ModuleIndex != CallerMod.Index;
                enqueueReachableKey(Visited, Worklist, {Slice.GlobalDef, Slice.HostInstance}, Propagate || CrossMod, Propagate);
            }
            else if (Value.Kind == ComptimeValueKind::Aggregate || Value.Kind == ComptimeValueKind::Union)
            {
                for (const auto& Child : Value.Elements)
                {
                    traceConstantValue(Visited, Worklist, Child, CallerMod, Propagate);
                }
            }
        }

        void traceConstantRefs(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, hir::ConstValId Id, ModuleId CallerMod, bool Propagate)
        {
            INK_RETURN_IF(!Id.valid() || Id.Index >= Session.constValPool().size());
            traceConstantValue(Visited, Worklist, Session.constValPool().get(Id), CallerMod, Propagate);
        }

        void traceLifecycleRefs(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, hir::TypeId Type, ModuleId CallerMod, bool Propagate, bool Copy)
        {
            std::unordered_set<hir::TypeId> Seen;
            std::vector<hir::TypeId> Pending{Type};
            const auto Trace = [&](hir::ResolvedMethodRef Method)
            {
                if (Method.valid())
                {
                    enqueueReachableKey(Visited, Worklist, {Method.MethodDef, Method.InstanceKey}, Propagate || Method.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
                }
            };
            while (!Pending.empty())
            {
                const auto Current = Pending.back();
                Pending.pop_back();
                if (!Seen.insert(Current).second)
                {
                    continue;
                }
                const auto& Value = Session.typeTable().get(Current);
                if (Value.Kind == hir::SemTypeKind::Array)
                {
                    Pending.push_back(Value.ElementType);
                    continue;
                }
                if (const auto* Info = Session.layoutTable().findNominalInfo(Current))
                {
                    if (Copy && Info->CopyCtor.valid())
                    {
                        Trace(Info->CopyCtor);
                        continue;
                    }
                    if (!Copy)
                    {
                        Trace(Info->LayerDeinit);
                    }
                }
                const auto* Layout = Session.layoutTable().findLayout(Current);
                if (Layout && !Layout->IsUnion)
                {
                    for (const auto& Field : Layout->Fields)
                    {
                        if (!Field.IsRef)
                        {
                            Pending.push_back(Field.FieldType);
                        }
                    }
                }
            }
        }

        template <typename NodeT>
        void traceHirNodeRefs(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, const NodeT& Node, ModuleId CallerMod, bool Propagate)
        {
            if constexpr (std::is_same_v<std::remove_cvref_t<NodeT>, hir::HirExpr>)
            {
                switch (Node.kind())
                {
                case hir::HirExprKind::ConstVal:
                    traceConstantRefs(Session, Visited, Worklist, hir::cast<hir::HirConstValExpr>(&Node)->Value, CallerMod, Propagate);
                    break;
                case hir::HirExprKind::GeneratorNext:
                    {
                        const auto& Next = *hir::cast<hir::HirGeneratorNextExpr>(&Node);
                        for (const auto Method : {Next.TaskCtor, Next.EmptyCtor, Next.ValueCtor})
                        {
                            enqueueReachableKey(Visited, Worklist, {Method.MethodDef, Method.InstanceKey}, Propagate || Method.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
                        }
                        break;
                    }
                case hir::HirExprKind::ExplicitDeinit:
                    traceLifecycleRefs(Session, Visited, Worklist, hir::cast<hir::HirExplicitDeinitExpr>(&Node)->PlaceExpr->type(), CallerMod, Propagate, false);
                    break;
                case hir::HirExprKind::HeapDelete:
                    {
                        const auto* Pointer = hir::cast<hir::HirHeapDeleteExpr>(&Node)->PtrExpr;
                        traceLifecycleRefs(Session, Visited, Worklist, Session.typeTable().get(Pointer->type()).ElementType, CallerMod, Propagate, false);
                        break;
                    }
                case hir::HirExprKind::HeapNew:
                case hir::HirExprKind::PlacementNew:
                case hir::HirExprKind::Construct:
                    {
                        const auto& Plan = Node.kind() == hir::HirExprKind::Construct ? hir::cast<hir::HirConstructExpr>(&Node)->Plan : Node.kind() == hir::HirExprKind::HeapNew ? hir::cast<hir::HirHeapNewExpr>(&Node)->Plan
                                                                                                                                                                                 : hir::cast<hir::HirPlacementNewExpr>(&Node)->Plan;
                        const auto Trace = [&](hir::ResolvedMethodRef Ref)
                        {
                            if (Ref.valid())
                            {
                                enqueueReachableKey(Visited, Worklist, {Ref.MethodDef, Ref.InstanceKey}, Propagate || Ref.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
                            }
                        };
                        Trace(Plan.SelectedCtorOrCopy);
                        for (const auto Ref : Plan.InitHooksToRun)
                        {
                            Trace(Ref);
                        }
                        if (Plan.InitKind == hir::ConstructInitKind::ArrayElementsOrRepeat || Plan.InitKind == hir::ConstructInitKind::SynthesizedMemberwiseCopy)
                        {
                            traceLifecycleRefs(Session, Visited, Worklist, Plan.ConstructedType, CallerMod, Propagate, true);
                            traceLifecycleRefs(Session, Visited, Worklist, Plan.ConstructedType, CallerMod, Propagate, false);
                        }
                        break;
                    }
                case hir::HirExprKind::Call:
                    {
                        const auto& Call = *hir::cast<hir::HirCallExpr>(&Node);
                        if (const auto* Direct = Call.directTarget())
                        {
                            const bool CrossMod = Direct->Callee.ModuleIndex != CallerMod.Index;
                            enqueueReachableKey(Visited, Worklist, {Direct->Callee, Direct->Instance}, Propagate || CrossMod, Propagate);
                        }
                        break;
                    }
                case hir::HirExprKind::FuncRef:
                    {
                        const auto& Ref = *hir::cast<hir::HirFuncRefExpr>(&Node);
                        const bool CrossMod = Ref.FuncDef.ModuleIndex != CallerMod.Index;
                        enqueueReachableKey(Visited, Worklist, {Ref.FuncDef, Ref.InstanceKey}, Propagate || CrossMod, Propagate);
                        break;
                    }
                case hir::HirExprKind::GlobalRef:
                    {
                        const auto& Ref = *hir::cast<hir::HirGlobalRefExpr>(&Node);
                        const bool CrossMod = Ref.GlobalDef.ModuleIndex != CallerMod.Index;
                        enqueueReachableKey(Visited, Worklist, {Ref.GlobalDef, Ref.HostInstance}, Propagate || CrossMod, Propagate);
                        break;
                    }
                default:
                    break;
                }
            }
            else if (Node.kind() == hir::HirStmtKind::Assign)
            {
                const auto& Assign = *hir::cast<hir::HirAssignStmt>(&Node);
                if (Assign.Plan.Init == hir::AssignmentInitKind::Copy)
                {
                    traceLifecycleRefs(Session, Visited, Worklist, Assign.Target->type(), CallerMod, Propagate, true);
                }
                std::vector<const hir::AssignmentUpdate*> Pending{&Assign.Plan.Update};
                while (!Pending.empty())
                {
                    const auto& Update = *Pending.back();
                    Pending.pop_back();
                    if (const auto Ref = Update.Method; Ref.valid())
                    {
                        enqueueReachableKey(Visited, Worklist, {Ref.MethodDef, Ref.InstanceKey}, Propagate || Ref.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
                    }
                    for (const auto& Element : Update.Elements)
                    {
                        Pending.push_back(&Element);
                    }
                }
            }
            const auto Visit = [&](const auto& Child)
            {
                traceHirNodeRefs(Session, Visited, Worklist, Child, CallerMod, Propagate);
            };
            hir::forEachChild(Node, Visit, Visit);
        }
    } // namespace

    void ReachabilityCollector::traceRuntimeRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::span<const hir::HirInstanceStartupPlan> InstanceStartups, std::optional<ResolvedGlobalAllocator> GlobalAllocator)
    {
        static_cast<void>(InstanceStartups);

        std::unordered_set<std::uint32_t> PackageModuleSet;
        for (const ModuleId ModId : PackageModules)
        {
            PackageModuleSet.insert(ModId.Index);
        }

        // Index package HIR bodies and globals, collecting dynamic initializer roots.
        std::vector<BodyLookupKey> DynamicInitRoots;
        for (const hir::HirModule* Mod : HirModules)
        {
            if (!Mod || !PackageModuleSet.contains(Mod->moduleId()))
            {
                continue;
            }
            for (const hir::HirFuncBody* Body : Mod->functions())
            {
                if (Body != nullptr && !Body->IsComptimeOnly)
                {
                    Bodies.emplace(BodyLookupKey{Body->OwnerDef, Body->InstanceKey, Body->WrapLayerDepth, Body->SynthTag}, Body);
                }
            }
            for (const auto& Global : Mod->globals())
            {
                if (Global.InitKind == hir::GlobalInitKind::DynamicRuntime)
                {
                    HasDynamicInitializers = true;
                    if (Global.DynamicInitBody != nullptr)
                    {
                        const BodyLookupKey InitKey{Global.GlobalDef, Global.HostInstanceKey, 0U, hir::SynthLifecycleTag::DynamicGlobalInit};
                        Bodies.emplace(InitKey, Global.DynamicInitBody);
                        DynamicInitRoots.push_back(InitKey);
                    }
                }
                Globals.emplace(InstantiatedDeclKey{Global.GlobalDef, Global.HostInstanceKey}, &Global);
            }
        }

        // Seed runtime reachability roots.
        VisitMap Visited;
        std::deque<BodyLookupKey> Worklist;

        if (ProgramEntry.has_value())
        {
            const SemDeclHeader* EntryHdr = Session.findLoadedDeclHeader(*ProgramEntry);
            const bool EntryIsPublic = EntryHdr != nullptr && EntryHdr->Visibility == frontend::ast::VisibilityKind::Public;
            enqueueReachableKey(Visited, Worklist, {*ProgramEntry}, true, EntryIsPublic);
        }
        if (GlobalAllocator.has_value() && GlobalAllocator->DefinedInCurrentPackage)
        {
            const SemDeclHeader* AllocHdr = Session.findLoadedDeclHeader(GlobalAllocator->DeclDef);
            const bool AllocIsPublic = AllocHdr != nullptr && AllocHdr->Visibility == frontend::ast::VisibilityKind::Public;
            enqueueReachableKey(Visited, Worklist, {GlobalAllocator->DeclDef, GlobalAllocator->InstanceKey}, true, AllocIsPublic);
        }
        for (const hir::HirInitHookEntry& Hook : InitHooks)
        {
            const SemDeclHeader* HookHdr = Session.findLoadedDeclHeader(Hook.HookFuncDef);
            const bool HookIsPublic = HookHdr != nullptr && HookHdr->Visibility == frontend::ast::VisibilityKind::Public;
            enqueueReachableKey(Visited, Worklist, {Hook.HookFuncDef}, true, HookIsPublic);
        }
        for (const BodyLookupKey& InitKey : DynamicInitRoots)
        {
            enqueueReachableKey(Visited, Worklist, InitKey, false, false);
            enqueueReachableKey(Visited, Worklist, {InitKey.OwnerDef, InitKey.InstanceKey}, false, false);
        }

        for (const ModuleId ModId : PackageModules)
        {
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.IsTemplate)
                {
                    continue;
                }
                const bool IsPublic = Header.Visibility == frontend::ast::VisibilityKind::Public;
                if (Header.IsComptime)
                {
                    if (IsPublic && Header.Kind == SemDeclKind::GlobalVar)
                    {
                        if (const auto Val = Session.findComptimeConstVal(Header.Def, nullptr); Val.has_value())
                        {
                            traceConstantRefs(Session, Visited, Worklist, *Val, ModId, true);
                        }
                    }
                    continue;
                }
                const bool IsExport = Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsLinkExport;
                if (Header.Kind == SemDeclKind::Function || Header.Kind == SemDeclKind::GlobalVar)
                {
                    if (IsPublic || IsExport)
                    {
                        enqueueReachableKey(Visited, Worklist, {Header.Def}, true, IsPublic);
                    }
                    if (IsPublic && Header.Kind == SemDeclKind::Function)
                    {
                        for (const auto& Default : Session.checkedDefaultArgs(Header.Def))
                        {
                            if (const auto* DefaultHir = Default.expression())
                            {
                                traceHirNodeRefs(Session, Visited, Worklist, *DefaultHir, ModId, true);
                            }
                        }
                    }
                }
            }
        }

        // Propagate reachability and external visibility through HIR bodies and materialized constants.
        while (!Worklist.empty())
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled());
            const BodyLookupKey Key = Worklist.front();
            const hir::DefId CurDef = Key.OwnerDef;
            auto& State = Visited.find(Key)->second;
            State.Queued = false;
            const bool Propagate = State.PropagateExternal;
            Worklist.pop_front();

            const SemDeclHeader* Header = Session.findLoadedDeclHeader(CurDef);
            if (Header == nullptr)
            {
                continue;
            }

            const bool IsLocalPkg = PackageModuleSet.contains(CurDef.ModuleIndex);
            const bool IsImport = Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsLinkImport;
            const bool IsExport = Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsLinkExport;
            const bool IsPublic = Header->Visibility == frontend::ast::VisibilityKind::Public;
            const bool IsGlobalAlloc = GlobalAllocator.has_value() && GlobalAllocator->DefinedInCurrentPackage && GlobalAllocator->DeclDef == CurDef && GlobalAllocator->InstanceKey == Key.InstanceKey;

            EmittedSymbolPlan Plan;
            Plan.Def = CurDef;
            Plan.InstanceKey = Key.InstanceKey;
            Plan.WrapLayerDepth = Key.WrapLayerDepth;
            Plan.SynthTag = Key.SynthTag;
            Plan.EmittingModule = ModuleId{CurDef.ModuleIndex};
            Plan.SourceVisibility = Header->Visibility;
            Plan.EmitRuntimeMachineCode = IsLocalPkg && !IsImport;
            Plan.RetainForExternalUse = Key.SynthTag == hir::SynthLifecycleTag::None && (IsPublic || IsExport || Header->isInitHook() || IsGlobalAlloc || ProgramEntry == CurDef);

            if (!IsLocalPkg || IsImport)
            {
                Plan.Linkage = MachineLinkageKind::ExternalDecl;
            }
            else if (Plan.RetainForExternalUse || State.External)
            {
                Plan.Linkage = MachineLinkageKind::ExternalStrong;
            }
            else
            {
                Plan.Linkage = MachineLinkageKind::LocalInternal;
            }

            if (!State.PlanIndex)
            {
                State.PlanIndex = Plans.size();
                Plans.push_back(Plan);
            }
            else
            {
                Plans[*State.PlanIndex] = Plan;
            }
            if (Key.SynthTag == hir::SynthLifecycleTag::None)
            {
                if (const auto* Global = findGlobal({CurDef, Key.InstanceKey}))
                {
                    traceConstantRefs(Session, Visited, Worklist, Global->MaterializedInit, Plan.EmittingModule, Propagate);
                    if (Global->NeedsExitDestructor)
                    {
                        traceLifecycleRefs(Session, Visited, Worklist, Global->Type, Plan.EmittingModule, Propagate, false);
                    }
                }
            }
            // The methods of a bound coroutine handle belong to its result
            // instance, not to the module's non-template concrete functions.
            // Load each on demand, including deinitializers reached only via
            // cleanup actions or a suspended await slot.
            if (Plan.EmitRuntimeMachineCode && Key.InstanceKey && !Bodies.contains(Key))
            {
                if (const auto* InstanceBody = Session.findLoweredBody(Key); InstanceBody && !InstanceBody->IsComptimeOnly)
                {
                    Bodies.emplace(Key, InstanceBody);
                }
            }
            if (const auto* Body = findBody(Key))
            {
                const ModuleId CallerMod{CurDef.ModuleIndex};
                if (Body->CoroutinePlan)
                {
                    const auto Ctor = Body->CoroutinePlan->HandleCtor;
                    enqueueReachableKey(Visited, Worklist, {Ctor.MethodDef, Ctor.InstanceKey}, Propagate || Ctor.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
                }
                for (const auto& Slot : Body->LocalSlots)
                {
                    if (Slot.Kind == hir::LocalSlotKind::AwaitTask || (Slot.Kind == hir::LocalSlotKind::StmtTemporary && Slot.DropFlag.valid()))
                    {
                        traceLifecycleRefs(Session, Visited, Worklist, Slot.Type, CallerMod, Propagate, false);
                    }
                }
                for (const auto& Scope : Body->CleanupScopes)
                {
                    for (const auto& Action : Scope.Actions)
                    {
                        if (Action.Kind != hir::CleanupActionKind::Inactive && Action.TargetSlot.Index < Body->LocalSlots.size())
                        {
                            traceLifecycleRefs(Session, Visited, Worklist, Body->LocalSlots[Action.TargetSlot.Index].Type, CallerMod, Propagate, false);
                        }
                    }
                }
                hir::forEachBodyRoot(*Body, [&](const hir::HirStmt& Root)
                                     {
                                         traceHirNodeRefs(Session, Visited, Worklist, Root, CallerMod, Propagate);
                                     });
            }
        }
    }

    void ReachabilityCollector::traceComptimeEvalBodyRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules)
    {
        static_cast<void>(PackageModules);
        static_cast<void>(HirModules);
    }

    std::vector<CompactSymbol> collectCompactSymbols(const SemaSession& Session, const SymbolMangler& Mangler, std::span<const EmittedSymbolPlan> Plans)
    {
        std::vector<CompactSymbol> Collected;

        auto RecordIfCompact = [&](std::string_view KindTag, std::vector<std::uint8_t> Payload, ModuleId Mod, core::SourceId Source, core::SourceRange Span)
        {
            INK_RETURN_IF(Payload.size() <= core::symbol::InlineLimit);
            CompactSymbol Entry;
            Entry.MangledName = SymbolMangler::formatInkInternalSymbol(KindTag, Payload);
            Entry.CanonicalPayload = std::move(Payload);
            Entry.Module = Mod;
            Entry.Source = Source;
            Entry.Span = Span;
            Collected.push_back(std::move(Entry));
        };

        for (const EmittedSymbolPlan& Plan : Plans)
        {
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(Plan.Def);
            if (Header == nullptr)
            {
                continue;
            }
            if (Plan.SynthTag == hir::SynthLifecycleTag::DropInPlace)
            {
                RecordIfCompact(core::symbol::describe(core::symbol::EntityKind::DropInPlace).Tag, Mangler.buildDropInPlacePayload(Plan.Def, Plan.InstanceKey), Plan.EmittingModule, Header->Origin.Source, Header->Origin.Span);
                continue;
            }
            const bool IsGlobalEntity = (Header->Kind == SemDeclKind::GlobalVar || Header->Kind == SemDeclKind::StaticField) && Plan.SynthTag == hir::SynthLifecycleTag::None;
            if (IsGlobalEntity)
            {
                const SemVarDetail* VarDetail = Session.findVarDetail(Plan.Def, Plan.InstanceKey);
                const std::uint32_t FieldOrd = VarDetail != nullptr ? VarDetail->DirectFieldOrdinal : hir::HirGlobalVar::InvalidFieldOrdinal;
                if (Mangler.isExplicitFfiGlobalVar(Plan.Def, Plan.InstanceKey, FieldOrd))
                {
                    continue;
                }
                RecordIfCompact(core::symbol::describe(core::symbol::EntityKind::GlobalVar).Tag, Mangler.buildGlobalVarPayload(Plan.Def, Plan.InstanceKey, FieldOrd), Plan.EmittingModule, Header->Origin.Source, Header->Origin.Span);
            }
            else
            {
                if (Mangler.isExplicitFfiFunction(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag))
                {
                    continue;
                }
                RecordIfCompact(core::symbol::describe(core::symbol::EntityKind::Function).Tag, Mangler.buildFunctionPayload(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag), Plan.EmittingModule, Header->Origin.Source, Header->Origin.Span);
            }
        }

        std::sort(Collected.begin(), Collected.end(), [&](const CompactSymbol& Left, const CompactSymbol& Right)
                  {
                      INK_RETURN_IF(Left.MangledName != Right.MangledName, Left.MangledName < Right.MangledName);
                      INK_RETURN_IF(Left.CanonicalPayload != Right.CanonicalPayload, Left.CanonicalPayload < Right.CanonicalPayload);
                      const ModuleInterface* LeftMod = Session.getModule(Left.Module);
                      const ModuleInterface* RightMod = Session.getModule(Right.Module);
                      const std::string_view LeftPath = LeftMod != nullptr ? LeftMod->canonicalPath() : std::string_view{};
                      const std::string_view RightPath = RightMod != nullptr ? RightMod->canonicalPath() : std::string_view{};
                      if (const int Cmp = InitHookScheduler::compareCanonicalModuleSegments(LeftPath, RightPath); Cmp != 0)
                      {
                          return Cmp < 0;
                      }
                      const std::size_t LeftOff = Left.Span.isValid() ? Left.Span.getBegin().getByteOffset() : 0U;
                      const std::size_t RightOff = Right.Span.isValid() ? Right.Span.getBegin().getByteOffset() : 0U;
                      return LeftOff < RightOff;
                  });

        std::vector<CompactSymbol> Deduplicated;
        for (CompactSymbol& Entry : Collected)
        {
            if (!Deduplicated.empty() && Deduplicated.back().MangledName == Entry.MangledName && Deduplicated.back().CanonicalPayload == Entry.CanonicalPayload)
            {
                continue;
            }
            Deduplicated.push_back(std::move(Entry));
        }
        return Deduplicated;
    }
} // namespace ink::sema
