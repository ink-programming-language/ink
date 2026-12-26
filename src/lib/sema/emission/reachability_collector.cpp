#include "ink/sema/emission/reachability_collector.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/expected.h"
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
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidProgramEntry>({}, {}, {}, RootPkg, "root module not found"));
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
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidProgramEntry>(SrcMod != nullptr ? SrcMod->sourceId() : core::SourceId{}, {}, {}, RootPkg, MainDecls.empty() ? "missing 'main' function" : "'main' cannot be overloaded"));
                return false;
            }

            const SemDeclHeader* MainHdr = Session.findLoadedDeclHeader(MainDecls[0]);
            const SemFunctionDetail* MainFn = Session.findFunctionDetail(MainDecls[0]);
            if (MainHdr == nullptr || MainFn == nullptr || MainHdr->Kind != SemDeclKind::Function || MainHdr->Def.ModuleIndex != RootMod->Index || !MainFn->HasBody || MainHdr->IsTemplate || MainHdr->IsComptime)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidProgramEntry>(MainHdr != nullptr ? MainHdr->Origin.Source : core::SourceId{}, MainHdr != nullptr ? MainHdr->Origin.Span : core::SourceRange{}, {}, RootPkg, "'main' must be a non-generic, non-comptime function with a body defined in the root module"));
                return false;
            }

            const hir::SemFuncSig& Sig = MainFn->Signature.CanonicalSig;
            const hir::TypeId I32 = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
            bool ParamsOk = Sig.Params.empty();
            if (Sig.Params.size() == 1U)
            {
                const hir::SemType& ParamTy = Session.typeTable().get(Sig.Params[0].Type);
                ParamsOk = ParamTy.Kind == hir::SemTypeKind::Slice && ParamTy.IsConstQual && ParamTy.ElementType == Session.typeTable().builtinString();
            }
            const bool SigOk = Sig.Abi == hir::AbiKind::Ink && !MainFn->IsNoReturn && Sig.ReturnType == I32 && !Sig.IsCVariadic && ParamsOk;
            if (!SigOk)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidProgramEntry>(MainHdr->Origin.Source, MainHdr->Origin.Span, {}, RootPkg, "'main' must have Ink ABI, not be #[noreturn], and have signature 'func main() -> i32' or 'func main(args: slice[string]) -> i32'"));
                return false;
            }
            ProgramEntry = MainHdr->Def;
        }

        traceRuntimeRoots(PackageModules, HirModules, InitHooks, InstanceStartups, GlobalAllocator);
        traceComptimeEvalBodyRoots(PackageModules, HirModules);
        return true;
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
            if (!Key.OwnerDef.valid())
            {
                return;
            }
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

        void traceConstantRefs(const SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, hir::ConstValId Id, ModuleId CallerMod, bool Propagate)
        {
            if (!Id.valid() || Id.Index >= Session.constValPool().size())
            {
                return;
            }
            const auto& Value = Session.constValPool().get(Id);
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
                        for (const hir::HirExpr* DefaultHir : Session.checkedDefaultArgs(Header.Def))
                        {
                            if (DefaultHir != nullptr)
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
            const bool IsInit = Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsInitHook;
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
            Plan.RetainForExternalUse = Key.SynthTag == hir::SynthLifecycleTag::None && (IsPublic || IsExport || IsInit || IsGlobalAlloc || (ProgramEntry.has_value() && *ProgramEntry == CurDef));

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
                }
            }
            if (const auto* Body = findBody(Key))
            {
                const ModuleId CallerMod{CurDef.ModuleIndex};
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
            if (Payload.size() <= core::symbol::InlineLimit)
            {
                return;
            }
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
                      if (Left.MangledName != Right.MangledName)
                      {
                          return Left.MangledName < Right.MangledName;
                      }
                      if (Left.CanonicalPayload != Right.CanonicalPayload)
                      {
                          return Left.CanonicalPayload < Right.CanonicalPayload;
                      }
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
