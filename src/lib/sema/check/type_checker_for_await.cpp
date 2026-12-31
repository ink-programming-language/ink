#include "ink/sema/check/type_checker.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/types/type_resolver.h"
#include "iteration_methods.h"

#include <array>
#include <ranges>
#include <vector>

namespace ink::sema
{
    const hir::HirStmt* TypeChecker::lowerForAwaitStmt(const frontend::ast::ForStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        namespace ast = frontend::ast;
        auto& Builder = *Active->Builder;
        auto& Table = Session.typeTable();
        auto& Diagnostics = Session.diagEmitter();
        const auto AwaitSpan = Stmt.Await->Span;
        const auto Span = Stmt.getSourceRange();
        const auto* Header = Stmt.Header.forIn();
        if (Active->InDeferBody || Active->IsComptimeOnly || !Active->Coroutine || !Active->Coroutine->isAsync())
        {
            Diagnostics.reportError<core::DiagnosticKind::SemaInvalidAwaitContext>(Active->Source, AwaitSpan, Active->InDeferBody ? "a deferred cleanup" : Active->IsComptimeOnly ? "compile-time evaluation"
                                                                                                                                                                                  : "a synchronous context");
            return nullptr;
        }
        if (!Header || !Header->Target || Header->BindingMode == ast::ForInBindingMode::Ref || Header->BindingMode == ast::ForInBindingMode::ConstRef)
        {
            Diagnostics.reportError<core::DiagnosticKind::SemaInvalidForAwaitBinding>(Active->Source, Header ? Header->Span : Span, "expected a value binding or tuple destructuring");
            return nullptr;
        }
        std::optional<hir::TypeId> Expected;
        if (Header->Type)
        {
            Expected = Types.resolveTypeNode(Header->Type, CurrentScope, Active->CurrentHygiene, TypePositionKind::ForInBinding, Active->InstanceKey, Active->IsComptimeOnly);
            INK_RETURN_IF(*Expected == Table.builtinError(), nullptr);
            if (Table.get(*Expected).Kind == hir::SemTypeKind::Reference)
            {
                Diagnostics.reportError<core::DiagnosticKind::SemaInvalidForAwaitBinding>(Active->Source, Header->Type->getSourceRange(), "a reference cannot own the yielded item");
                return nullptr;
            }
        }
        const auto Outer = Builder.pushCleanupScope(CurrentCleanup);
        const ScopedValue OuterGuard(Active->CurrentCleanup, Outer);
        const auto Source = checkExpr(Header->Iterable, CurrentScope);
        INK_RETURN_IF(Source.isError(), nullptr);
        const auto SourceSpan = Header->Iterable->getSourceRange();
        if (!Source.expression() || !Table.isGeneratorInstance(Source.Type, hir::GeneratorKind::Async) || Source.Category != hir::PlaceCategory::Rvalue)
        {
            Diagnostics.reportError<core::DiagnosticKind::SemaInvalidForAwaitSource>(Active->Source, SourceSpan, Source.Category == hir::PlaceCategory::Rvalue ? "expected an asynchronous generator, without implicit await" : "use move to transfer a named generator");
            return nullptr;
        }

        // Keep the source temporaries beneath the generator, so an early
        // return and cancellation have the same destruction order as exhaustion.
        const auto Temporaries = statementTemporaries(Source.expression());
        for (const auto& Temp : std::views::reverse(Temporaries))
        {
            const auto Kind = !Temp.PartialMoveExclusions.empty() ? hir::CleanupActionKind::DropSlotWithPartialExclusion : Temp.ConditionFlag.valid() ? hir::CleanupActionKind::DropSlotIfFlagged
                                                                                                                                                      : hir::CleanupActionKind::DropSlotUnconditional;
            Builder.registerCleanupAction(Outer, {.Kind = Kind, .TargetSlot = Temp.Slot, .ConditionFlag = Temp.ConditionFlag, .PartialMoveExclusions = Temp.PartialMoveExclusions, .Source = Active->Source, .Span = SourceSpan, .Origin = Builder.currentOrigin()});
        }
        const auto Generator = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = Source.Type, .Mutability = hir::Qualifier::Mut, .Span = SourceSpan, .DeclarationScope = Outer});
        registerSlotDrop(Generator, Source.Type, Outer, SourceSpan);
        const auto* Init = Builder.buildSlotInit(Generator, Source.expression(), {}, SourceSpan);

        const auto LoopId = Active->NextTargetId++;
        INK_RETURN_IF(!pushLabelTarget(LabelTargetKind::RuntimeLoop, LoopId, Outer, LoopId, Outer, Label, Span), nullptr);
        const ScopedLabelFrame LabelGuard(Active->Labels);
        const auto Iteration = Builder.pushCleanupScope(Outer, hir::CleanupScopeFlags::LoopBody);
        const ScopedValue IterationGuard(Active->CurrentCleanup, Iteration);
        const auto BindingScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
        const auto Fetch = Builder.pushCleanupScope(Iteration);
        const auto Next = buildGeneratorNextCall(Builder.buildSlotRef(Generator, Source.Type, hir::PlaceCategory::MutablePlace, AwaitSpan), AwaitSpan);
        INK_RETURN_IF(Next.isError(), nullptr);
        const auto Optional = Table.get(Next.Type).InstanceKey->CanonicalArgs.front().typeArg();
        const auto ItemType = Table.get(Optional).InstanceKey->CanonicalArgs.front().typeArg();
        const auto Methods = findIterationMethods(Session, Optional, Active->Source, AwaitSpan);
        if (!Methods.HasValue.valid() || !Methods.Take.valid())
        {
            Diagnostics.reportError<core::DiagnosticKind::SemaBootstrapLayoutMismatch>(Active->Source, AwaitSpan, "optional", "expected hasValue(&const self) -> bool and take(&self) -> T");
            return nullptr;
        }
        for (const auto OptMethod : {Methods.HasValue, Methods.Take})
        {
            if (OptMethod.InstanceKey != nullptr)
            {
                if (const auto* OptHdr = Session.findLoadedDeclHeader(OptMethod.MethodDef); OptHdr != nullptr && !OptHdr->IsSynthesized)
                {
                    static_cast<void>(Types.resolveFuncSignature(OptMethod.MethodDef, OptMethod.InstanceKey));
                    enqueueIfInstantiated(OptMethod.MethodDef, OptMethod.InstanceKey, AwaitSpan);
                }
            }
        }
        const auto TaskSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::AwaitTask, .Type = Next.Type, .Span = AwaitSpan, .DeclarationScope = Fetch});
        Builder.allocateDropFlagForSlot(TaskSlot);
        const auto* Await = Builder.buildAwait(Next.expression(), TaskSlot, Optional, hir::PlaceCategory::Rvalue, AwaitSpan);
        const auto Result = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = Optional, .Mutability = hir::Qualifier::Mut, .Span = AwaitSpan, .DeclarationScope = Fetch});
        registerSlotDrop(Result, Optional, Fetch, AwaitSpan);
        std::vector<const hir::HirStmt*> FetchStatements;
        FetchStatements.push_back(Builder.buildSlotInit(Result, Await, {}, AwaitSpan));
        const auto Invoke = [&](hir::ResolvedMethodRef Method, hir::TypeId Return, hir::Qualifier Access)
        {
            const auto* Place = Builder.buildSlotRef(Result, Optional, hir::PlaceCategory::MutablePlace, AwaitSpan);
            const auto* Receiver = Builder.buildBindRef(Place, Access, Table.internReference(Optional, Access), AwaitSpan);
            hir::HirCallDesc Call;
            Call.Target = hir::HirDirectCallTarget{Method.MethodDef, Method.InstanceKey, Receiver};
            Call.ResultType = Return;
            Call.Span = AwaitSpan;
            return callResult(Call);
        };
        const auto HasValue = Invoke(Methods.HasValue, Table.builtinBool(), hir::Qualifier::Const);
        const auto* Empty = Builder.buildUnaryArith(hir::HirUnaryOpKind::LogicalNot, HasValue.expression(), Table.builtinBool(), AwaitSpan);
        const auto Exit = Builder.pushCleanupScope(Fetch);
        const std::array Break{Builder.buildJump(hir::JumpKind::Break, Exit, Outer, LoopId, AwaitSpan)};
        FetchStatements.push_back(Builder.buildIf(Empty, {}, Builder.buildBlock(Exit, Break, AwaitSpan), nullptr, AwaitSpan));

        // Fetch owns the optional, the enclosing iteration owns the binding.
        // This ends the optional lifetime before entering the user block.
        auto Item = Invoke(Methods.Take, ItemType, hir::Qualifier::Mut);
        const auto Mode = Header->BindingMode == ast::ForInBindingMode::Var ? ast::MutabilityKind::Var : ast::MutabilityKind::Const;
        const ast::VarBinding Binding{.Target = Header->Target, .Type = Header->Type, .Span = Header->Span};
        const ast::VarDecl Decl(ast::DeclSlotKind::Local, nullptr, Mode, {&Binding, 1U}, *Stmt.Await, Header->Span);
        const auto Order = ++Session.nameResolver().scope(BindingScope).CurrentOrder;
        if (Header->Target->isTuple())
        {
            const ScopedValue FetchGuard(Active->CurrentCleanup, Fetch);
            INK_RETURN_IF(!checkTupleBinding(Decl, Binding, BindingScope, Iteration, Order, FetchStatements, &Item), nullptr);
        }
        else
        {
            const auto* Name = Header->Target->name();
            if (Expected && Table.get(*Expected).Kind == hir::SemTypeKind::Slice && Table.get(ItemType).Kind == hir::SemTypeKind::Array)
            {
                const auto Host = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = ItemType, .Mutability = hir::Qualifier::Mut, .Span = Header->Span, .DeclarationScope = Iteration});
                registerSlotDrop(Host, ItemType, Iteration, Header->Span);
                FetchStatements.push_back(Builder.buildSlotInit(Host, Item.expression(), {}, Header->Span));
                Item.Category = hir::PlaceCategory::MutablePlace;
                Item.Payload = Builder.buildSlotRef(Host, ItemType, Item.Category, Header->Span);
            }
            Item = finalizeUntypedOrConvert(std::move(Item), Expected, Header->Span);
            INK_RETURN_IF(Item.isError() || !Item.expression(), nullptr);
            INK_RETURN_IF(!publishLocal(Decl, BindingScope, Iteration, Order, Name->identifier(), Header->Span, Name->Span, Item.Type, Item.expression(), true, std::nullopt, FetchStatements), nullptr);
        }
        const auto* UserBody = checkBlockStmt(Stmt.Body, BindingScope, Iteration, true);
        INK_RETURN_IF(!UserBody, nullptr);
        const std::array<const hir::HirStmt*, 2> Body{Builder.buildBlock(Fetch, FetchStatements, Header->Span), UserBody};
        const auto True = Session.constValPool().intern(ComptimeValue::makeBool(Table.builtinBool(), true));
        const auto* Condition = Builder.buildConstVal(True, Table.builtinBool(), hir::PlaceCategory::Rvalue, AwaitSpan);
        const auto* Loop = Builder.buildWhile(Outer, Condition, {}, true, Builder.buildBlock(Iteration, Body, Span), LoopId, Span);
        return Builder.buildBlock(Outer, std::array{Init, Loop}, Span);
    }
} // namespace ink::sema
