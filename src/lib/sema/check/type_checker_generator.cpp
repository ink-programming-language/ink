#include "ink/sema/check/type_checker.h"

#include "ink/sema/types/coroutine_handle.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/flow/flow_analyzer.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "iteration_methods.h"
#include "type_checker_diagnostics.h"

#include <array>

namespace ink::sema
{
    CheckedExprResult TypeChecker::buildGeneratorNextCall(const hir::HirExpr* Receiver, core::SourceRange Span)
    {
        auto& Table = Session.typeTable();
        const auto Error = CheckedExprResult::error(Table.builtinError());
        INK_RETURN_IF(!Receiver || !Table.isGeneratorInstance(Receiver->type(), hir::GeneratorKind::Async) || Receiver->category() != hir::PlaceCategory::MutablePlace, errorExpr<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Span, "next requires a writable asynchronous generator"));
        INK_RETURN_IF(Receiver->isUnalignedPacked(), errorExpr<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Span, "next", "the receiver requires natural alignment"));
        const auto Generator = Receiver->type();
        const auto& Items = Session.wellKnownItems();
        const auto Next = Items.tryGet(WellKnownItemKind::AsyncGeneratorNext);
        const auto OptionalDef = Items.tryGet(WellKnownItemKind::OptionalType);
        const auto TaskDef = Items.tryGet(WellKnownItemKind::TaskType);
        const auto TaskCtor = Items.tryGet(WellKnownItemKind::TaskCtor);
        INK_RETURN_IF(!Next, errorExpr<core::DiagnosticKind::SemaBootstrapItemMissing>(Span, "AsyncGenerator.next", core::IterModulePath));
        INK_RETURN_IF(!OptionalDef, errorExpr<core::DiagnosticKind::SemaBootstrapItemMissing>(Span, "optional", core::BuiltinModulePath));
        INK_RETURN_IF(!TaskDef || !TaskCtor, errorExpr<core::DiagnosticKind::SemaBootstrapItemMissing>(Span, "Task.__construct__", core::TaskModulePath));
        const auto Invalid = [&](std::string_view Reason)
        {
            return errorExpr<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Span, formatTypeName(Session, Generator), Reason);
        };
        const auto* Header = Session.findLoadedDeclHeader(*Next);
        const auto* Key = Table.get(Generator).InstanceKey;
        INK_RETURN_IF(!Header || Header->OwnerDef != Table.get(Generator).NominalDef || Header->Kind != SemDeclKind::Method || Header->Visibility != frontend::ast::VisibilityKind::Public || Header->IsStatic || Header->IsAsync || Header->IsGenerator || core::NamePool::instance().text(Header->Name) != "next", Invalid("expected a public instance method next(&self)"));
        INK_RETURN_IF(!Key || Key->CanonicalArgs.size() != 1U || !Key->CanonicalArgs.front().isType(), Invalid("missing generator item type"));
        const auto* OptionalKey = Session.internMonomorphKey({.TemplateDef = *OptionalDef, .CanonicalArgs = Key->CanonicalArgs});
        std::optional<hir::TypeId> Optional = Table.findNominal(*OptionalDef, OptionalKey);
        const auto Source = Active->Source;
        if (!Optional && Instantiator != nullptr)
        {
            if (auto Inst = Instantiator->instantiateNominalType(*OptionalDef, *OptionalKey, Active->OwnerModule, Source, Span); Inst.has_value() && Inst->valid() && *Inst != Table.builtinError())
            {
                Optional = *Inst;
            }
        }
        INK_RETURN_IF(!Optional, Invalid("missing optional instance for the yielded type"));
        const auto Task = instantiateCoroutineHandle(Session, *TaskDef, *Optional);
        const auto ReceiverType = Table.internReference(Generator, hir::Qualifier::Mut);
        INK_RETURN_IF(!Layouts.computeLayout(ReceiverType, Source, Span) || !Layouts.computeLayout(*Optional, Source, Span) || !Layouts.computeLayout(Task, Source, Span), Error);
        auto& Engine = Session.queryEngine();
        {
            QueryGuard Signature(Engine, QueryKey::makeDecl(QueryKind::DeclSignature, *Next, Key), Source, Span);
            if (Signature.enterResult() == QueryEnterResult::Entered)
            {
                SemFunctionDetail Detail;
                Detail.HasBody = true;
                Detail.Signature.HasReceiver = true;
                Detail.Signature.ReceiverIsMutRef = true;
                auto& Sig = Detail.Signature.CanonicalSig;
                Sig.ReceiverType = ReceiverType;
                Sig.ReturnType = Task;
                Session.storeFunctionDetail(*Next, std::move(Detail), Key);
                INK_RETURN_IF(Signature.finish(QueryOutcome::Success) != QueryStatus::Completed, Error);
            }
            else
            {
                INK_RETURN_IF(Signature.enterResult() != QueryEnterResult::CacheHitCompleted, Error);
            }
        }
        const auto* Detail = Session.readFunctionSignature(*Next, Source, Span, Key);
        INK_RETURN_IF(!Detail || !Detail->Signature.ReceiverIsMutRef || !Detail->Signature.CanonicalSig.Params.empty() || Detail->Signature.CanonicalSig.ReceiverType != ReceiverType || Detail->Signature.CanonicalSig.ReturnType != Task, Invalid("expected next(&self) -> Task[optional[T]]"));
        QueryGuard Body(Engine, QueryKey::makeBody({*Next, Key}), Source, Span);
        if (Body.enterResult() == QueryEnterResult::Entered)
        {
            Engine.recordDependency(QueryKey::makeDecl(QueryKind::DeclSignature, *Next, Key), Source, Span);
            const auto Methods = findIterationMethods(Session, *Optional, Source, Span);
            INK_RETURN_IF(!Methods.Empty.valid() || !Methods.Value.valid(), Invalid("expected public optional() and optional(item: T) constructors"));
            for (const auto OptMethod : {Methods.Empty, Methods.Value})
            {
                if (OptMethod.InstanceKey != nullptr)
                {
                    if (const auto* OptHdr = Session.findLoadedDeclHeader(OptMethod.MethodDef); OptHdr != nullptr && !OptHdr->IsSynthesized)
                    {
                        static_cast<void>(Types.resolveFuncSignature(OptMethod.MethodDef, OptMethod.InstanceKey));
                        enqueueIfInstantiated(OptMethod.MethodDef, OptMethod.InstanceKey, Span);
                    }
                }
            }
            const hir::ResolvedMethodRef Wrap{*TaskCtor, Table.get(Task).InstanceKey};
            INK_RETURN_IF(!ensureCoroutineConstructor(Wrap, Task, *Header), Error);
            // This is an ordinary method. Only its result expression creates
            // the task adapter, and no await is performed in this body.
            hir::HirBuilder Builder(Session.hirArena(), Table, originRegistrar(Session));
            const auto MethodSpan = Header->Origin.Span;
            const auto Params = Builder.beginFunction({.OwnerDef = *Next, .InstanceKey = Key, .Signature = Detail->Signature.CanonicalSig, .Source = Header->Origin.Source, .Span = MethodSpan, .Origin = registerDeclOrigin(*Header)});
            const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ReceiverSelf, .Type = ReceiverType, .BindingKind = hir::SlotBindingKind::Reference, .Span = MethodSpan, .DeclarationScope = Params});
            const auto Block = Builder.pushCleanupScope(Params);
            const auto* Adapter = Builder.buildGeneratorNext(Slot, Wrap, Methods.Empty, Methods.Value, Task, MethodSpan);
            const std::array Statements{Builder.buildReturn(Block, Adapter, {}, MethodSpan)};
            auto Mutable = Builder.sealBeforeFlow(Builder.buildBlock(Block, Statements, MethodSpan));
            FlowAnalyzer Flow(Session);
            INK_RETURN_IF(!Flow.analyzeFunction(Mutable), Error);
            Session.registerLoweredBody(BodyLookupKey{*Next, Key}, Builder.finalizeAfterFlow(std::move(Mutable)));
            INK_RETURN_IF(Body.finish(QueryOutcome::Success) != QueryStatus::Completed, Error);
        }
        else
        {
            INK_RETURN_IF(Body.enterResult() != QueryEnterResult::CacheHitCompleted, Error);
        }
        hir::HirCallDesc Desc;
        Desc.Target = hir::HirDirectCallTarget{*Next, Key, Active->Builder->buildBindRef(Receiver, hir::Qualifier::Mut, ReceiverType, Span)};
        Desc.ResultType = Task;
        Desc.Span = Span;
        return callResult(Desc);
    }
} // namespace ink::sema
