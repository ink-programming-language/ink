#include "ink/sema/check/type_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/value_materializer.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/flow/flow_analyzer.h"
#include "ink/sema/query/qualification.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include <deque>
#include <unordered_map>

namespace ink::sema
{
    // Keep a flow-checked draft until the whole static-source graph is known.
    // MutableHirFuncBody releases a static draft before its builder is destroyed.
    struct TypeChecker::GlobalInitCandidate
    {
            hir::HirGlobalVar Global;
            std::size_t Reader;
            core::SourceId Source;
            core::SourceRange Span;
            std::optional<QueryGuard> Guard;
            std::optional<hir::HirBuilder> Builder;
            std::optional<hir::MutableHirFuncBody> Body;
            std::vector<std::size_t> Readers;
            std::vector<RequiredStaticSource> RequiredSources;

            GlobalInitCandidate(hir::DefId Def, std::size_t Reader, core::SourceId Source, core::SourceRange Span, const hir::MonomorphKey* Instance = nullptr)
                : Reader(Reader),
                  Source(Source),
                  Span(Span)
            {
                Global.GlobalDef = Def;
                Global.HostInstanceKey = Instance;
            }
    };

    bool TypeChecker::checkAndLowerGlobalInit(GlobalInitCandidate& Candidate, const SemDeclHeader& Header)
    {
        auto& Global = Candidate.Global;
        const auto Def = Header.Def;
        const auto* InstKey = Global.HostInstanceKey;
        const auto Source = Header.Origin.Source;
        const auto Span = Header.Origin.Span;
        const bool Cached = Candidate.Guard->enterResult() == QueryEnterResult::CacheHitCompleted;
        const auto* Detail = Cached ? Session.findVarDetail(Def, InstKey) : requireGlobalDeclType(Def, Source, Span, InstKey);
        INK_RETURN_IF(!Detail || (Detail->TypeSyntax && !Detail->Type.valid()), false);
        const auto* Attrs = Cached ? Session.findDecodedHeaderAttrs(Def) : Types.readDeclarationAttributes(Header);
        INK_RETURN_IF(!Attrs && Header.requiresAttributeDecode(), false);
        Global.Type = Detail->Type;
        Global.DirectFieldOrdinal = Detail->DirectFieldOrdinal;
        Global.IsConst = Detail->Mutability == frontend::ast::MutabilityKind::Const;
        Global.IsLinkImport = Attrs && Attrs->IsLinkImport;
        Global.IsLinkExport = Attrs && Attrs->IsLinkExport;
        Global.LinkAbi = Attrs && Attrs->HasExplicitAbi ? Attrs->ExplicitAbi : hir::AbiKind::Ink;
        Global.ExplicitAlign = Attrs ? Attrs->ExplicitAlign : 0U;
        const auto SetStorageFlags = [&]()
        {
            const auto Flags = Session.typeTable().get(Global.Type).Flags;
            Global.HasInteriorMutability = hir::hasTypeFlag(Flags, hir::TypeFlags::HasInteriorMutability);
            Global.NeedsExitDestructor = !Global.IsLinkImport && !hir::hasTypeFlag(Flags, hir::TypeFlags::HasTrivialDrop);
        };
        if (Global.IsLinkImport)
        {
            INK_RETURN_IF(!Global.Type.valid(), false);
            SetStorageFlags();
            Global.InitKind = hir::GlobalInitKind::ExternImport;
            return true;
        }
        if (Cached)
        {
            INK_RETURN_IF(!Global.Type.valid(), false);
            SetStorageFlags();
            if (const auto Value = Session.findMaterializedGlobalInit(Def, InstKey))
            {
                Global.MaterializedInit = *Value;
                return true;
            }
            Global.InitKind = hir::GlobalInitKind::DynamicRuntime;
            Global.DynamicInitBody = Session.findLoweredBody(BodyLookupKey{Def, InstKey, 0U, hir::SynthLifecycleTag::DynamicGlobalInit});
            return Global.DynamicInitBody != nullptr;
        }

        const auto* Init = Detail->DefaultExprAst;
        INK_RETURN_IF(!Init, false);
        const LintSnapshotGuard Lint(Session.lintScopes(), Header.InheritedAllowLintMask);
        const std::optional<hir::TypeId> Expected = Global.Type.valid() ? std::optional(Global.Type) : std::nullopt;
        auto& Builder = Candidate.Builder.emplace(Session.hirArena(), Session.typeTable(), originRegistrar(Session));
        hir::SemFuncSig InitSig;
        InitSig.ReturnType = Session.typeTable().builtinVoid();
        auto State = ActiveFuncState::beginFunction(Builder, hir::HirFunctionHeader{.OwnerDef = Def, .InstanceKey = InstKey, .Signature = InitSig, .InheritedAllowLintMask = Header.InheritedAllowLintMask, .Source = Source, .Span = Span, .Origin = registerDeclOrigin(Header), .SynthTag = hir::SynthLifecycleTag::DynamicGlobalInit});
        const ScopedValue ActiveGuard(Active, &State);
        const auto Scope = Builder.pushCleanupScope(State.CurrentCleanup);
        State.CurrentCleanup = Scope;
        State.RequiredSources = &Candidate.RequiredSources;
        auto Result = checkExpr(Init, Header.LexicalScope, Expected);
        Result = finalizeUntypedOrConvert(std::move(Result), Expected, Init->getSourceRange());
        INK_RETURN_IF(Result.isError() || !Result.expression() || !Result.Type.valid() || State.Unsupported, false);
        INK_RETURN_IF(!checkSliceLifetime(Result.expression(), false), false);
        INK_RETURN_IF(Result.Trap && !requireConstant(Result, Init->getSourceRange(), "global initializer"), false);
        if (!Global.Type.valid())
        {
            Global.Type = Result.Type;
            SemVarDetail Updated = *Detail;
            Updated.Type = Result.Type;
            Session.storeVarDetail(Def, std::move(Updated), InstKey);
        }
        INK_RETURN_IF(!Layouts.computeLayout(Global.Type, Source, Span), false);
        SetStorageFlags();
        // The synthetic assignment is a first initialization. Its RHS must
        // already own a value, just like the initializer of a local binding.
        const auto* Owned = initializeOwnedValue(Result, Init->getSourceRange());
        INK_RETURN_IF(!Owned, false);
        const auto* Target = Builder.buildGlobalRef(Def, InstKey, Global.Type, hir::PlaceCategory::MutablePlace, Span);
        hir::AssignmentPlan Plan;
        Plan.Init = hir::AssignmentInitKind::Direct;
        // Borrowed argument temporaries belong to the full initializer. Only
        // the completed global object is retained for process exit.
        const hir::HirStmt* Statements[] = {Builder.buildAssign(hir::AssignmentMode::FirstOrRebuildInit, Target, Owned, Result.Type, Plan, statementTemporaries(Owned), Span, std::nullopt, Result.Category)};
        Candidate.Body.emplace(Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, Span)));
        const auto Lookup = [this, Owner = State.OwnerModule](ProtocolOpKind Op, hir::TypeId Type, core::SourceId Site, core::SourceRange Range)
        {
            return queryProtocol(Op, Type, Owner, {}, Site, Range);
        };
        FlowAnalyzer Flow(Session, Lookup);
        INK_RETURN_IF(!Flow.analyzeFunction(*Candidate.Body), false);

        Candidate.Source = Source;
        Candidate.Span = Init->getSourceRange();
        if (Result.ConstValue && ValueMaterializer(Session).isTypeAdmissible(Global.Type, MaterializeTargetKind::OwnedTargetSlot, Source, Candidate.Span))
        {
            Global.MaterializedInit = *Result.ConstValue;
        }
        return true;
    }

    bool TypeChecker::checkGlobalVarInit(hir::DefId GlobalDef, hir::HirGlobalVar& OutGlobalVar, const hir::HirFuncBody*& OutDynamicInitBody, const hir::MonomorphKey* InstanceKey)
    {
        OutGlobalVar = {};
        OutDynamicInitBody = nullptr;
        const auto* Root = Session.findLoadedDeclHeader(GlobalDef);
        INK_RETURN_IF(!Root || Root->IsComptime, false);
        auto& Engine = Session.queryEngine();
        std::deque<GlobalInitCandidate> Nodes;
        std::unordered_map<InstantiatedDeclKey, std::size_t, InstantiatedDeclKeyHash> Indices;
        Nodes.emplace_back(GlobalDef, 0U, Root->Origin.Source, Root->Origin.Span, InstanceKey);
        Indices.emplace(InstantiatedDeclKey{GlobalDef, InstanceKey}, 0U);
        std::vector<std::optional<std::size_t>> Failures;
        std::vector<std::vector<std::size_t>> Readers;
        const auto Expand = [&](std::size_t Index)
        {
            auto& Node = Nodes[Index];
            auto& Global = Node.Global;
            const auto* Header = Session.findLoadedDeclHeader(Global.GlobalDef);
            INK_RETURN_IF(!Header, false);
            const auto Key = QueryKey::makeDecl(QueryKind::GlobalInitValue, Global.GlobalDef, Global.HostInstanceKey);
            const auto& Guard = Node.Guard.emplace(Engine, Key, Node.Source, Node.Span, Index == 0U ? nullptr : &*Nodes[Node.Reader].Guard);
            INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered && Guard.enterResult() != QueryEnterResult::CacheHitCompleted, false);
            INK_RETURN_IF(!checkAndLowerGlobalInit(Node, *Header), false);
            Failures.emplace_back();
            const auto AddSource = [&](hir::DefId Def, const hir::MonomorphKey* Host, core::SourceId Source, core::SourceRange Span)
            {
                const auto [It, Added] = Indices.emplace(InstantiatedDeclKey{Def, Host}, Nodes.size());
                if (Added)
                {
                    Nodes.emplace_back(Def, Index, Source, Span, Host);
                }
                else
                {
                    Engine.recordDependency(QueryKey::makeDecl(QueryKind::GlobalInitValue, Def, Host), Source, Span);
                }
                auto& Incoming = Nodes[It->second].Readers;
                if (Incoming.empty() || Incoming.back() != Index)
                {
                    Incoming.push_back(Index);
                }
            };
            for (const auto& Required : Node.RequiredSources)
            {
                AddSource(Required.Def, nullptr, Required.Source, Required.Span);
            }
            if (!Global.MaterializedInit.valid())
            {
                Failures[Index] = Index;
                return true;
            }
            INK_RETURN_IF(Guard.enterResult() == QueryEnterResult::CacheHitCompleted, true);
            // An address relocation depends only on the declaration. Only a
            // nonempty slice also needs a proof about its backing initializer.
            std::vector<const ComptimeValue*> Values{&Session.constValPool().get(Global.MaterializedInit)};
            while (!Values.empty())
            {
                const auto& Value = *Values.back();
                Values.pop_back();
                const auto& Type = Session.typeTable().get(Value.Type);
                if (Value.Kind == ComptimeValueKind::StaticGlobalAddr && !Type.IsConstQual)
                {
                    Failures[Index] = Index;
                }
                if (Value.Kind == ComptimeValueKind::StaticGlobalSlice && Value.globalSliceValue().Length)
                {
                    const auto Slice = Value.globalSliceValue();
                    const auto* Base = Session.readGlobalDeclType(Slice.GlobalDef, Node.Source, Node.Span, Slice.HostInstance);
                    INK_RETURN_IF(!Base || !Base->Type.valid(), false);
                    // The snapshot query recursively validates a comptime
                    // source. It has no runtime initializer body to classify.
                    if (const auto* BaseHeader = Session.findLoadedDeclHeader(Slice.GlobalDef); BaseHeader && BaseHeader->IsComptime)
                    {
                        continue;
                    }
                    if (!Type.IsConstQual || Base->Mutability != frontend::ast::MutabilityKind::Const || hir::hasTypeFlag(Session.typeTable().get(Base->Type).Flags, hir::TypeFlags::HasInteriorMutability))
                    {
                        Failures[Index] = Index;
                        continue;
                    }
                    AddSource(Slice.GlobalDef, Slice.HostInstance, Node.Source, Node.Span);
                }
                for (const auto& Element : Value.Elements)
                {
                    Values.push_back(&Element);
                }
            }
            return true;
        };

        bool Ok = true;
        for (std::size_t I = 0; I < Nodes.size(); ++I)
        {
            if (Session.options().Cancel.isCancelled() || !Expand(I))
            {
                Ok = false;
                break;
            }
        }
        if (Ok)
        {
            Readers.reserve(Nodes.size());
            for (auto& Node : Nodes)
            {
                Readers.push_back(std::move(Node.Readers));
            }
            solveQualification(Readers, Failures);
            // A normal conversion may fall back to runtime initialization.
            // Explicit materialization must instead reject a dynamic backing
            // object, before publishing any of the pending graph's results.
            for (const auto& Node : Nodes)
            {
                for (const auto& Required : Node.RequiredSources)
                {
                    if (Failures[Indices.find({Required.Def, nullptr})->second])
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaMaterializeNonStaticBorrow>(Required.Source, Required.Span);
                        Ok = false;
                    }
                }
            }
        }

        const auto IsStaticSource = [&](hir::DefId Def, const hir::MonomorphKey* Host)
        {
            const auto It = Indices.find({Def, Host});
            return It != Indices.end() && !Failures[It->second];
        };
        ValueMaterializer Materializer(Session, IsStaticSource);
        // Guards are stack-owned transactions. Unwind in strict reverse order,
        // even after a failure or cancellation, publishing only solved results.
        for (std::size_t I = Nodes.size(); I-- > 0U;)
        {
            auto& Node = Nodes[I];
            auto& Global = Node.Global;
            if (!Node.Guard || Node.Guard->enterResult() != QueryEnterResult::Entered)
            {
                continue;
            }
            if (Ok && !Global.IsLinkImport && !Session.options().Cancel.isCancelled())
            {
                if (Failures[I])
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(Global.GlobalDef);
                    const auto IsAuxiliary = [&]()
                    {
                        const auto* Plan = Session.instanceOutputRegistry().findPlan(Global.HostInstanceKey);
                        INK_RETURN_IF(!Plan || !Hdr, false);
                        for (auto Scope = Hdr->LexicalScope; Scope.valid(); Scope = Session.nameResolver().scope(Scope).Parent)
                        {
                            INK_RETURN_IF(Scope == Plan->AuxiliaryScope, true);
                        }
                        return false;
                    };
                    if (Global.HostInstanceKey && !IsAuxiliary())
                    {
                        const std::string_view FName = Hdr && Hdr->Name != core::NAME_None ? core::NamePool::instance().text(Hdr->Name) : "<static>";
                        const auto OwnerTy = Hdr && Hdr->OwnerDef.valid() ? Session.typeTable().findNominal(Hdr->OwnerDef, Global.HostInstanceKey) : std::nullopt;
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaGenericStaticFieldNotStaticInit>(Node.Source, Node.Span, FName, OwnerTy ? formatTypeName(Session, *OwnerTy) : std::string("<generic>"));
                        Ok = false;
                    }
                    else
                    {
                        Global.InitKind = hir::GlobalInitKind::DynamicRuntime;
                        Global.MaterializedInit = {};
                        Global.DynamicInitBody = Node.Builder->finalizeAfterFlow(std::move(*Node.Body));
                        Session.registerLoweredBody(BodyLookupKey{Global.GlobalDef, Global.HostInstanceKey, 0U, hir::SynthLifecycleTag::DynamicGlobalInit}, Global.DynamicInitBody);
                    }
                }
                else
                {
                    const auto& Value = Session.constValPool().get(Global.MaterializedInit);
                    const auto Runtime = Materializer.materializeToRuntimeConst(Value, Global.Type, MaterializeTargetKind::OwnedTargetSlot, Node.Source, Node.Span);
                    if (Runtime)
                    {
                        Global.MaterializedInit = *Runtime;
                        Session.registerMaterializedGlobalInit(Global.GlobalDef, Global.HostInstanceKey, *Runtime);
                    }
                    else
                    {
                        Ok = false;
                    }
                }
            }
            Ok = Node.Guard->finish(Ok ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed && Ok;
        }
        INK_RETURN_IF(!Ok, false);
        OutGlobalVar = Nodes.front().Global;
        OutDynamicInitBody = OutGlobalVar.DynamicInitBody;
        return true;
    }
} // namespace ink::sema
