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
        ClosureEntries.clear();
        SharedTypes.clear();
        RuntimeTypes.clear();
        ReflectTypes.clear();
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

        void recordClosureEntry(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::vector<EmittedClosureEntryPlan>& ClosureEntries, ClosureEntryKey Key, ModuleId CallerMod, bool Propagate)
        {
            if (!Key.ClosureType.valid() || !Key.TargetFuncType.valid())
            {
                return;
            }
            const auto& ClosureInfo = Session.typeTable().get(Key.ClosureType);
            if (ClosureInfo.Kind != hir::SemTypeKind::Closure || !ClosureInfo.NominalDef.valid())
            {
                return;
            }
            const bool Exists = std::ranges::any_of(ClosureEntries, [&](const EmittedClosureEntryPlan& Existing)
                                                    {
                                                        return Existing.Key == Key;
                                                    });
            if (!Exists)
            {
                ClosureEntries.push_back(EmittedClosureEntryPlan{
                    .Key = Key,
                    .CallTarget = ClosureInfo.NominalDef,
                    .CallInstance = ClosureInfo.InstanceKey,
                    .EmittingModule = ModuleId{ClosureInfo.NominalDef.ModuleIndex},
                    .Linkage = MachineLinkageKind::LinkOnceOdr,
                });
            }
            enqueueReachableKey(Visited, Worklist, {ClosureInfo.NominalDef, ClosureInfo.InstanceKey}, Propagate || ClosureInfo.NominalDef.ModuleIndex != CallerMod.Index, Propagate);
        }

        void traceReflectType(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::unordered_set<hir::TypeId>& SeenRuntimeTypes, std::vector<hir::TypeId>& OrderedRuntimeTypes, std::unordered_set<hir::TypeId>& SeenReflectTypes, std::vector<hir::TypeId>& OrderedReflectTypes, std::vector<EmittedClosureEntryPlan>& ClosureEntries, hir::TypeId RootType, ModuleId CallerMod, bool Propagate);

        void traceConstantValue(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::unordered_set<hir::TypeId>& SeenRuntimeTypes, std::vector<hir::TypeId>& OrderedRuntimeTypes, std::unordered_set<hir::TypeId>& SeenReflectTypes, std::vector<hir::TypeId>& OrderedReflectTypes, std::vector<EmittedClosureEntryPlan>& ClosureEntries, const ComptimeValue& Value, ModuleId CallerMod, bool Propagate)
        {
            if (Value.Kind == ComptimeValueKind::RuntimeTypeInfoVal)
            {
                traceReflectType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Value.metaTypeValue(), CallerMod, Propagate);
            }
            else if (Value.Kind == ComptimeValueKind::FuncSym)
            {
                const auto& Sym = Value.funcSymValue();
                const bool CrossMod = Sym.FuncDef.ModuleIndex != CallerMod.Index;
                enqueueReachableKey(Visited, Worklist, {Sym.FuncDef, Sym.InstanceKey}, Propagate || CrossMod, Propagate);
            }
            else if (Value.Kind == ComptimeValueKind::ClosureEntry)
            {
                const auto Entry = Value.closureEntryValue();
                recordClosureEntry(Session, Visited, Worklist, ClosureEntries, {Entry.ClosureType, Entry.TargetFuncType}, CallerMod, Propagate);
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
            else if (Value.Kind == ComptimeValueKind::Pointer || Value.Kind == ComptimeValueKind::FuncValue)
            {
                if (Value.PtrPayload.Origin == PtrOriginKind::StaticGlobal || Value.PtrPayload.Origin == PtrOriginKind::FunctionSym)
                {
                    const bool CrossMod = Value.PtrPayload.TargetSymbolDef.ModuleIndex != CallerMod.Index;
                    enqueueReachableKey(Visited, Worklist, {Value.PtrPayload.TargetSymbolDef, Value.PtrPayload.TargetInstance}, Propagate || CrossMod, Propagate);
                }
            }
            else if (Value.Kind == ComptimeValueKind::SliceView)
            {
                if (Value.SliceLen != 0U && Value.PtrPayload.Origin == PtrOriginKind::StaticGlobal)
                {
                    const bool CrossMod = Value.PtrPayload.TargetSymbolDef.ModuleIndex != CallerMod.Index;
                    enqueueReachableKey(Visited, Worklist, {Value.PtrPayload.TargetSymbolDef, Value.PtrPayload.TargetInstance}, Propagate || CrossMod, Propagate);
                }
            }
            else if (Value.Kind == ComptimeValueKind::Aggregate || Value.Kind == ComptimeValueKind::Union)
            {
                for (const auto& Child : Value.Elements)
                {
                    traceConstantValue(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Child, CallerMod, Propagate);
                }
            }
        }

        void traceConstantRefs(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::unordered_set<hir::TypeId>& SeenRuntimeTypes, std::vector<hir::TypeId>& OrderedRuntimeTypes, std::unordered_set<hir::TypeId>& SeenReflectTypes, std::vector<hir::TypeId>& OrderedReflectTypes, std::vector<EmittedClosureEntryPlan>& ClosureEntries, hir::ConstValId Id, ModuleId CallerMod, bool Propagate)
        {
            INK_RETURN_IF(!Id.valid() || Id.Index >= Session.constValPool().size());
            traceConstantValue(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Session.constValPool().get(Id), CallerMod, Propagate);
        }

        void traceLifecycleRefs(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, hir::TypeId Type, ModuleId CallerMod, bool Propagate, bool Copy);

        void traceRuntimeType(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::unordered_set<hir::TypeId>& SeenRuntimeTypes, std::vector<hir::TypeId>& OrderedRuntimeTypes, std::unordered_set<hir::TypeId>& SeenReflectTypes, std::vector<hir::TypeId>& OrderedReflectTypes, std::vector<EmittedClosureEntryPlan>& ClosureEntries, hir::TypeId Type, ModuleId CallerMod, bool Propagate)
        {
            std::vector<hir::TypeId> Pending{Type};
            while (!Pending.empty())
            {
                const hir::TypeId Cur = Pending.back();
                Pending.pop_back();
                if (!Cur.valid() || !Session.typeTable().contains(Cur))
                {
                    continue;
                }
                const auto& T = Session.typeTable().get(Cur);
                if (T.Kind == hir::SemTypeKind::Pointer || T.Kind == hir::SemTypeKind::Reference || T.Kind == hir::SemTypeKind::Slice || T.Kind == hir::SemTypeKind::Array)
                {
                    Pending.push_back(T.ElementType);
                    continue;
                }
                if (T.Kind == hir::SemTypeKind::Tuple)
                {
                    for (const auto Elem : T.TupleElements)
                    {
                        Pending.push_back(Elem);
                    }
                    continue;
                }
                if (T.Kind != hir::SemTypeKind::Nominal && T.Kind != hir::SemTypeKind::NominalInstance)
                {
                    continue;
                }
                if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsComptimeOnly | hir::TypeFlags::IsOpaqueFfi))
                {
                    continue;
                }
                const bool IsReflect = Session.typeHasReflectMetadata(Cur);
                if (IsReflect)
                {
                    traceReflectType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Cur, CallerMod, Propagate);
                }
                const auto* Hier = Session.findNominalHierarchy(Cur);
                const bool IsClass = hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass);
                const bool IsIface = hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface);
                const bool ImplementsAnyIface = Hier && !Hier->AllInterfaces.empty();
                if (!IsClass && !IsIface && !ImplementsAnyIface && !IsReflect)
                {
                    continue;
                }
                if (!SeenRuntimeTypes.insert(Cur).second)
                {
                    continue;
                }
                OrderedRuntimeTypes.push_back(Cur);
                if (!IsIface)
                {
                    traceLifecycleRefs(Session, Visited, Worklist, Cur, CallerMod, Propagate, false);
                }

                if (const auto* Info = Session.layoutTable().findNominalInfo(Cur))
                {
                    if (Info->DirectBaseType.valid())
                    {
                        Pending.push_back(Info->DirectBaseType);
                    }
                    if (Info->LayerDeinit.valid())
                    {
                        enqueueReachableKey(Visited, Worklist, {Info->LayerDeinit.MethodDef, Info->LayerDeinit.InstanceKey}, Propagate || Info->LayerDeinit.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
                    }
                    for (const auto& Field : Info->Fields)
                    {
                        if (!Field.IsRef)
                        {
                            Pending.push_back(Field.FieldType);
                        }
                    }
                }
                if (IsClass)
                {
                    if (const auto* VTable = Session.layoutTable().findClassVTable(Cur))
                    {
                        for (const auto& Slot : VTable->MethodSlots)
                        {
                            if (Slot.valid())
                            {
                                enqueueReachableKey(Visited, Worklist, {Slot.MethodDef, Slot.InstanceKey}, Propagate || Slot.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
                            }
                        }
                    }
                }
                if (Hier)
                {
                    for (const hir::TypeId Iface : Hier->AllInterfaces)
                    {
                        Pending.push_back(Iface);
                        if (!IsIface)
                        {
                            if (const auto* ITable = Session.layoutTable().findInterfaceTable(Cur, Iface))
                            {
                                for (const auto& Entry : ITable->MethodImplSlots)
                                {
                                    if (Entry.ImplMethod.valid())
                                    {
                                        enqueueReachableKey(Visited, Worklist, {Entry.ImplMethod.MethodDef, Entry.ImplMethod.InstanceKey}, Propagate || Entry.ImplMethod.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
                                    }
                                }
                            }
                        }
                    }
                }
            }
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
                if (Value.Kind == hir::SemTypeKind::Tuple)
                {
                    for (const auto Elem : Value.TupleElements)
                    {
                        Pending.push_back(Elem);
                    }
                    continue;
                }
                if (Value.Kind == hir::SemTypeKind::Closure)
                {
                    for (const auto& Cap : Value.ClosureCaptures)
                    {
                        if (!Cap.IsRef)
                        {
                            Pending.push_back(Cap.FieldType);
                        }
                    }
                    continue;
                }
                if (const auto* Info = Session.layoutTable().findNominalInfo(Current))
                {
                    if (Info->DirectBaseType.valid())
                    {
                        Pending.push_back(Info->DirectBaseType);
                    }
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

        void traceReflectType(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::unordered_set<hir::TypeId>& SeenRuntimeTypes, std::vector<hir::TypeId>& OrderedRuntimeTypes, std::unordered_set<hir::TypeId>& SeenReflectTypes, std::vector<hir::TypeId>& OrderedReflectTypes, std::vector<EmittedClosureEntryPlan>& ClosureEntries, hir::TypeId RootType, ModuleId CallerMod, bool Propagate)
        {
            std::vector<hir::TypeId> Pending{RootType};
            while (!Pending.empty())
            {
                const hir::TypeId Cur = Pending.back();
                Pending.pop_back();
                if (!Session.typeHasReflectMetadata(Cur) || !SeenReflectTypes.insert(Cur).second)
                {
                    continue;
                }
                OrderedReflectTypes.push_back(Cur);
                const auto& T = Session.typeTable().get(Cur);
                const auto TraceTagAttrs = [&](std::span<const AppliedAttribute> Attrs)
                {
                    for (const AppliedAttribute& A : Attrs)
                    {
                        if (A.Retention == AttrRetentionKind::Runtime && A.MaterializedRuntimeTagVal.valid())
                        {
                            traceConstantRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, A.MaterializedRuntimeTagVal, CallerMod, Propagate);
                            const hir::TypeId RecTy = Session.constValPool().get(A.MaterializedRuntimeTagVal).Type;
                            if (Session.typeHasReflectMetadata(RecTy))
                            {
                                Pending.push_back(RecTy);
                            }
                        }
                    }
                };
                if (T.NominalDef.valid())
                {
                    TraceTagAttrs(Session.effectiveAppliedAttrs(T.NominalDef, T.InstanceKey));
                }
                if (const auto* Info = Session.layoutTable().findNominalInfo(Cur))
                {
                    if (Info->DirectBaseType.valid() && Session.typeHasReflectMetadata(Info->DirectBaseType))
                    {
                        Pending.push_back(Info->DirectBaseType);
                    }
                    for (const auto& F : Info->Fields)
                    {
                        if (Session.typeHasReflectMetadata(F.FieldType))
                        {
                            Pending.push_back(F.FieldType);
                        }
                        if (F.FieldDef.valid())
                        {
                            TraceTagAttrs(Session.effectiveAppliedAttrs(F.FieldDef, T.InstanceKey));
                        }
                    }
                }
                if (const auto* Hier = Session.findNominalHierarchy(Cur))
                {
                    for (const hir::TypeId Iface : Hier->AllInterfaces)
                    {
                        if (Session.typeHasReflectMetadata(Iface))
                        {
                            Pending.push_back(Iface);
                        }
                    }
                }
                if (const auto* Cont = Session.findExpandedContainer(T.NominalDef, T.InstanceKey))
                {
                    for (const hir::DefId MDef : Cont->OrderedDecls)
                    {
                        TraceTagAttrs(Session.effectiveAppliedAttrs(MDef, T.InstanceKey));
                    }
                }
            }
        }

        template <typename NodeT>
        void traceHirNodeRefs(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::unordered_set<hir::TypeId>& SeenRuntimeTypes, std::vector<hir::TypeId>& OrderedRuntimeTypes, std::unordered_set<hir::TypeId>& SeenReflectTypes, std::vector<hir::TypeId>& OrderedReflectTypes, std::vector<EmittedClosureEntryPlan>& ClosureEntries, const NodeT& Node, ModuleId CallerMod, bool Propagate)
        {
            if constexpr (std::is_same_v<std::remove_cvref_t<NodeT>, hir::HirExpr>)
            {
                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Node.type(), CallerMod, Propagate);
                switch (Node.kind())
                {
                case hir::HirExprKind::ConstVal:
                    traceConstantRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, hir::cast<hir::HirConstValExpr>(&Node)->Value, CallerMod, Propagate);
                    break;
                case hir::HirExprKind::ComptimeTypeQuery:
                    {
                        const auto* Query = hir::cast<hir::HirComptimeTypeQueryExpr>(&Node);
                        if (Query->QueryKind == hir::ComptimeTypeQueryKind::RuntimeTypeInfo && Query->TypeExpr != nullptr && Query->TypeExpr->kind() == hir::HirExprKind::ConstVal)
                        {
                            const auto& CV = Session.constValPool().get(hir::cast<hir::HirConstValExpr>(Query->TypeExpr)->Value);
                            if (CV.Kind == ComptimeValueKind::MetaType)
                            {
                                traceReflectType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, CV.metaTypeValue(), CallerMod, Propagate);
                            }
                        }
                        break;
                    }
                case hir::HirExprKind::MakeClosure:
                    {
                        const auto& ClosureInfo = Session.typeTable().get(Node.type());
                        if (ClosureInfo.Kind == hir::SemTypeKind::Closure && ClosureInfo.NominalDef.valid())
                        {
                            enqueueReachableKey(Visited, Worklist, {ClosureInfo.NominalDef, ClosureInfo.InstanceKey}, Propagate || ClosureInfo.NominalDef.ModuleIndex != CallerMod.Index, Propagate);
                            traceLifecycleRefs(Session, Visited, Worklist, Node.type(), CallerMod, Propagate, false);
                            for (const auto& Cap : ClosureInfo.ClosureCaptures)
                            {
                                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Cap.FieldType, CallerMod, Propagate);
                            }
                        }
                        break;
                    }
                case hir::HirExprKind::Cast:
                    {
                        const auto* Cast = hir::cast<hir::HirCastExpr>(&Node);
                        if (Cast->CastKind == hir::HirCastKind::ClosureToFuncPtr && Cast->Operand != nullptr)
                        {
                            recordClosureEntry(Session, Visited, Worklist, ClosureEntries, {Cast->Operand->type(), Cast->type()}, CallerMod, Propagate);
                        }
                        else if (Cast->CastKind == hir::HirCastKind::ClassValueSliceCopy)
                        {
                            traceLifecycleRefs(Session, Visited, Worklist, Cast->type(), CallerMod, Propagate, true);
                        }
                        else if (Cast->CastKind == hir::HirCastKind::EraseClosureToFuncValue && Cast->Operand != nullptr)
                        {
                            const hir::TypeId ClosureTy = Cast->Operand->type();
                            const auto& ClosureInfo = Session.typeTable().get(ClosureTy);
                            if (ClosureInfo.Kind == hir::SemTypeKind::Closure && ClosureInfo.NominalDef.valid())
                            {
                                enqueueReachableKey(Visited, Worklist, {ClosureInfo.NominalDef, ClosureInfo.InstanceKey}, Propagate || ClosureInfo.NominalDef.ModuleIndex != CallerMod.Index, Propagate);
                                traceLifecycleRefs(Session, Visited, Worklist, ClosureTy, CallerMod, Propagate, false);
                                if (const auto* Hdr = Session.findLoadedDeclHeader(ClosureInfo.NominalDef); !ClosureInfo.ClosureCaptures.empty() && (Cast->Operand->category() != hir::PlaceCategory::Rvalue || (Hdr && Hdr->IsAsync)))
                                {
                                    traceLifecycleRefs(Session, Visited, Worklist, ClosureTy, CallerMod, Propagate, true);
                                }
                            }
                        }
                        if (Cast->TestedTargetType.valid())
                        {
                            traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Cast->TestedTargetType, CallerMod, Propagate);
                            // Also track non-class concrete target types of dynCast / is so their TypeDesc is emitted!
                            const auto& Tested = Session.typeTable().get(Cast->TestedTargetType);
                            if ((Tested.Kind == hir::SemTypeKind::Nominal || Tested.Kind == hir::SemTypeKind::NominalInstance) && !hir::hasTypeFlag(Tested.Flags, hir::TypeFlags::IsComptimeOnly | hir::TypeFlags::IsOpaqueFfi))
                            {
                                if (SeenRuntimeTypes.insert(Cast->TestedTargetType).second)
                                {
                                    OrderedRuntimeTypes.push_back(Cast->TestedTargetType);
                                }
                            }
                        }
                        break;
                    }
                case hir::HirExprKind::CheckCast:
                    {
                        const auto& TargetInfo = Session.typeTable().get(Node.type());
                        if (TargetInfo.Kind == hir::SemTypeKind::Pointer && TargetInfo.ElementType.valid())
                        {
                            traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, TargetInfo.ElementType, CallerMod, Propagate);
                            const auto& Tested = Session.typeTable().get(TargetInfo.ElementType);
                            if ((Tested.Kind == hir::SemTypeKind::Nominal || Tested.Kind == hir::SemTypeKind::NominalInstance) && !hir::hasTypeFlag(Tested.Flags, hir::TypeFlags::IsComptimeOnly | hir::TypeFlags::IsOpaqueFfi))
                            {
                                if (SeenRuntimeTypes.insert(TargetInfo.ElementType).second)
                                {
                                    OrderedRuntimeTypes.push_back(TargetInfo.ElementType);
                                }
                            }
                        }
                        break;
                    }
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
                        const auto ElemType = Session.typeTable().get(Pointer->type()).ElementType;
                        traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, ElemType, CallerMod, Propagate);
                        traceLifecycleRefs(Session, Visited, Worklist, ElemType, CallerMod, Propagate, false);
                        break;
                    }
                case hir::HirExprKind::HeapNew:
                case hir::HirExprKind::PlacementNew:
                case hir::HirExprKind::Construct:
                    {
                        const auto& Plan = Node.kind() == hir::HirExprKind::Construct ? hir::cast<hir::HirConstructExpr>(&Node)->Plan : Node.kind() == hir::HirExprKind::HeapNew ? hir::cast<hir::HirHeapNewExpr>(&Node)->Plan
                                                                                                                                                                                 : hir::cast<hir::HirPlacementNewExpr>(&Node)->Plan;
                        traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Plan.ConstructedType, CallerMod, Propagate);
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
                            enqueueReachableKey(Visited, Worklist, Session.functionBodyKey(Direct->Callee, Direct->Instance), Propagate || CrossMod, Propagate);
                        }
                        else if (const auto* Virtual = Call.virtualTarget())
                        {
                            if (Virtual->InterfaceType)
                            {
                                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, *Virtual->InterfaceType, CallerMod, Propagate);
                            }
                            if (Virtual->Receiver)
                            {
                                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Virtual->Receiver->type(), CallerMod, Propagate);
                            }
                        }
                        else if (const auto* Intrinsic = Call.intrinsicTarget())
                        {
                            if (Intrinsic->ElementInit != nullptr)
                            {
                                traceHirNodeRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, *Intrinsic->ElementInit, CallerMod, Propagate);
                            }
                            if (Intrinsic->Kind == hir::HirIntrinsicKind::CopyInitElement && Intrinsic->TargetType.valid())
                            {
                                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Intrinsic->TargetType, CallerMod, Propagate);
                                traceLifecycleRefs(Session, Visited, Worklist, Intrinsic->TargetType, CallerMod, Propagate, true);
                            }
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
                traceHirNodeRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Child, CallerMod, Propagate);
            };
            hir::forEachChild(Node, Visit, Visit);
        }
        void traceBodyRefs(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::unordered_set<hir::TypeId>& SeenRuntimeTypes, std::vector<hir::TypeId>& OrderedRuntimeTypes, std::unordered_set<hir::TypeId>& SeenReflectTypes, std::vector<hir::TypeId>& OrderedReflectTypes, std::vector<EmittedClosureEntryPlan>& ClosureEntries, const hir::HirFuncBody* Body, hir::DefId CurDef, bool Propagate)
        {
            const ModuleId CallerMod{CurDef.ModuleIndex};
            if (Body->Signature.ReceiverType.valid())
            {
                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Body->Signature.ReceiverType, CallerMod, Propagate);
            }
            if (Body->Signature.ReturnType.valid())
            {
                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Body->Signature.ReturnType, CallerMod, Propagate);
            }
            for (const auto& P : Body->Signature.Params)
            {
                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, P.Type, CallerMod, Propagate);
            }
            if (Body->CoroutinePlan)
            {
                const auto Ctor = Body->CoroutinePlan->HandleCtor;
                enqueueReachableKey(Visited, Worklist, {Ctor.MethodDef, Ctor.InstanceKey}, Propagate || Ctor.MethodDef.ModuleIndex != CallerMod.Index, Propagate);
            }
            for (const auto& Slot : Body->LocalSlots)
            {
                traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Slot.Type, CallerMod, Propagate);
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
                                     traceHirNodeRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Root, CallerMod, Propagate);
                                 });
        }

        // Follow definition-site bindings, including private templates, without
        // instantiating or checking discarded branches. Unknown names retain the
        // potentially visible definitions, never arbitrary concrete instances.
        std::unordered_set<hir::DefId, hir::DefIdHash> collectTemplateDependencies(const SemaSession& Session, std::span<const ModuleId> Modules)
        {
            std::unordered_set<hir::DefId, hir::DefIdHash> Retained;
            std::deque<hir::DefId> Pending;
            std::unordered_map<core::Name, std::vector<hir::DefId>> ByName;
            const auto Retain = [&](hir::DefId Def)
            {
                if (Def.valid() && Retained.insert(Def).second)
                {
                    Pending.push_back(Def);
                }
            };
            for (auto Mod : Modules)
            {
                for (const auto& Header : Session.declHeadersInModule(Mod))
                {
                    if (Header.IsTemplate && (Header.Visibility == frontend::ast::VisibilityKind::Public || Header.Kind == SemDeclKind::Extend))
                    {
                        Retain(Header.Def);
                    }
                    if (Header.Origin.HostInstanceKey == nullptr && (Header.IsTemplate || Header.Kind == SemDeclKind::Function || Header.Kind == SemDeclKind::Method || Header.Kind == SemDeclKind::GlobalVar || Header.Kind == SemDeclKind::StaticField || Header.Kind == SemDeclKind::Struct || Header.Kind == SemDeclKind::Class || Header.Kind == SemDeclKind::Union || Header.Kind == SemDeclKind::Enum || Header.Kind == SemDeclKind::Interface || Header.Kind == SemDeclKind::TypeAlias))
                    {
                        ByName[Header.Name].push_back(Header.Def);
                    }
                }
            }
            std::unordered_map<std::uint32_t, std::unordered_set<core::Name>> Processed;
            while (!Pending.empty())
            {
                const auto Def = Pending.front();
                Pending.pop_front();
                const auto* Skeleton = Session.findTemplateSkeleton(Def);
                if (!Skeleton)
                {
                    continue;
                }
                const auto RetainCandidates = [&](core::Name Name)
                {
                    if (!Processed[Def.ModuleIndex].insert(Name).second)
                    {
                        return;
                    }
                    const auto Visit = [&](const auto& Candidates)
                    {
                        for (auto Candidate : Candidates)
                        {
                            const auto* Header = Session.findLoadedDeclHeader(Candidate);
                            if (Header && (Header->Visibility == frontend::ast::VisibilityKind::Public || Candidate.ModuleIndex == Def.ModuleIndex))
                            {
                                Retain(Candidate);
                            }
                        }
                    };
                    if (Name == core::NAME_None)
                    {
                        for (const auto& [_, Candidates] : ByName)
                        {
                            Visit(Candidates);
                        }
                    }
                    else if (const auto It = ByName.find(Name); It != ByName.end())
                    {
                        Visit(It->second);
                    }
                };
                for (const auto& Binding : Skeleton->Phase1Bindings.Entries)
                {
                    Retain(Binding.ResolvedDef);
                    for (const auto Candidate : Binding.Candidates)
                    {
                        Retain(Candidate);
                    }
                    if (Binding.Kind == Phase1BindingKind::DeferredLookup)
                    {
                        RetainCandidates(Binding.DeferredName);
                    }
                }
                for (const auto Name : Skeleton->Phase1Bindings.UnboundReferences)
                {
                    RetainCandidates(Name);
                }
            }
            return Retained;
        }
    } // namespace

    void ReachabilityCollector::traceRuntimeRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::span<const hir::HirInstanceStartupPlan> InstanceStartups, std::optional<ResolvedGlobalAllocator> GlobalAllocator)
    {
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
        std::unordered_set<hir::TypeId> SeenRuntimeTypes;
        std::vector<hir::TypeId> OrderedRuntimeTypes;
        std::unordered_set<hir::TypeId> SeenReflectTypes;
        std::vector<hir::TypeId> OrderedReflectTypes;
        RuntimeTypes.clear();
        ReflectTypes.clear();

        for (const auto& [Key, Global] : Globals)
        {
            if (Global != nullptr && Global->InitKind == hir::GlobalInitKind::StaticMaterialized && Global->NeedsExitDestructor)
            {
                enqueueReachableKey(Visited, Worklist, {Key.Def, Key.Instance}, true, false);
            }
        }

        std::unordered_set<hir::DefId, hir::DefIdHash> UnitTestDispatchDefs;
        for (const UnitTestEntry& UT : Session.unitTests())
        {
            if (UT.ModuleDispatch.valid() && UnitTestDispatchDefs.insert(UT.ModuleDispatch).second)
            {
                enqueueReachableKey(Visited, Worklist, {UT.ModuleDispatch}, true, true);
            }
        }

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
            if (GlobalAllocator->AllocMethod.valid())
            {
                enqueueReachableKey(Visited, Worklist, {GlobalAllocator->AllocMethod.MethodDef, GlobalAllocator->AllocMethod.InstanceKey}, true, true);
            }
            if (GlobalAllocator->FreeMethod.valid())
            {
                enqueueReachableKey(Visited, Worklist, {GlobalAllocator->FreeMethod.MethodDef, GlobalAllocator->FreeMethod.InstanceKey}, true, true);
            }
        }
        for (const hir::HirInitHookEntry& Hook : InitHooks)
        {
            const SemDeclHeader* HookHdr = Session.findLoadedDeclHeader(Hook.HookFuncDef);
            const bool HookIsPublic = HookHdr != nullptr && HookHdr->Visibility == frontend::ast::VisibilityKind::Public;
            enqueueReachableKey(Visited, Worklist, {Hook.HookFuncDef}, true, HookIsPublic);
        }
        for (const auto& Startup : InstanceStartups)
        {
            for (const auto& Action : Startup.Actions)
            {
                const auto* Header = Session.findLoadedDeclHeader(Action.TargetDecl);
                if (Header)
                {
                    const auto Tag = Action.Priority ? hir::SynthLifecycleTag::None : hir::SynthLifecycleTag::DynamicGlobalInit;
                    enqueueReachableKey(Visited, Worklist, {Action.TargetDecl, Header->Origin.HostInstanceKey, 0U, Tag}, true, false);
                }
            }
        }
        for (const BodyLookupKey& InitKey : DynamicInitRoots)
        {
            enqueueReachableKey(Visited, Worklist, InitKey, false, false);
            enqueueReachableKey(Visited, Worklist, {InitKey.OwnerDef, InitKey.InstanceKey}, false, false);
        }

        const auto Retained = collectTemplateDependencies(Session, PackageModules);
        for (const ModuleId ModId : PackageModules)
        {
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.IsTemplate)
                {
                    continue;
                }
                bool HasTemplateOwner = false;
                for (hir::DefId Anc = Header.OwnerDef; Anc.valid();)
                {
                    const auto* AncHdr = Session.findLoadedDeclHeader(Anc);
                    if (AncHdr == nullptr)
                    {
                        break;
                    }
                    if (AncHdr->IsTemplate)
                    {
                        HasTemplateOwner = true;
                        break;
                    }
                    Anc = AncHdr->OwnerDef;
                }
                if (HasTemplateOwner)
                {
                    continue;
                }
                const bool IsPublic = Header.Visibility == frontend::ast::VisibilityKind::Public;
                const bool FromTemplate = Retained.contains(Header.Def) && !Header.Origin.HostInstanceKey;
                if (Header.IsComptime)
                {
                    if ((IsPublic || FromTemplate) && (Header.Kind == SemDeclKind::GlobalVar || Header.Kind == SemDeclKind::StaticField))
                    {
                        if (const auto Val = Session.findComptimeConstVal(Header.Def, nullptr); Val.has_value())
                        {
                            traceConstantRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, *Val, ModId, true);
                        }
                    }
                    continue;
                }
                if (Header.Kind == SemDeclKind::Class || Header.Kind == SemDeclKind::Interface || Header.Kind == SemDeclKind::Struct || Header.Kind == SemDeclKind::Enum || Header.Kind == SemDeclKind::Union)
                {
                    if (IsPublic || FromTemplate)
                    {
                        if (const auto NomType = Session.typeTable().findNominal(Header.Def); NomType && !hir::hasTypeFlag(Session.typeTable().get(*NomType).Flags, hir::TypeFlags::IsComptimeOnly))
                        {
                            traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, *NomType, ModId, true);
                            traceLifecycleRefs(Session, Visited, Worklist, *NomType, ModId, true, false);
                            traceLifecycleRefs(Session, Visited, Worklist, *NomType, ModId, true, true);
                            if (const auto* Info = Session.layoutTable().findNominalInfo(*NomType))
                            {
                                for (const auto Method : {Info->CopyAssign, Info->MoveAssign})
                                {
                                    if (Method.valid())
                                    {
                                        enqueueReachableKey(Visited, Worklist, {Method.MethodDef, Method.InstanceKey}, true, true);
                                    }
                                }
                            }
                        }
                    }
                    continue;
                }
                const bool IsExport = Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsLinkExport;
                const auto* OwnerHdr = Header.OwnerDef.valid() ? Session.findLoadedDeclHeader(Header.OwnerDef) : nullptr;
                const bool PublicHost = OwnerHdr && (OwnerHdr->Visibility == frontend::ast::VisibilityKind::Public || OwnerHdr->Kind == SemDeclKind::Extend || Retained.contains(OwnerHdr->Def));
                const bool IsMember = Header.Kind == SemDeclKind::Method || Header.Kind == SemDeclKind::StaticField;
                const bool IsLifecycle = Header.Kind == SemDeclKind::Constructor || Header.Kind == SemDeclKind::InitHookMethod || Header.Kind == SemDeclKind::DeinitMethod;
                const bool IsRoot = IsExport || FromTemplate || (IsPublic && (Header.Kind == SemDeclKind::Function || Header.Kind == SemDeclKind::GlobalVar)) || (PublicHost && ((IsPublic && IsMember) || IsLifecycle));
                if (IsRoot && (IsMember || IsLifecycle || Header.Kind == SemDeclKind::Function || Header.Kind == SemDeclKind::GlobalVar))
                {
                    const auto Key = Session.functionBodyKey(Header.Def, nullptr);
                    if (Header.Kind == SemDeclKind::GlobalVar || Header.Kind == SemDeclKind::StaticField || (Header.DecodedAttrs && Header.DecodedAttrs->IsLinkImport) || Bodies.contains(Key))
                    {
                        enqueueReachableKey(Visited, Worklist, Key, true, IsPublic || FromTemplate || IsLifecycle);
                    }
                }
                if (IsRoot || (PublicHost && Header.Kind == SemDeclKind::Field))
                {
                    for (const auto& Default : Session.checkedDefaultArgs(Header.Def))
                    {
                        if (const auto* DefaultHir = Default.expression())
                        {
                            traceHirNodeRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, *DefaultHir, ModId, true);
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
            const auto* GlobalVar = Key.SynthTag == hir::SynthLifecycleTag::None ? findGlobal({CurDef, Key.InstanceKey}) : nullptr;
            const bool IsStaticExitGlobal = GlobalVar != nullptr && GlobalVar->InitKind == hir::GlobalInitKind::StaticMaterialized && GlobalVar->NeedsExitDestructor;

            EmittedSymbolPlan Plan;
            Plan.Def = CurDef;
            Plan.InstanceKey = Key.InstanceKey;
            Plan.WrapLayerDepth = Key.WrapLayerDepth;
            Plan.SynthTag = Key.SynthTag;
            Plan.EmittingModule = ModuleId{CurDef.ModuleIndex};
            Plan.SourceVisibility = Header->Visibility;
            const bool IsComptimeFunc = Header->IsComptime && Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField;
            Plan.EmitRuntimeMachineCode = (IsLocalPkg || Key.InstanceKey != nullptr) && !IsImport && !IsComptimeFunc;
            const bool InstanceDynamicInit = Key.SynthTag == hir::SynthLifecycleTag::DynamicGlobalInit && Header->Origin.HostInstanceKey != nullptr;
            const bool IsUnitDispatch = UnitTestDispatchDefs.contains(CurDef);
            const bool IsClosureRetained = Header->Kind == SemDeclKind::Closure && State.External;
            Plan.RetainForExternalUse = InstanceDynamicInit || IsClosureRetained || (Key.SynthTag == hir::SynthLifecycleTag::None && (IsPublic || IsExport || Header->isInitHook() || IsGlobalAlloc || IsStaticExitGlobal || ProgramEntry == CurDef || IsUnitDispatch));

            if ((!IsLocalPkg && Key.InstanceKey == nullptr) || IsImport)
            {
                Plan.Linkage = MachineLinkageKind::ExternalDecl;
            }
            else if (Key.InstanceKey != nullptr)
            {
                Plan.Linkage = MachineLinkageKind::LinkOnceOdr;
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
                    traceRuntimeType(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Global->Type, Plan.EmittingModule, Propagate);
                    traceConstantRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Global->MaterializedInit, Plan.EmittingModule, Propagate);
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
                traceBodyRefs(Session, Visited, Worklist, SeenRuntimeTypes, OrderedRuntimeTypes, SeenReflectTypes, OrderedReflectTypes, ClosureEntries, Body, CurDef, Propagate);
            }
        }

        // Emit deterministic RuntimeTypes, ReflectTypes, and SharedTypes plans.
        std::unordered_set<hir::TypeId> CrossModuleUsedTypes;
        for (const auto& Plan : Plans)
        {
            if (Plan.RetainForExternalUse || Plan.Linkage == MachineLinkageKind::ExternalStrong)
            {
                if (const auto* Fn = Session.findFunctionDetail(Plan.Def, Plan.InstanceKey))
                {
                    CrossModuleUsedTypes.insert(Fn->Signature.CanonicalSig.ReturnType);
                    for (const auto& P : Fn->Signature.CanonicalSig.Params)
                    {
                        CrossModuleUsedTypes.insert(P.Type);
                    }
                }
            }
        }
        const auto MakeTypePlan = [&](hir::TypeId Type) -> EmittedTypePlan
        {
            const auto& T = Session.typeTable().get(Type);
            const bool LocalDef = T.NominalDef.valid() && PackageModuleSet.contains(T.NominalDef.ModuleIndex);
            const auto* Hdr = T.NominalDef.valid() ? Session.findLoadedDeclHeader(T.NominalDef) : nullptr;
            const bool IsPublic = Hdr != nullptr && Hdr->Visibility == frontend::ast::VisibilityKind::Public;
            EmittedTypePlan TypePlan;
            TypePlan.Type = Type;
            if (!LocalDef && T.InstanceKey == nullptr)
            {
                TypePlan.Linkage = MachineLinkageKind::ExternalDecl;
            }
            else if (T.InstanceKey != nullptr)
            {
                TypePlan.Linkage = MachineLinkageKind::LinkOnceOdr;
            }
            else if (IsPublic || CrossModuleUsedTypes.contains(Type))
            {
                TypePlan.Linkage = MachineLinkageKind::ExternalStrong;
            }
            else
            {
                TypePlan.Linkage = MachineLinkageKind::LocalInternal;
            }
            return TypePlan;
        };
        RuntimeTypes.reserve(OrderedRuntimeTypes.size());
        std::unordered_set<hir::TypeId> SeenShared;
        for (const hir::TypeId Type : OrderedRuntimeTypes)
        {
            RuntimeTypes.push_back(MakeTypePlan(Type));
            const auto& T = Session.typeTable().get(Type);
            if (T.NominalDef.valid() && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass | hir::TypeFlags::IsInterface | hir::TypeFlags::IsComptimeOnly) && SeenShared.insert(Type).second)
            {
                SharedTypes.push_back(Type);
            }
        }
        ReflectTypes.reserve(OrderedReflectTypes.size());
        for (const hir::TypeId Type : OrderedReflectTypes)
        {
            ReflectTypes.push_back(MakeTypePlan(Type));
        }
    }

    void ReachabilityCollector::traceComptimeEvalBodyRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules)
    {
        static_cast<void>(HirModules);
        std::unordered_set<std::uint32_t> PackageModuleSet;
        for (const ModuleId ModId : PackageModules)
        {
            PackageModuleSet.insert(ModId.Index);
        }
        std::unordered_map<BodyLookupKey, std::size_t, BodyLookupKeyHash> PlanIndexByKey;
        for (std::size_t I = 0U; I < Plans.size(); ++I)
        {
            PlanIndexByKey.emplace(BodyLookupKey{Plans[I].Def, Plans[I].InstanceKey, Plans[I].WrapLayerDepth, Plans[I].SynthTag}, I);
        }
        VisitMap Visited;
        std::deque<BodyLookupKey> Worklist;
        std::unordered_set<hir::TypeId> Runtime, Reflect;
        std::vector<hir::TypeId> RuntimeOrder, ReflectOrder;
        std::vector<EmittedClosureEntryPlan> EvalEntries;
        for (const auto& Plan : Plans)
        {
            if (Plan.RetainForExternalUse || Plan.Linkage == MachineLinkageKind::ExternalStrong)
            {
                enqueueReachableKey(Visited, Worklist, {Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag}, true, true);
            }
        }
        for (const auto& [Key, Body] : Session.allLoweredBodies())
        {
            if (Body && Body->IsComptimeOnly)
            {
                enqueueReachableKey(Visited, Worklist, Key, true, true);
            }
        }
        while (!Worklist.empty())
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled());
            const auto Key = Worklist.front();
            Worklist.pop_front();
            const auto* Body = Session.findLoweredBody(Key);
            if (!Body || !PackageModuleSet.contains(Key.OwnerDef.ModuleIndex))
            {
                continue;
            }
            const auto* Header = Session.findLoadedDeclHeader(Key.OwnerDef);
            if (!Header || !Header->supportsComptimeCall(Body->Signature.Abi, Session.wellKnownItems().identify(Key.OwnerDef) == WellKnownItemKind::AsyncGeneratorNext))
            {
                continue;
            }
            traceBodyRefs(Session, Visited, Worklist, Runtime, RuntimeOrder, Reflect, ReflectOrder, EvalEntries, Body, Key.OwnerDef, true);
            if (const auto It = PlanIndexByKey.find(Key); It != PlanIndexByKey.end())
            {
                Plans[It->second].ExportInInkMetaEvalBody = true;
            }
            else
            {
                EmittedSymbolPlan Plan;
                Plan.Def = Key.OwnerDef;
                Plan.InstanceKey = Key.InstanceKey;
                Plan.WrapLayerDepth = Key.WrapLayerDepth;
                Plan.SynthTag = Key.SynthTag;
                Plan.EmittingModule = ModuleId{Key.OwnerDef.ModuleIndex};
                Plan.SourceVisibility = Header->Visibility;
                Plan.Linkage = Key.InstanceKey != nullptr ? MachineLinkageKind::LinkOnceOdr : MachineLinkageKind::LocalInternal;
                Plan.EmitRuntimeMachineCode = false;
                Plan.ExportInInkMetaEvalBody = true;
                PlanIndexByKey.emplace(Key, Plans.size());
                Plans.push_back(Plan);
            }
        }
    }

    std::vector<CompactSymbol> collectCompactSymbols(const SemaSession& Session, const SymbolMangler& Mangler, std::span<const EmittedSymbolPlan> Plans, const ReachabilityCollector* Reachability, std::span<const ModuleId> PackageModules)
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

        // Also collect compact symbols across runtime types, reflect types, closure entries, and module dynamic inits.
        auto RecordTypeCompact = [&](core::symbol::EntityKind Kind, std::initializer_list<hir::TypeId> Types, ModuleId Mod, core::SourceId Source, core::SourceRange Span)
        {
            std::vector<std::uint8_t> Payload;
            for (const hir::TypeId Ty : Types)
            {
                const auto Key = TypeKeyEncoder(Session).encodeType(Ty);
                if (Key.Bytes.empty())
                {
                    return;
                }
                core::appendFramed(Payload, Key.Bytes);
            }
            RecordIfCompact(core::symbol::describe(Kind).Tag, std::move(Payload), Mod, Source, Span);
        };
        if (Reachability != nullptr)
        {
            for (const auto& TypePlan : Reachability->reachableRuntimeTypes())
            {
                if (TypePlan.Linkage == MachineLinkageKind::ExternalDecl)
                {
                    continue;
                }
                const auto& T = Session.typeTable().get(TypePlan.Type);
                const auto* Hdr = T.NominalDef.valid() ? Session.findLoadedDeclHeader(T.NominalDef) : nullptr;
                const ModuleId Mod = T.NominalDef.valid() ? ModuleId{T.NominalDef.ModuleIndex} : ModuleId{};
                const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
                const core::SourceRange Spn = Hdr ? Hdr->Origin.Span : core::SourceRange{};
                RecordTypeCompact(core::symbol::EntityKind::TypeDesc, {TypePlan.Type}, Mod, Src, Spn);
                RecordTypeCompact(core::symbol::EntityKind::DropInPlace, {TypePlan.Type}, Mod, Src, Spn);
                RecordTypeCompact(core::symbol::EntityKind::DeleteThunk, {TypePlan.Type}, Mod, Src, Spn);
                if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass))
                {
                    RecordTypeCompact(core::symbol::EntityKind::ClassVTable, {TypePlan.Type}, Mod, Src, Spn);
                    RecordTypeCompact(core::symbol::EntityKind::InterfaceIndex, {TypePlan.Type}, Mod, Src, Spn);
                }
                if (const auto* Hier = Session.findNominalHierarchy(TypePlan.Type))
                {
                    for (const hir::TypeId Iface : Hier->AllInterfaces)
                    {
                        RecordTypeCompact(core::symbol::EntityKind::InterfaceTable, {TypePlan.Type, Iface}, Mod, Src, Spn);
                    }
                }
            }
            for (const auto& ReflectPlan : Reachability->reachableReflectTypes())
            {
                if (ReflectPlan.Linkage == MachineLinkageKind::ExternalDecl)
                {
                    continue;
                }
                const auto& T = Session.typeTable().get(ReflectPlan.Type);
                const auto* Hdr = T.NominalDef.valid() ? Session.findLoadedDeclHeader(T.NominalDef) : nullptr;
                const ModuleId Mod = T.NominalDef.valid() ? ModuleId{T.NominalDef.ModuleIndex} : ModuleId{};
                const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
                const core::SourceRange Spn = Hdr ? Hdr->Origin.Span : core::SourceRange{};
                RecordTypeCompact(core::symbol::EntityKind::RuntimeTypeMetadata, {ReflectPlan.Type}, Mod, Src, Spn);
            }
            for (const auto& Ce : Reachability->closureEntryPlans())
            {
                const auto* Hdr = Session.findLoadedDeclHeader(Ce.CallTarget);
                const core::SourceId Src = Hdr ? Hdr->Origin.Source : core::SourceId{};
                const core::SourceRange Spn = Hdr ? Hdr->Origin.Span : core::SourceRange{};
                RecordTypeCompact(core::symbol::EntityKind::ClosureEntry, {Ce.Key.ClosureType, Ce.Key.TargetFuncType}, Ce.EmittingModule, Src, Spn);
            }
        }
        std::unordered_set<std::uint32_t> ModulesWithDynInit;
        for (const auto& Plan : Plans)
        {
            if (Plan.SynthTag == hir::SynthLifecycleTag::DynamicGlobalInit)
            {
                ModulesWithDynInit.insert(Plan.EmittingModule.Index);
            }
        }
        for (const ModuleId ModId : PackageModules)
        {
            if (ModulesWithDynInit.contains(ModId.Index))
            {
                if (const auto* Mod = Session.getModule(ModId); Mod != nullptr && !Mod->canonicalPath().empty())
                {
                    std::vector<std::uint8_t> Payload;
                    core::appendFramedString(Payload, Mod->canonicalPath());
                    RecordIfCompact(core::symbol::describe(core::symbol::EntityKind::ModuleInit).Tag, std::move(Payload), ModId, {}, {});
                }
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
