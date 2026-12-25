#include "ink/sema/emission/reachability_collector.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/symbol_format.h"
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
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace ink::sema
{
    GlobalAllocatorValidator::GlobalAllocatorValidator(SemaSession& Session)
        : Session(Session)
    {
    }

    std::expected<std::optional<ResolvedGlobalAllocator>, core::Diagnostic> GlobalAllocatorValidator::validatePackageAllocator(std::span<const ModuleId> PackageModules) const
    {
        std::optional<ResolvedGlobalAllocator> Found;
        const std::string PkgName = Session.options().CurrentPackageName;

        for (const ModuleId DepId : Session.loadedDependencyModules())
        {
            if (ModuleInterface* DepMod = Session.getModule(DepId))
            {
                const auto AllocRes = DepMod->globalAllocator();
                if (!AllocRes.has_value())
                {
                    Session.recordModuleLoadFailure(AllocRes.error());
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaInvalidGlobalAllocator>({}, PkgName, AllocRes.error().Message.empty() ? "failed to load dependency global allocator metadata" : AllocRes.error().Message).build());
                }
                if (AllocRes->has_value())
                {
                    if (Found.has_value())
                    {
                        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaMultipleGlobalAllocators>({}, PkgName).build());
                    }
                    Found = ResolvedGlobalAllocator{(*AllocRes)->DeclDef, (*AllocRes)->InstanceKey, false};
                }
            }
        }

        for (const ModuleId ModId : PackageModules)
        {
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.DecodedAttrs == nullptr || !Header.DecodedAttrs->IsGlobalAllocator)
                {
                    continue;
                }
                if (Found.has_value())
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaMultipleGlobalAllocators>(Header.Origin.Span, PkgName).source(Header.Origin.Source).build());
                }
                Found = ResolvedGlobalAllocator{Header.Def, nullptr, true};
            }
        }

        return Found;
    }

    FfiSymbolConflictChecker::FfiSymbolConflictChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    std::optional<std::pair<FfiConflictKind, std::size_t>> FfiSymbolConflictChecker::checkGroup(std::span<const FfiSymbolSignature> Group)
    {
        if (Group.size() <= 1U)
        {
            return std::nullopt;
        }
        const FfiSymbolSignature& First = Group[0];
        for (std::size_t I = 1U; I < Group.size(); ++I)
        {
            const FfiSymbolSignature& Cur = Group[I];
            if (First.IsExport && Cur.IsExport)
            {
                return std::make_pair(FfiConflictKind::DuplicateExport, I);
            }
            if (First.IsExport != Cur.IsExport)
            {
                return std::make_pair(FfiConflictKind::ImportExport, I);
            }
            // Both are imports: symbol kind (IsReadonly.has_value()), readonlyness, and TypeKey must match!
            if (First.IsReadonly != Cur.IsReadonly || !std::equal(First.TypeKey.begin(), First.TypeKey.end(), Cur.TypeKey.begin(), Cur.TypeKey.end()))
            {
                return std::make_pair(FfiConflictKind::IncompatibleImports, I);
            }
        }
        return std::nullopt;
    }

    bool FfiSymbolConflictChecker::validatePackageFfiSymbols(std::span<const ModuleId> PackageModules, const TypeKeyEncoder& TypeKeys) const
    {
        struct DeclProjection
        {
                hir::DefId Def;
                std::string ModulePath;
                std::uint32_t ExpandedOrder = 0;
                bool IsExport = false;
                std::vector<std::uint8_t> TypeKeyBytes;
                std::optional<bool> IsReadonly;
                core::SourceId Source;
                core::SourceRange Span;
        };

        const SymbolMangler Mangler(Session, TypeKeys);
        std::unordered_map<std::string, std::vector<DeclProjection>> Groups;
        bool AllOk = true;

        for (const ModuleId ModId : PackageModules)
        {
            const ModuleInterface* Mod = Session.getModule(ModId);
            const std::string ModPath = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string{};

            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.DecodedAttrs == nullptr || (!Header.DecodedAttrs->IsLinkImport && !Header.DecodedAttrs->IsLinkExport))
                {
                    continue;
                }
                if (Header.Kind != SemDeclKind::Function && Header.Kind != SemDeclKind::GlobalVar)
                {
                    continue;
                }

                const bool IsData = Header.Kind == SemDeclKind::GlobalVar;
                const std::string Decorated = IsData ? Mangler.mangleGlobalVar(Header.Def, nullptr) : Mangler.mangleFunction(Header.Def, nullptr);
                if (Decorated.empty())
                {
                    if (!IsData)
                    {
                        if (const SemFunctionDetail* Fn = Session.findFunctionDetail(Header.Def); Fn != nullptr && !hir::computeWin32ParamStackBytes(Session.typeTable(), Session.layoutTable(), Fn->Signature.CanonicalSig).has_value())
                        {
                            return false;
                        }
                    }
                    const std::string DeclName = Header.Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header.Name)) : std::string("<symbol>");
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidExternalSymbolName>(Header.Origin.Source, Header.Origin.Span, {}, DeclName));
                    AllOk = false;
                    continue;
                }
                hir::TypeId DeclType;
                std::optional<bool> IsReadonly;

                if (IsData)
                {
                    if (const SemVarDetail* Var = Session.findVarDetail(Header.Def))
                    {
                        DeclType = Var->Type;
                        IsReadonly = Var->IsConst;
                    }
                }
                else
                {
                    if (const SemFunctionDetail* Fn = Session.findFunctionDetail(Header.Def))
                    {
                        hir::SemFuncSig SigCopy = Fn->Signature.CanonicalSig;
                        SigCopy.Spelling = frontend::ast::FuncTypeSpelling::Func;
                        DeclType = Session.typeTable().internFunc(SigCopy);
                    }
                }

                // Check conflict with reserved runtime entries (INK-S0969).
                if (const auto* Runtime = hir::runtime::findEntry(Session.target(), Decorated))
                {
                    if (Header.DecodedAttrs->IsLinkExport)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, {}, Decorated, "cannot export a symbol with a reserved runtime entry name"));
                        AllOk = false;
                        continue;
                    }
                    if (IsData)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, {}, Decorated, "cannot import a reserved runtime function entry as data"));
                        AllOk = false;
                        continue;
                    }
                    const auto* Detail = Session.findFunctionDetail(Header.Def);
                    const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                    const auto Physical = Detail ? Classifier.classifyFunctionSignature(Detail->Signature.CanonicalSig, false) : std::nullopt;
                    if (!Physical || !Runtime->Signature.matches(*Physical, Session.target()))
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaRuntimeEntryConflict>(Header.Origin.Source, Header.Origin.Span, {}, Decorated, "runtime import has an incompatible signature or calling convention"));
                        AllOk = false;
                        continue;
                    }
                }

                DeclProjection Proj;
                Proj.Def = Header.Def;
                Proj.ModulePath = ModPath;
                Proj.ExpandedOrder = Header.ExpandedOrder;
                Proj.IsExport = Header.DecodedAttrs->IsLinkExport;
                Proj.TypeKeyBytes = DeclType.valid() ? TypeKeys.encodeType(DeclType).Bytes : std::vector<std::uint8_t>{};
                Proj.IsReadonly = IsReadonly;
                Proj.Source = Header.Origin.Source;
                Proj.Span = Header.Origin.Span;
                Groups[Decorated].push_back(std::move(Proj));
            }
        }

        for (auto& [SymbolName, Entries] : Groups)
        {
            std::sort(Entries.begin(), Entries.end(), [](const DeclProjection& Left, const DeclProjection& Right)
                      {
                          if (const int Cmp = InitHookScheduler::compareCanonicalModuleSegments(Left.ModulePath, Right.ModulePath); Cmp != 0)
                          {
                              return Cmp < 0;
                          }
                          return Left.ExpandedOrder < Right.ExpandedOrder;
                      });

            std::vector<FfiSymbolSignature> Sigs;
            Sigs.reserve(Entries.size());
            for (const DeclProjection& Entry : Entries)
            {
                Sigs.push_back(FfiSymbolSignature{Entry.IsExport, Entry.TypeKeyBytes, Entry.IsReadonly});
            }

            if (const auto Conflict = checkGroup(Sigs); Conflict.has_value())
            {
                const DeclProjection& First = Entries[0];
                const DeclProjection& Offender = Entries[Conflict->second];
                const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, First.Source, First.Span, {}}};
                switch (Conflict->first)
                {
                case FfiConflictKind::ImportExport:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaLinkImportExportConflict>(Offender.Source, Offender.Span, Notes, SymbolName));
                    break;
                case FfiConflictKind::DuplicateExport:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateLinkExportSymbol>(Offender.Source, Offender.Span, Notes, SymbolName));
                    break;
                case FfiConflictKind::IncompatibleImports:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIncompatibleLinkImportSymbol>(Offender.Source, Offender.Span, Notes, SymbolName));
                    break;
                }
                AllOk = false;
            }
        }

        return AllOk;
    }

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
                const hir::TypeId SliceStr = Session.typeTable().internSlice(Session.typeTable().builtinString(), hir::Qualifier::Const);
                ParamsOk = Sig.Params[0].Type == SliceStr;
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

    void ReachabilityCollector::traceRuntimeRoots(std::span<const ModuleId> PackageModules, std::span<const hir::HirModule* const> HirModules, std::span<const hir::HirInitHookEntry> InitHooks, std::span<const hir::HirInstanceStartupPlan> InstanceStartups, std::optional<ResolvedGlobalAllocator> GlobalAllocator)
    {
        static_cast<void>(InstanceStartups);

        std::unordered_set<std::uint32_t> PackageModuleSet;
        for (const ModuleId ModId : PackageModules)
        {
            PackageModuleSet.insert(ModId.Index);
        }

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

        struct VisitState
        {
                bool External = false;
                bool PropagateExternal = false;
                bool Queued = false;
                std::optional<std::size_t> PlanIndex;
        };
        std::unordered_map<BodyLookupKey, VisitState, BodyLookupKeyHash> Visited;
        std::deque<BodyLookupKey> Worklist;

        // A late promotion must also propagate through bodies that were previously visited as private.
        const auto Enqueue = [&](BodyLookupKey Key, bool MarkExternal, bool PropagateToCallees)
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
        };

        if (ProgramEntry.has_value())
        {
            const SemDeclHeader* EntryHdr = Session.findLoadedDeclHeader(*ProgramEntry);
            const bool EntryIsPublic = EntryHdr != nullptr && EntryHdr->Visibility == frontend::ast::VisibilityKind::Public;
            Enqueue({*ProgramEntry}, true, EntryIsPublic);
        }
        if (GlobalAllocator.has_value() && GlobalAllocator->DefinedInCurrentPackage)
        {
            const SemDeclHeader* AllocHdr = Session.findLoadedDeclHeader(GlobalAllocator->DeclDef);
            const bool AllocIsPublic = AllocHdr != nullptr && AllocHdr->Visibility == frontend::ast::VisibilityKind::Public;
            Enqueue({GlobalAllocator->DeclDef, GlobalAllocator->InstanceKey}, true, AllocIsPublic);
        }
        for (const hir::HirInitHookEntry& Hook : InitHooks)
        {
            const SemDeclHeader* HookHdr = Session.findLoadedDeclHeader(Hook.HookFuncDef);
            const bool HookIsPublic = HookHdr != nullptr && HookHdr->Visibility == frontend::ast::VisibilityKind::Public;
            Enqueue({Hook.HookFuncDef}, true, HookIsPublic);
        }
        for (const BodyLookupKey& InitKey : DynamicInitRoots)
        {
            Enqueue(InitKey, false, false);
            Enqueue({InitKey.OwnerDef, InitKey.InstanceKey}, false, false);
        }

        for (const ModuleId ModId : PackageModules)
        {
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.IsComptime || Header.IsTemplate)
                {
                    continue;
                }
                const bool IsExport = Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsLinkExport;
                const bool IsPublic = Header.Visibility == frontend::ast::VisibilityKind::Public;
                if (Header.Kind == SemDeclKind::Function || Header.Kind == SemDeclKind::GlobalVar)
                {
                    if (IsPublic || IsExport)
                    {
                        Enqueue({Header.Def}, true, IsPublic);
                    }
                }
            }
        }

        const auto TraceConstant = [&](hir::ConstValId Id, ModuleId CallerMod, bool Propagate)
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
                Enqueue({Sym.FuncDef, Sym.InstanceKey}, Propagate || CrossMod, Propagate);
            }
            else if (Value.Kind == ComptimeValueKind::StaticGlobalAddr)
            {
                const auto& Addr = Value.globalAddrValue();
                const bool CrossMod = Addr.GlobalDef.ModuleIndex != CallerMod.Index;
                Enqueue({Addr.GlobalDef, Addr.HostInstance}, Propagate || CrossMod, Propagate);
            }
        };

        const auto Trace = [&](auto&& Self, const auto& Node, ModuleId CallerMod, bool Propagate) -> void
        {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(Node)>, hir::HirExpr>)
            {
                switch (Node.kind())
                {
                case hir::HirExprKind::ConstVal:
                    TraceConstant(hir::cast<hir::HirConstValExpr>(&Node)->Value, CallerMod, Propagate);
                    break;
                case hir::HirExprKind::Call:
                    {
                        const auto& Call = *hir::cast<hir::HirCallExpr>(&Node);
                        if (const auto* Direct = Call.directTarget())
                        {
                            const bool CrossMod = Direct->Callee.ModuleIndex != CallerMod.Index;
                            Enqueue({Direct->Callee, Direct->Instance}, Propagate || CrossMod, Propagate);
                        }
                        break;
                    }
                case hir::HirExprKind::FuncRef:
                    {
                        const auto& Ref = *hir::cast<hir::HirFuncRefExpr>(&Node);
                        const bool CrossMod = Ref.FuncDef.ModuleIndex != CallerMod.Index;
                        Enqueue({Ref.FuncDef, Ref.InstanceKey}, Propagate || CrossMod, Propagate);
                        break;
                    }
                case hir::HirExprKind::GlobalRef:
                    {
                        const auto& Ref = *hir::cast<hir::HirGlobalRefExpr>(&Node);
                        const bool CrossMod = Ref.GlobalDef.ModuleIndex != CallerMod.Index;
                        Enqueue({Ref.GlobalDef, Ref.HostInstance}, Propagate || CrossMod, Propagate);
                        break;
                    }
                default:
                    break;
                }
            }
            const auto Visit = [&](const auto& Child)
            {
                Self(Self, Child, CallerMod, Propagate);
            };
            hir::forEachChild(Node, Visit, Visit);
        };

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
                    TraceConstant(Global->MaterializedInit, Plan.EmittingModule, Propagate);
                }
            }
            if (const auto* Body = findBody(Key))
            {
                const ModuleId CallerMod{CurDef.ModuleIndex};
                if (Body->RootBlock)
                {
                    Trace(Trace, *Body->RootBlock, CallerMod, Propagate);
                }
                for (const hir::HirCleanupScope& Scope : Body->CleanupScopes)
                {
                    for (const hir::HirCleanupAction& Act : Scope.Actions)
                    {
                        if (Act.Kind == hir::CleanupActionKind::DeferStmtBlock && Act.DeferBody)
                        {
                            Trace(Trace, *Act.DeferBody, CallerMod, Propagate);
                        }
                    }
                }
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
