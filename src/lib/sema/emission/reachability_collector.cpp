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

        const auto MapLoadFailure = [&](ModuleLoadError&& Failure)
        {
            std::string Reason = Failure.Message.empty() ? "failed to load dependency global allocator metadata" : Failure.Message;
            Session.recordModuleLoadFailure(std::move(Failure));
            return core::makeDiagnosticBuilder<core::DiagnosticKind::SemaInvalidGlobalAllocator>({}, PkgName, std::move(Reason)).build();
        };

        for (const ModuleId DepId : Session.loadedDependencyModules())
        {
            if (ModuleInterface* DepMod = Session.getModule(DepId))
            {
                INK_TRY_ASSIGN(const auto Alloc, DepMod->globalAllocator().transform_error(MapLoadFailure));
                if (Alloc.has_value())
                {
                    if (Found.has_value())
                    {
                        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaMultipleGlobalAllocators>({}, PkgName).build());
                    }
                    Found = ResolvedGlobalAllocator{Alloc->DeclDef, Alloc->InstanceKey, false};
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

    bool FfiSymbolConflictChecker::validatePackageFfiSymbols(std::span<const ModuleId> PackageModules, const TypeKeyEncoder& TypeKeys, const DecoratedFunctions& Preflight) const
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
                std::string Decorated;
                if (IsData)
                {
                    Decorated = Mangler.mangleGlobalVar(Header.Def, nullptr);
                }
                else if (const auto It = Preflight.find(Header.Def); It != Preflight.end())
                {
                    Decorated = It->second;
                }
                else
                {
                    // Standalone validation has no driver preflight to reuse.
                    const auto Checked = Mangler.checkFfiFunctionDecoration(Header.Def, nullptr);
                    if (!Checked)
                    {
                        return false;
                    }
                    Decorated = Mangler.mangleFfiFunction(*Checked).Name;
                }
                if (Decorated.empty())
                {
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

        void traceDefaultArgDecls(SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, std::span<const hir::DefId> Decls, ModuleId OwnerMod)
        {
            for (const hir::DefId Def : Decls)
            {
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def);
                if (Header == nullptr || Header->IsTemplate)
                {
                    continue;
                }
                if (Header->IsComptime)
                {
                    if (Header->Kind == SemDeclKind::GlobalVar)
                    {
                        if (const auto Val = Session.findComptimeConstVal(Def, nullptr); Val.has_value())
                        {
                            traceConstantRefs(Session, Visited, Worklist, *Val, OwnerMod, true);
                        }
                    }
                    continue;
                }
                if (Header->Kind == SemDeclKind::Function || Header->Kind == SemDeclKind::GlobalVar)
                {
                    enqueueReachableKey(Visited, Worklist, {Def}, true, true);
                }
            }
        }

        void traceDefaultArgAst(SemaSession& Session, VisitMap& Visited, std::deque<BodyLookupKey>& Worklist, const frontend::ast::Expr* Expr, ScopeId DefScope, ModuleId OwnerMod)
        {
            if (Expr == nullptr || !DefScope.valid())
            {
                return;
            }
            namespace ast = frontend::ast;
            const std::uint32_t UseOrder = Session.nameResolver().scope(DefScope).CurrentOrder;
            switch (Expr->getKind())
            {
            case ast::ExprKind::Identifier:
                {
                    const auto* Id = ast::cast<ast::IdentifierExpr>(Expr);
                    if (const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(DefScope, Id->Name, {}, UseOrder)); Lookup && Lookup->Kind == LookupOutcomeKind::Decls)
                    {
                        traceDefaultArgDecls(Session, Visited, Worklist, Lookup->Decls, OwnerMod);
                    }
                    return;
                }
            case ast::ExprKind::MemberAccess:
                {
                    std::vector<core::Name> Segs;
                    const ast::Expr* Cursor = Expr;
                    while (Cursor != nullptr)
                    {
                        if (const auto* Mem = ast::dynCast<ast::MemberAccessExpr>(Cursor))
                        {
                            if (!Mem->Member.isIdentifier())
                            {
                                Segs.clear();
                                break;
                            }
                            Segs.push_back(Mem->Member.identifier());
                            Cursor = Mem->Base;
                        }
                        else if (const auto* Id = ast::dynCast<ast::IdentifierExpr>(Cursor))
                        {
                            Segs.push_back(Id->Name);
                            Cursor = nullptr;
                        }
                        else
                        {
                            Segs.clear();
                            break;
                        }
                    }
                    if (Segs.size() >= 2U)
                    {
                        std::reverse(Segs.begin(), Segs.end());
                        if (const auto Qual = Session.unwrapModuleLoad(Session.nameResolver().resolveQualifiedPath(DefScope, Segs, {}, UseOrder, {}, {})); Qual && Qual->Kind == LookupOutcomeKind::Decls)
                        {
                            traceDefaultArgDecls(Session, Visited, Worklist, Qual->Decls, OwnerMod);
                            return;
                        }
                    }
                    traceDefaultArgAst(Session, Visited, Worklist, ast::cast<ast::MemberAccessExpr>(Expr)->Base, DefScope, OwnerMod);
                    return;
                }
            case ast::ExprKind::Paren:
                traceDefaultArgAst(Session, Visited, Worklist, ast::cast<ast::ParenExpr>(Expr)->Inner, DefScope, OwnerMod);
                return;
            case ast::ExprKind::Unary:
                traceDefaultArgAst(Session, Visited, Worklist, ast::cast<ast::UnaryExpr>(Expr)->Operand, DefScope, OwnerMod);
                return;
            case ast::ExprKind::Binary:
                {
                    const auto* Bin = ast::cast<ast::BinaryExpr>(Expr);
                    traceDefaultArgAst(Session, Visited, Worklist, Bin->Left, DefScope, OwnerMod);
                    traceDefaultArgAst(Session, Visited, Worklist, Bin->Right, DefScope, OwnerMod);
                    return;
                }
            case ast::ExprKind::Call:
                {
                    const auto* Call = ast::cast<ast::CallExpr>(Expr);
                    traceDefaultArgAst(Session, Visited, Worklist, Call->Callee, DefScope, OwnerMod);
                    for (const auto& Arg : Call->Args)
                    {
                        traceDefaultArgAst(Session, Visited, Worklist, Arg.Value, DefScope, OwnerMod);
                    }
                    return;
                }
            case ast::ExprKind::SubscriptOrGeneric:
                {
                    const auto* Sub = ast::cast<ast::SubscriptOrGenericExpr>(Expr);
                    traceDefaultArgAst(Session, Visited, Worklist, Sub->Target, DefScope, OwnerMod);
                    for (const auto& Arg : Sub->Args)
                    {
                        traceDefaultArgAst(Session, Visited, Worklist, Arg.Value, DefScope, OwnerMod);
                    }
                    return;
                }
            case ast::ExprKind::If:
                {
                    const auto* If = ast::cast<ast::IfExpr>(Expr);
                    traceDefaultArgAst(Session, Visited, Worklist, If->Condition, DefScope, OwnerMod);
                    traceDefaultArgAst(Session, Visited, Worklist, If->ThenExpr, DefScope, OwnerMod);
                    for (const auto& Elif : If->ElifBranches)
                    {
                        traceDefaultArgAst(Session, Visited, Worklist, Elif.Condition, DefScope, OwnerMod);
                        traceDefaultArgAst(Session, Visited, Worklist, Elif.ThenExpr, DefScope, OwnerMod);
                    }
                    traceDefaultArgAst(Session, Visited, Worklist, If->ElseExpr, DefScope, OwnerMod);
                    return;
                }
            case ast::ExprKind::Comptime:
                traceDefaultArgAst(Session, Visited, Worklist, ast::cast<ast::ComptimeExpr>(Expr)->Inner, DefScope, OwnerMod);
                return;
            case ast::ExprKind::Tuple:
                for (const auto& Elem : ast::cast<ast::TupleExpr>(Expr)->Elements)
                {
                    traceDefaultArgAst(Session, Visited, Worklist, Elem.Value, DefScope, OwnerMod);
                }
                return;
            case ast::ExprKind::ArrayLiteral:
                for (const auto& Elem : ast::cast<ast::ArrayLiteralExpr>(Expr)->Elements)
                {
                    traceDefaultArgAst(Session, Visited, Worklist, Elem.Value, DefScope, OwnerMod);
                }
                return;
            case ast::ExprKind::ArrayRepeat:
                {
                    const auto* Rep = ast::cast<ast::ArrayRepeatExpr>(Expr);
                    traceDefaultArgAst(Session, Visited, Worklist, Rep->Value, DefScope, OwnerMod);
                    traceDefaultArgAst(Session, Visited, Worklist, Rep->Count, DefScope, OwnerMod);
                    return;
                }
            default:
                return;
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
                        if (const SemFunctionDetail* Fn = Session.findFunctionDetail(Header.Def))
                        {
                            for (const SemParamDetail& Param : Fn->Signature.Params)
                            {
                                if (Param.DefaultAst != nullptr && Param.DefinitionScope.valid())
                                {
                                    traceDefaultArgAst(Session, Visited, Worklist, Param.DefaultAst, Param.DefinitionScope, ModId);
                                }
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
                if (Body->RootBlock)
                {
                    traceHirNodeRefs(Session, Visited, Worklist, *Body->RootBlock, CallerMod, Propagate);
                }
                for (const hir::HirCleanupScope& Scope : Body->CleanupScopes)
                {
                    for (const hir::HirCleanupAction& Act : Scope.Actions)
                    {
                        if (Act.Kind == hir::CleanupActionKind::DeferStmtBlock && Act.DeferBody)
                        {
                            traceHirNodeRefs(Session, Visited, Worklist, *Act.DeferBody, CallerMod, Propagate);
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
