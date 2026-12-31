#include "ink/sema/check/type_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "type_checker_diagnostics.h"

#include <array>
#include <type_traits>

namespace ink::sema
{
    CheckedExprResult TypeChecker::checkPointerMethod(const CheckedExprResult& Callee, CheckedExprResult::PointerMethod Method, const frontend::ast::CallExpr& Expr, ScopeId Scope)
    {
        using enum CheckedExprResult::PointerMethod;
        auto& Table = Session.typeTable();
        const auto Span = Expr.getSourceRange();
        const auto Name = Method == Addr ? "addr" : Method == Add ? "add"
                                                                  : "fromAddr";
        const auto Label = Method == Add ? "delta" : "addr";
        const auto FallbackToExtend = [&]() -> CheckedExprResult
        {
            const auto Err = CheckedExprResult::error(Table.builtinError());
            BoundCall Call;
            const auto FirstLayer = std::span<const hir::DefId>(Callee.FallbackLayers.front());
            const auto RestLayers = std::span<const std::vector<hir::DefId>>(Callee.FallbackLayers).subspan(1U);
            INK_RETURN_IF(!bindCallArguments(Call, Name, FirstLayer, Expr.Args, Scope, Span, Method == FromAddr ? nullptr : Callee.Receiver, nullptr, std::nullopt, true, false, RestLayers), Err);
            return callResult(Call.Desc);
        };
        if (Expr.Args.size() != (Method == Addr ? 0U : 1U))
        {
            if (!Callee.FallbackLayers.empty())
            {
                return FallbackToExtend();
            }
            return errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, Name, "incorrect argument count");
        }
        const auto Size = Table.builtinSizeInt(hir::Signedness::Unsigned);
        if (Method == Addr)
        {
            return {.Type = Size, .Payload = Active->Builder->buildCast(hir::HirCastKind::PtrToAddr, Callee.Receiver, Size, Span)};
        }
        const auto& Arg = Expr.Args.front();
        if (Arg.IsPackExpansion || (Arg.Label && Arg.Label->identifier() != core::NamePool::instance().intern(Label)))
        {
            if (!Callee.FallbackLayers.empty())
            {
                return FallbackToExtend();
            }
            return errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Arg.Span, Name, "expected a single positional or named argument");
        }
        const auto Expected = Method == Add ? Table.builtinSizeInt(hir::Signedness::Signed) : Size;
        if (!Callee.FallbackLayers.empty())
        {
            const auto ProbeArg = checkExpr(Arg.Value, Scope, std::nullopt, ExprUse::Argument);
            INK_RETURN_IF(ProbeArg.isError(), CheckedExprResult::error(Table.builtinError()));
            const auto Match = Overloads.matchArgument(ProbeArg, Expected, Active->Source, Arg.Span, false);
            if (Match.Rank == ConversionRank::Inviable)
            {
                return FallbackToExtend();
            }
        }
        auto Value = finalizeUntypedOrConvert(checkExpr(Arg.Value, Scope, Expected, ExprUse::Argument), Expected, Arg.Span);
        INK_RETURN_IF(Value.isError() || !Value.expression(), CheckedExprResult::error(Table.builtinError()));
        const auto Element = Table.get(Callee.Type).ElementType;
        if (Method == FromAddr)
        {
            INK_RETURN_IF(hir::hasTypeFlag(Table.get(Element).Flags, hir::TypeFlags::IsInterface), errorExpr<core::DiagnosticKind::SemaInvalidNewDeleteOperandType>(Span, formatTypeName(Session, Callee.Type), "fromAddr", "interface pointer cannot be constructed from raw address"));
            return {.Type = Callee.Type, .Payload = Active->Builder->buildCast(hir::HirCastKind::AddrToPtr, Value.expression(), Callee.Type, Span)};
        }
        INK_RETURN_IF(hir::hasTypeFlag(Table.get(Element).Flags, hir::TypeFlags::IsInterface), errorExpr<core::DiagnosticKind::SemaInvalidNewDeleteOperandType>(Span, formatTypeName(Session, Callee.Type), "add", "pointer arithmetic is forbidden on interface pointers"));
        INK_RETURN_IF(hir::hasTypeFlag(Table.get(Element).Flags, hir::TypeFlags::IsOpaqueFfi), errorExpr<core::DiagnosticKind::SemaOpaqueTypeByValue>(Span, formatTypeName(Session, Element), "pointer arithmetic"));
        INK_RETURN_IF(!Layouts.validateLayout(Element, Active->Source, Span), CheckedExprResult::error(Table.builtinError()));
        const std::array Args{Callee.Receiver, Value.expression()};
        constexpr std::array Map{0U, 1U};
        hir::HirCallDesc Call;
        Call.Target = hir::HirIntrinsicCallTarget{.Kind = hir::HirIntrinsicKind::PtrAdd, .TargetType = Element};
        Call.OrderedEvalArgs = Args;
        Call.ParamToEvalOrderMap = Map;
        Call.ResultType = Callee.Type;
        Call.Span = Span;
        return callResult(Call);
    }

    namespace
    {
        bool isHeapObject(const hir::SemType& T, bool Comptime)
        {
            return T.Kind != hir::SemTypeKind::Void && T.Kind != hir::SemTypeKind::Reference && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsOpaqueFfi) && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface) && (Comptime || !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsComptimeOnly));
        }
    } // namespace

    CheckedExprResult TypeChecker::buildNewResult(const NewDestination& New, const hir::ConstructPlan& Plan, std::span<const hir::HirExpr* const> Values, std::span<const std::uint32_t> Map, core::SourceRange Span)
    {
        CheckedExprResult Out;
        Out.Type = New.PointerType;
        if (New.Address && Active->Coroutine && Active->Coroutine->isAsync() && Plan.InitKind != hir::ConstructInitKind::UserConstructorCall && Plan.InitKind != hir::ConstructInitKind::UserCopyCtorCall)
        {
            bool Suspends = false;
            const auto Inspect = [&](this auto&& Self, const auto& Node) -> void
            {
                INK_RETURN_IF(Suspends);
                if constexpr (std::is_base_of_v<hir::HirExpr, std::remove_cvref_t<decltype(Node)>>)
                {
                    Suspends = hir::isa<hir::HirAwaitExpr>(&Node);
                }
                hir::forEachChild(Node, Self, Self);
            };
            for (const auto* Value : Values)
            {
                Inspect(*Value);
            }
            if (Suspends)
            {
                // Retain the evaluated address, never ownership of its storage.
                // Cancellation projects initialized fields through this slot
                // even if another argument subsequently rebinds the pointer.
                auto& Builder = *Active->Builder;
                const auto Scope = Builder.pushCleanupScope(Active->CurrentCleanup);
                const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = New.PointerType, .Span = New.Address->span(), .DeclarationScope = Scope});
                const auto* Save = Builder.buildSlotInit(Slot, New.Address, {}, New.Address->span());
                const auto* Address = Builder.buildSlotRef(Slot, New.PointerType, hir::PlaceCategory::ConstPlace, New.Address->span());
                const auto* Place = Builder.buildPlacementNew(Plan, Address, Values, Map, Out.Type, Span, New.IsDirectUnionFieldAddr);
                Out.Payload = Builder.buildStmtExpr(Builder.buildBlock(Scope, std::array{Save}, Span), Place, Span);
                return Out;
            }
        }
        Out.Payload = New.Address ? Active->Builder->buildPlacementNew(Plan, New.Address, Values, Map, Out.Type, Span, New.IsDirectUnionFieldAddr) : Active->Builder->buildHeapNew(Plan, Values, Map, Out.Type, Span);
        return Out;
    }

    CheckedExprResult TypeChecker::checkNewExpr(const frontend::ast::NewExpr& Expr, ScopeId Scope)
    {
        auto& Table = Session.typeTable();
        const auto Error = CheckedExprResult::error(Table.builtinError());
        const auto Span = Expr.getSourceRange();
        hir::TypeId Type;
        std::optional<CheckedExprResult> PrecheckedPlacement;
        if (Instantiator != nullptr && Expr.TargetType != nullptr && Expr.TargetType->getKind() == frontend::ast::TypeKind::Named)
        {
            const auto* Named = frontend::ast::cast<frontend::ast::NamedType>(Expr.TargetType);
            if (Named->Segments.size() == 1U && Named->Segments[0].Suffixes.empty() && Named->Segments[0].name() != nullptr && Named->Segments[0].name()->isIdentifier())
            {
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Scope, Named->Segments[0].name()->identifier(), Active->CurrentHygiene, Session.nameResolver().scope(Scope).CurrentOrder));
                if (Lookup && Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                {
                    Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, Scope, Named->Segments[0].name()->identifier(), Active->CurrentHygiene, Active->Source, Named->Segments[0].Span);
                    return Error;
                }
                if (Lookup && Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
                    if (Hdr != nullptr && Hdr->IsTemplate && (Hdr->Kind == SemDeclKind::Struct || Hdr->Kind == SemDeclKind::Class || Hdr->Kind == SemDeclKind::Union || Hdr->Kind == SemDeclKind::TypeAlias))
                    {
                        const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Hdr->Def));
                        INK_RETURN_IF(!LoadedSkel || !*LoadedSkel, Error);
                        std::optional<hir::TypeId> PlacementPtrTy;
                        if (Expr.Placement != nullptr)
                        {
                            PrecheckedPlacement = checkExpr(Expr.Placement, Scope, std::nullopt);
                            INK_RETURN_IF(PrecheckedPlacement->isError(), Error);
                            PlacementPtrTy = PrecheckedPlacement->Type;
                        }
                        std::vector<CallArgCandidateView> Views;
                        for (const auto& Arg : Expr.Args)
                        {
                            auto Probed = checkExpr(Arg.Value, Scope, std::nullopt, ExprUse::Argument);
                            INK_RETURN_IF(Probed.isError(), Error);
                            CallArgCandidateView View;
                            if (Arg.Label && Arg.Label->isIdentifier())
                            {
                                View.Label = Arg.Label->identifier();
                            }
                            View.Type = Probed.Type;
                            View.Category = Probed.Category;
                            View.IsUntypedInt = Probed.isUntypedInt();
                            View.IsUntypedFloat = Probed.isUntypedFloat();
                            View.IsNullPtr = Probed.isNullPtr();
                            View.RawExpr = Arg.Value;
                            View.Span = Arg.Span;
                            Views.push_back(View);
                        }
                        auto Deduced = Instantiator->deducer().deduceOuterTypeArgs(**LoadedSkel, core::NAME_None, false, {}, Views, Scope, PlacementPtrTy, Active->Source, Span);
                        INK_RETURN_IF(!Deduced.succeeded(), Error);
                        const auto* Key = Instantiator->internMonomorphKey(nullptr, Hdr->Def, Deduced.CanonicalArgs);
                        const auto Inst = Hdr->Kind == SemDeclKind::TypeAlias ? Instantiator->instantiateTypeAlias(Hdr->Def, *Key, Active->OwnerModule, Active->Source, Span, false) : Instantiator->instantiateNominalType(Hdr->Def, *Key, Active->OwnerModule, Active->Source, Span, false);
                        INK_RETURN_IF(!Inst.has_value(), Error);
                        Type = *Inst;
                    }
                }
            }
        }
        if (!Type.valid())
        {
            Type = Types.resolveTypeNode(Expr.TargetType, Scope, {}, TypePositionKind::GeneralTypeExpr, nullptr, Active->IsComptimeOnly);
        }
        INK_RETURN_IF(Type == Error.Type, Error);
        const auto& T = Table.get(Type);
        INK_RETURN_IF(!isHeapObject(T, Active->IsComptimeOnly), errorExpr<core::DiagnosticKind::SemaInvalidNewDeleteOperandType>(Expr.TargetType->getSourceRange(), formatTypeName(Session, Type), "new", "expected a concrete allocatable type"));
        INK_RETURN_IF(!Layouts.validateLayout(Type, Active->Source, Span), Error);
        NewDestination New{Table.internPointer(Type, hir::Qualifier::Mut)};
        if (Expr.Placement)
        {
            const auto Address = PrecheckedPlacement ? *PrecheckedPlacement : checkExpr(Expr.Placement, Scope, std::nullopt);
            INK_RETURN_IF(Address.isError(), Error);
            INK_RETURN_IF(!Address.expression() || Address.Type != New.PointerType || (Address.ConstValue && Session.constValPool().get(*Address.ConstValue).Kind == ComptimeValueKind::NullPtr), errorExpr<core::DiagnosticKind::SemaInvalidNewDeleteOperandType>(Expr.Placement->getSourceRange(), formatTypeName(Session, Address.Type), "new", "placement requires a non-null mutable pointer of the exact target type"));
            New.Address = Address.expression();
            // Only the address directly designating a union member may start
            // that member's lifetime. A pointer loaded from a slot cannot.
            if (const auto* Direct = hir::dynCast<hir::HirAddressOfExpr>(New.Address))
            {
                if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Direct->PlaceExpr))
                {
                    const auto* NomInfo = Session.layoutTable().findNominalInfo(Field->Base->type());
                    const auto* Layout = Session.findComputedLayout(Field->Base->type());
                    if ((NomInfo && NomInfo->IsUnion) || (Layout && Layout->IsUnion))
                    {
                        New.IsDirectUnionFieldAddr = true;
                        New.Address = Active->Builder->buildAddressOf(Field, New.PointerType, Direct->span(), true);
                    }
                }
            }
        }
        const auto* Owner = T.NominalDef.valid() ? Session.findLoadedDeclHeader(T.NominalDef) : nullptr;
        if (Owner && (Owner->Kind == SemDeclKind::Struct || Owner->Kind == SemDeclKind::Class || Owner->Kind == SemDeclKind::Union) && (T.Kind == hir::SemTypeKind::Nominal || T.Kind == hir::SemTypeKind::NominalInstance))
        {
            return checkAggregateConstruction(Type, Expr.Args, Scope, Span, false, &New);
        }
        std::vector<frontend::ast::Argument> ExpandedArgsStorage;
        std::vector<CheckedExprResult> PrecheckedPackArgs;
        std::vector<bool> IsPrecheckedPackArg;
        const bool HasPackArg = std::ranges::any_of(Expr.Args, [](const frontend::ast::Argument& A)
                                                    {
                                                        return A.IsPackExpansion;
                                                    });
        if (HasPackArg)
        {
            INK_RETURN_IF(!expandPackArguments(Expr.Args, Scope, ExpandedArgsStorage, PrecheckedPackArgs, IsPrecheckedPackArg), Error);
        }
        const std::span<const frontend::ast::Argument> EffectiveArgs = HasPackArg ? std::span<const frontend::ast::Argument>(ExpandedArgsStorage) : Expr.Args;
        INK_RETURN_IF(EffectiveArgs.size() != 1U || EffectiveArgs.front().Label, errorExpr<core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse>(Span, "new", "value initialization", "expected exactly one positional argument"));
        const auto& Arg = EffectiveArgs.front();
        auto RawVal = (HasPackArg && IsPrecheckedPackArg.front()) ? std::move(PrecheckedPackArgs.front()) : checkExpr(Arg.Value, Scope, Type);
        auto Value = finalizeUntypedOrConvert(std::move(RawVal), Type, Arg.Span);
        INK_RETURN_IF(Value.isError() || !Value.expression(), Error);
        hir::ConstructPlan Plan{.InitKind = hir::ConstructInitKind::DirectValueInit, .ConstructedType = Type};
        if (Value.Category != hir::PlaceCategory::Rvalue)
        {
            INK_RETURN_IF(!isCopyConstructible(Type, Arg.Span), errorExpr<core::DiagnosticKind::SemaNotCopyConstructible>(Arg.Span, formatTypeName(Session, Type)));
            Plan.InitKind = hir::ConstructInitKind::SynthesizedMemberwiseCopy;
        }
        return buildNewResult(New, Plan, std::array{Value.expression()}, {}, Span);
    }

    CheckedExprResult TypeChecker::checkBufferCall(const SpecialFormDescriptor& Form, const frontend::ast::GenericArg& TypeArg, const frontend::ast::Argument& ValueArg, ScopeId Scope, core::SourceRange Span)
    {
        auto& Table = Session.typeTable();
        const auto Error = CheckedExprResult::error(Table.builtinError());
        const bool Allocate = Form.Kind == WellKnownItemKind::AllocBufferFunc;
        auto& Names = core::NamePool::instance();
        INK_RETURN_IF((TypeArg.Label && TypeArg.Label->identifier() != Names.intern("T")) || (ValueArg.Label && ValueArg.Label->identifier() != Names.intern(Allocate ? "cap" : "buf")), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, Form.Name, "unknown buffer argument label"));
        const auto Element = Types.resolveTypeExpr(TypeArg.Value, Scope, {}, TypePositionKind::GeneralTypeExpr, nullptr, Active->IsComptimeOnly);
        INK_RETURN_IF(Element == Error.Type, Error);
        INK_RETURN_IF(!isHeapObject(Table.get(Element), Active->IsComptimeOnly), errorExpr<core::DiagnosticKind::SemaInvalidNewDeleteOperandType>(TypeArg.Span, formatTypeName(Session, Element), Form.Name, "expected a concrete buffer element type"));
        const auto Buffer = Table.internSlice(Element, hir::Qualifier::Mut);
        INK_RETURN_IF(!Layouts.validateLayout(Element, Active->Source, Span) || !Layouts.validateLayout(Buffer, Active->Source, Span), Error);
        const auto Expected = Allocate ? Table.builtinSizeInt(hir::Signedness::Unsigned) : Buffer;
        auto Value = finalizeUntypedOrConvert(checkExpr(ValueArg.Value, Scope, Expected, ExprUse::Argument), Expected, ValueArg.Span);
        INK_RETURN_IF(Value.isError() || !Value.expression(), Error);
        constexpr std::uint32_t First = 0U;
        const auto* Operand = Value.expression();
        hir::HirCallDesc Call;
        Call.Target = hir::HirIntrinsicCallTarget{.Kind = Allocate ? hir::HirIntrinsicKind::RawAlloc : hir::HirIntrinsicKind::RawFree, .TargetType = Element};
        Call.OrderedEvalArgs = {&Operand, 1U};
        Call.ParamToEvalOrderMap = {&First, 1U};
        Call.ResultType = Allocate ? Buffer : Table.builtinVoid();
        Call.Span = Span;
        CheckedExprResult Out;
        Out.Type = Call.ResultType;
        Out.Payload = Active->Builder->buildCall(Call);
        return Out;
    }

    CheckedExprResult TypeChecker::checkDeleteExpr(const frontend::ast::UnaryExpr& Expr, ScopeId Scope)
    {
        auto& Table = Session.typeTable();
        const auto Error = CheckedExprResult::error(Table.builtinError());
        auto Value = checkExpr(Expr.Operand, Scope, std::nullopt);
        INK_RETURN_IF(Value.isError(), Error);
        const auto Span = Expr.getSourceRange();
        const auto Invalid = [&]()
        {
            return errorExpr<core::DiagnosticKind::SemaInvalidNewDeleteOperandType>(Expr.Operand->getSourceRange(), formatTypeName(Session, Value.Type), "delete", "expected a mutable single-object pointer");
        };
        INK_RETURN_IF(!Value.expression() || !Table.contains(Value.Type), Invalid());
        const auto& Pointer = Table.get(Value.Type);
        INK_RETURN_IF(Pointer.Kind != hir::SemTypeKind::Pointer || Pointer.IsConstQual, Invalid());
        const auto& T = Table.get(Pointer.ElementType);
        INK_RETURN_IF(!isHeapObject(T, Active->IsComptimeOnly) && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface), Invalid());
        INK_RETURN_IF(!Layouts.validateLayout(Pointer.ElementType, Active->Source, Span), Error);
        CheckedExprResult Out;
        Out.Type = Table.builtinVoid();
        Out.Payload = Active->Builder->buildHeapDelete(Value.expression(), Span);
        return Out;
    }
} // namespace ink::sema
