#include "ink/sema/check/type_checker.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/flow/flow_analyzer.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "type_checker_diagnostics.h"

#include <array>
#include <vector>

namespace ink::sema
{
    bool TypeChecker::ensureCoroutineConstructor(hir::ResolvedMethodRef Ctor, hir::TypeId Handle, const SemDeclHeader& Origin)
    {
        const auto* Header = Session.findLoadedDeclHeader(Ctor.MethodDef);
        const auto* Shape = Session.layoutTable().findNominalInfo(Handle);
        auto& Table = Session.typeTable();
        const auto Source = Origin.Origin.Source;
        const auto Span = Origin.Origin.Span;
        const auto Invalid = [&]()
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Source, Span, formatTypeName(Session, Handle), "expected a private constructor for the frame and dispatch pointers");
            return false;
        };
        INK_RETURN_IF(!Header || Header->Kind != SemDeclKind::Constructor || Header->OwnerDef != Table.get(Handle).NominalDef || Header->Visibility != frontend::ast::VisibilityKind::Private || !Shape || Shape->Fields.size() != 2U, Invalid());
        const auto Byte = Table.builtinInt(8U, hir::Signedness::Unsigned);
        INK_RETURN_IF(Shape->Fields[0].FieldType != Table.internPointer(Byte, hir::Qualifier::Mut) || Shape->Fields[1].FieldType != Table.internPointer(Byte, hir::Qualifier::Const), Invalid());
        const auto* Drop = Shape->LayerDeinit.valid() ? Session.findLoadedDeclHeader(Shape->LayerDeinit.MethodDef) : nullptr;
        INK_RETURN_IF(!Drop || Drop->Kind != SemDeclKind::DeinitMethod || Drop->OwnerDef != Header->OwnerDef || Shape->LayerDeinit.InstanceKey != Ctor.InstanceKey, Invalid());
        const auto* OwnerHdr = Session.findLoadedDeclHeader(Table.get(Handle).NominalDef);
        const bool HasRealTemplate = OwnerHdr != nullptr && OwnerHdr->IsTemplate && (OwnerHdr->AstDecl != nullptr || Session.getSourceModule(ModuleId{OwnerHdr->Def.ModuleIndex}) == nullptr || Session.findTemplateSkeleton(OwnerHdr->Def) != nullptr);
        if (HasRealTemplate && Instantiator != nullptr && Ctor.InstanceKey != nullptr)
        {
            const ModuleId ReqMod = Active != nullptr ? Active->OwnerModule : ModuleId{Ctor.MethodDef.ModuleIndex};
            auto CtorSig = Instantiator->instantiateFunctionSignature(Ctor.MethodDef, *Ctor.InstanceKey, ReqMod, Source, Span, false);
            INK_RETURN_IF(!CtorSig.has_value() || *CtorSig == nullptr, false);
            auto DropSig = Instantiator->instantiateFunctionSignature(Shape->LayerDeinit.MethodDef, *Shape->LayerDeinit.InstanceKey, ReqMod, Source, Span, false);
            INK_RETURN_IF(!DropSig.has_value() || *DropSig == nullptr, false);
            if (EnqueueInstantiation && !Session.diagEmitter().inSfinaeTrap())
            {
                EnqueueInstantiation(Ctor.MethodDef, Ctor.InstanceKey, Source, Span);
                EnqueueInstantiation(Shape->LayerDeinit.MethodDef, Shape->LayerDeinit.InstanceKey, Source, Span);
            }
            return true;
        }
        auto& Engine = Session.queryEngine();
        const auto BuildMethod = [&](hir::ResolvedMethodRef Method, bool Deinit)
        {
            const auto SignatureKey = QueryKey::makeDecl(QueryKind::DeclSignature, Method.MethodDef, Method.InstanceKey);
            {
                QueryGuard Signature(Engine, SignatureKey, Source, Span);
                if (Signature.enterResult() == QueryEnterResult::Entered)
                {
                    SemFunctionDetail Detail;
                    Detail.HasBody = true;
                    Detail.Signature.HasReceiver = true;
                    Detail.Signature.ReceiverIsMutRef = true;
                    auto& Sig = Detail.Signature.CanonicalSig;
                    Sig.ReceiverType = Table.internReference(Handle, hir::Qualifier::Mut);
                    Sig.ReturnType = Table.builtinVoid();
                    INK_RETURN_IF(!Layouts.computeLayout(Sig.ReceiverType, Source, Span), false);
                    std::array<hir::SemFuncParam, 2> Params;
                    for (std::size_t I = 0; !Deinit && I < Params.size(); ++I)
                    {
                        const auto& Field = Shape->Fields[I];
                        Params[I].Type = Field.FieldType;
                        Detail.Signature.Params.push_back({.Name = Field.Name, .Type = Field.FieldType, .Span = Span});
                    }
                    if (!Deinit)
                    {
                        Sig.Params = Params;
                    }
                    Session.storeFunctionDetail(Method.MethodDef, std::move(Detail), Method.InstanceKey);
                    INK_RETURN_IF(Signature.finish(QueryOutcome::Success) != QueryStatus::Completed, false);
                }
                else
                {
                    INK_RETURN_IF(Signature.enterResult() != QueryEnterResult::CacheHitCompleted, false);
                }
            }
            QueryGuard Body(Engine, QueryKey::makeBody({Method.MethodDef, Method.InstanceKey}), Source, Span);
            INK_RETURN_IF(Body.enterResult() != QueryEnterResult::Entered, Body.enterResult() == QueryEnterResult::CacheHitCompleted);
            const auto* Detail = Session.readFunctionSignature(Method.MethodDef, Source, Span, Method.InstanceKey);
            INK_RETURN_IF(!Detail, false);
            const auto& Signature = Detail->Signature.CanonicalSig;
            hir::HirBuilder Builder(Session.hirArena(), Table, originRegistrar(Session));
            const auto Params = Builder.beginFunction({.OwnerDef = Method.MethodDef, .InstanceKey = Method.InstanceKey, .Signature = Signature, .Source = Source, .Span = Span, .Origin = registerDeclOrigin(Origin)});
            const auto Receiver = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ReceiverSelf, .Type = Signature.ReceiverType, .BindingKind = hir::SlotBindingKind::Reference, .Span = Span, .DeclarationScope = Params});
            const auto Block = Builder.pushCleanupScope(Params);
            const auto* Self = Builder.buildDeref(Builder.buildSlotRef(Receiver, Signature.ReceiverType, hir::PlaceCategory::ConstPlace, Span), Handle, hir::PlaceCategory::MutablePlace, Span);
            std::vector<const hir::HirStmt*> Statements;
            if (Deinit)
            {
                // Both C dispatch tables have the same two-pointer prefix. The
                // frame remains opaque, only its owner's destroy entry may free it.
                const auto FrameType = Shape->Fields[0].FieldType;
                const auto DispatchType = Shape->Fields[1].FieldType;
                const std::array DestroyParams = {hir::SemFuncParam{FrameType}};
                const auto DestroyType = Table.internFunc({.Abi = hir::AbiKind::C, .Spelling = frontend::ast::FuncTypeSpelling::FuncPtr, .Params = DestroyParams, .ReturnType = Table.builtinVoid()});
                const auto Prefix = Table.internTuple(std::array{DispatchType, DestroyType});
                const auto PrefixPtr = Table.internPointer(Prefix, hir::Qualifier::Const);
                INK_RETURN_IF(!Layouts.computeLayout(Prefix, Source, Span) || !Layouts.computeLayout(PrefixPtr, Source, Span), false);
                const auto* Frame = Builder.buildFieldAccess(Self, 0U, FrameType, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Span);
                const auto* Dispatch = Builder.buildFieldAccess(Self, 1U, DispatchType, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Span);
                const auto* Address = Builder.buildCast(hir::HirCastKind::PtrBitCast, Dispatch, PrefixPtr, Span);
                const auto* Entries = Builder.buildDeref(Address, Prefix, hir::PlaceCategory::ConstPlace, Span);
                const auto* Destroy = Builder.buildTupleElement(Entries, 1U, DestroyType, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Span);
                constexpr std::uint32_t First = 0U;
                hir::HirCallDesc Call;
                Call.Target = hir::HirIndirectCallTarget{Destroy, hir::IndirectCallKind::SingleSlotFuncPtr};
                Call.OrderedEvalArgs = {&Frame, 1U};
                Call.ParamToEvalOrderMap = {&First, 1U};
                Call.ResultType = Table.builtinVoid();
                Call.Span = Span;
                Statements.push_back(Builder.buildExprStmt(Builder.buildCall(Call), {}, Span));
            }
            else
            {
                // Instantiate the two field stores of the bound private constructor.
                // They follow normal constructor flow, assignment planning and ABI.
                for (std::uint32_t I = 0; I < Shape->Fields.size(); ++I)
                {
                    const auto& Field = Shape->Fields[I];
                    const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::Param, .Name = Field.Name, .Type = Field.FieldType, .Span = Span, .DeclarationScope = Params});
                    const auto* Target = Builder.buildFieldAccess(Self, I, Field.FieldType, hir::PlaceCategory::MutablePlace, hir::PackedAccess::Aligned, Span);
                    const auto* Value = Builder.buildSlotRef(Slot, Field.FieldType, hir::PlaceCategory::ConstPlace, Span);
                    Statements.push_back(Builder.buildAssign(hir::AssignmentMode::Undetermined, Target, Value, Field.FieldType, {}, {}, Span, std::nullopt, Value->category()));
                }
            }
            auto Mutable = Builder.sealBeforeFlow(Builder.buildBlock(Block, Statements, Span));
            FlowAnalyzer Flow(Session);
            INK_RETURN_IF(!Flow.analyzeFunction(Mutable), false);
            Session.registerLoweredBody(BodyLookupKey{Method.MethodDef, Method.InstanceKey}, Builder.finalizeAfterFlow(std::move(Mutable)));
            return Body.finish(QueryOutcome::Success) == QueryStatus::Completed;
        };
        return BuildMethod(Ctor, false) && BuildMethod(Shape->LayerDeinit, true);
    }

    CheckedExprResult TypeChecker::checkAwaitExpr(const frontend::ast::AwaitExpr& Expr, ScopeId Scope)
    {
        const auto Span = Expr.Keyword.Span;
        INK_RETURN_IF(Active->InDeferBody || Active->IsComptimeOnly || !Active->Coroutine || !Active->Coroutine->isAsync(), errorExpr<core::DiagnosticKind::SemaInvalidAwaitContext>(Span, Active->InDeferBody ? "a deferred cleanup" : Active->IsComptimeOnly ? "compile-time evaluation"
                                                                                                                                                                                                                                                               : "a synchronous context"));
        const auto Operand = checkExpr(Expr.Operand, Scope);
        INK_RETURN_IF(Operand.isError(), Operand);
        const auto& Table = Session.typeTable();
        const auto ValueSpan = Expr.Operand->getSourceRange();
        INK_RETURN_IF(!Operand.expression() || !Table.isTaskInstance(Operand.Type), errorExpr<core::DiagnosticKind::SemaInvalidAwaitOperand>(ValueSpan, "expected an owned std.task.Task[T]"));
        if (Operand.Category != hir::PlaceCategory::Rvalue)
        {
            const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Operand.expression());
            return errorExpr<core::DiagnosticKind::SemaInvalidAwaitOperand>(ValueSpan, Slot ? "use move to transfer the named task" : "a borrowed task cannot be consumed");
        }
        const auto* Key = Table.get(Operand.Type).InstanceKey;
        INK_CHECK(Key && Key->CanonicalArgs.size() == 1U && Key->CanonicalArgs.front().isType());
        CheckedExprResult Result;
        Result.Type = Key->CanonicalArgs.front().typeArg();
        const auto& Item = Table.get(Result.Type);
        if (Item.Kind == hir::SemTypeKind::Reference)
        {
            Result.Type = Item.ElementType;
            Result.Category = Item.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
        }
        // A pending task is owned exclusively by this suspension point, never
        // also registered for a statement- or scope-end destructor.
        auto& Builder = *Active->Builder;
        const auto Task = Builder.allocateSlot({.Kind = hir::LocalSlotKind::AwaitTask, .Type = Operand.Type, .Span = Span, .DeclarationScope = Active->CurrentCleanup});
        Builder.allocateDropFlagForSlot(Task);
        Result.Payload = Builder.buildAwait(Operand.expression(), Task, Result.Type, Result.Category, Span);
        return Result;
    }

    const hir::HirStmt* TypeChecker::checkYieldStmt(const frontend::ast::YieldStmt& Stmt, ScopeId Scope)
    {
        if (!Stmt.Value || Active->InDeferBody || Active->IsComptimeOnly || !Active->Coroutine || !Active->Coroutine->isGenerator())
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidGeneratorStatement>(Active->Source, Stmt.Keyword.Span, "yield", !Stmt.Value ? "a value is required" : "expected a generator body outside cleanup and compile-time contexts");
            return nullptr;
        }
        const auto Expected = Active->Coroutine->ElementType;
        const auto Span = Stmt.Value->getSourceRange();
        auto Value = checkExpr(Stmt.Value, Scope, Expected, ExprUse::Argument);
        INK_RETURN_IF(Value.isError(), nullptr);
        const auto Plan = Overloads.matchArgument(Value, Expected, Active->Source, Span, true);
        const auto* Result = materializeArgument(std::move(Value), {Expected, Plan}, Span);
        INK_RETURN_IF(!Result || !checkSliceLifetime(Result, true), nullptr);
        return Active->Builder->buildYield(Result, statementTemporaries(Result), Stmt.Keyword.Span);
    }
} // namespace ink::sema
