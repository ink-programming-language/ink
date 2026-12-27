#include "ink/sema/check/type_checker.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "type_checker_diagnostics.h"

#include <algorithm>

namespace ink::sema
{
    CheckedExprResult TypeChecker::checkTupleLiteral(const frontend::ast::TupleExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType)
    {
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const auto Span = Expr.getSourceRange();
        const auto* Target = ExpectedType ? &Table.get(*ExpectedType) : nullptr;
        if (Target && (Target->Kind != hir::SemTypeKind::Tuple || Target->TupleElements.size() != Expr.Elements.size()))
        {
            return errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, formatTypeName(Session, *ExpectedType), "tuple of length " + std::to_string(Expr.Elements.size()));
        }
        std::vector<hir::TypeId> Components;
        std::vector<const hir::HirExpr*> Arguments;
        std::vector<ComptimeValue> Constants;
        CheckedExprResult Result;
        for (const auto& Item : Expr.Elements)
        {
            const auto Expected = Target ? std::optional(Target->TupleElements[Arguments.size()]) : std::nullopt;
            const bool IsRef = Expected && Table.get(*Expected).Kind == hir::SemTypeKind::Reference;
            auto Value = checkExpr(Item.Value, CurrentScope, IsRef ? std::optional(Table.get(*Expected).ElementType) : Expected);
            INK_RETURN_IF(Value.isError(), Err);
            if (IsRef)
            {
                const auto* Bound = bindReference(std::move(Value), *Expected, ReferenceUse::Argument, Item.Span);
                INK_RETURN_IF(!Bound, Err);
                Arguments.push_back(Bound);
                Components.push_back(*Expected);
                continue;
            }
            Value = finalizeUntypedOrConvert(std::move(Value), Expected, Item.Span);
            INK_RETURN_IF(Value.isError() || !Value.expression(), Err);
            INK_RETURN_IF(!Types.validateTypeForPosition(Value.Type, TypePositionKind::TupleElement, Active->IsComptimeOnly, Active->Source, Item.Span), Err);
            INK_RETURN_IF(Value.Category != hir::PlaceCategory::Rvalue && !isCopyConstructible(Value.Type, Item.Span), errorExpr<core::DiagnosticKind::SemaNotCopyConstructible>(Item.Span, formatTypeName(Session, Value.Type)));
            Components.push_back(Value.Type);
            Arguments.push_back(Value.expression());
            if (Value.ConstValue)
            {
                Constants.push_back(Session.constValPool().get(*Value.ConstValue));
            }
            if (!Result.Trap)
            {
                Result.Trap = Value.Trap;
            }
        }
        Result.Type = Table.internTuple(Components);
        INK_RETURN_IF(!Layouts.validateLayout(Result.Type, Active->Source, Span), Err);
        hir::ConstructPlan Plan;
        Plan.ConstructedType = Result.Type;
        Result.Payload = Active->Builder->buildConstruct(Plan, hir::HirDestination::none(), Arguments, {}, Span);
        if (Constants.size() == Components.size())
        {
            Result.ConstValue = Session.constValPool().intern(ComptimeValue::makeAggregate(Result.Type, std::move(Constants)));
        }
        return Result;
    }

    CheckedExprResult TypeChecker::checkArrayLiteral(const frontend::ast::Expr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType)
    {
        namespace ast = frontend::ast;
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const auto Span = Expr.getSourceRange();
        const auto* Target = ExpectedType ? &Table.get(*ExpectedType) : nullptr;
        const auto IsSlice = Target && Target->Kind == hir::SemTypeKind::Slice;
        INK_RETURN_IF(Target && !IsSlice && Target->Kind != hir::SemTypeKind::Array, errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, formatTypeName(Session, *ExpectedType), "array literal"));
        std::optional<hir::TypeId> Element = Target ? std::optional(Target->ElementType) : std::nullopt;
        const auto SizeType = Table.builtinSizeInt(hir::Signedness::Unsigned);
        const auto MaxLength = Session.target().maximumPointerSizeValue();
        std::vector<ast::ArrayElement> Items;
        std::optional<std::uint64_t> Repeat;
        if (Expr.getKind() == ast::ExprKind::ArrayRepeat)
        {
            const auto& Repeated = *ast::cast<ast::ArrayRepeatExpr>(&Expr);
            const ScopedValue ComptimeGuard(Active->IsComptimeOnly, true);
            const auto Count = evaluateConstantValue(Repeated.Count, CurrentScope, SizeType, true);
            INK_RETURN_IF(!Count, Err);
            Repeat = Session.constValPool().get(*Count).intValue().tryGetUInt64();
            INK_RETURN_IF(!Repeat, errorExpr<core::DiagnosticKind::SemaCollectionCapacityOverflow>(Repeated.Count->getSourceRange()));
            Items.push_back({.Value = Repeated.Value, .Span = Repeated.Value->getSourceRange()});
        }
        else if (Expr.getKind() == ast::ExprKind::UnresolvedSpreadCollection)
        {
            for (const auto& Spread : ast::cast<ast::UnresolvedSpreadCollectionExpr>(&Expr)->Spreads)
            {
                Items.push_back({Spread.Value, true, Spread.EllipsisTokenOrdinal, Spread.Span});
            }
        }
        else
        {
            const auto Elements = ast::cast<ast::ArrayLiteralExpr>(&Expr)->Elements;
            Items.assign(Elements.begin(), Elements.end());
        }
        INK_RETURN_IF(Items.empty() && !Target, errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, "array or slice with known element type", "empty list"));
        if (IsSlice && Items.empty())
        {
            return buildConstantRvalue(Session.constValPool().intern(ComptimeValue::makeGlobalSlice(*ExpectedType, {}, nullptr, 0U)), Span);
        }
        INK_RETURN_IF(IsSlice && !Target->IsConstQual, errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, formatTypeName(Session, *ExpectedType), "temporary array"));

        // The projection participates in element inference even at length zero.
        // Preserve the operand itself so that its evaluation cannot be duplicated.
        std::vector<CheckedExprResult> Values;
        std::vector<hir::HirArrayProjection> Projections;
        std::uint64_t Length = 0U;
        bool HasSpread = false;
        for (const auto& Item : Items)
        {
            auto Value = checkExpr(Item.Value, CurrentScope, Item.IsPackExpansion ? std::nullopt : Element);
            INK_RETURN_IF(Value.isError(), Err);
            std::uint64_t Count = Repeat.value_or(1U);
            if (Item.IsPackExpansion)
            {
                HasSpread = true;
                INK_RETURN_IF(!Value.Type.valid() || Table.get(Value.Type).Kind != hir::SemTypeKind::Array, errorExpr<core::DiagnosticKind::SemaCollectionSpreadNoExpectedType>(Item.Span));
                const auto& Array = Table.get(Value.Type);
                Count = Array.ArrayCount;
                Value.Type = Array.ElementType;
            }
            INK_RETURN_IF(Count > MaxLength - Length, errorExpr<core::DiagnosticKind::SemaCollectionCapacityOverflow>(Item.Span));
            Projections.push_back({Length, Count, Item.IsPackExpansion, std::nullopt});
            Length += Count;
            Values.push_back(std::move(Value));
        }
        if (!Element)
        {
            Element = unifyBranchArmTypes(Values, Span, nullptr);
        }
        INK_RETURN_IF(!Element->valid() || *Element == Err.Type, Err);
        INK_RETURN_IF(!Types.validateTypeForPosition(*Element, TypePositionKind::ArrayOrSliceElement, Active->IsComptimeOnly, Active->Source, Span), Err);
        CheckedExprResult Result;
        Result.Type = Table.internArray(*Element, Length);
        INK_RETURN_IF(Target && !IsSlice && Target->ArrayCount != Length, errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, formatTypeName(Session, *ExpectedType), formatTypeName(Session, Result.Type)));
        INK_RETURN_IF(!Layouts.validateLayout(Result.Type, Active->Source, Span), Err);
        std::vector<const hir::HirExpr*> Arguments;
        std::vector<ComptimeValue> Constants;
        // A mixed spread duplicates the stored subtree of each repeated
        // element, including owned strings. Charge it before copying anything.
        auto Steps = Session.context().limits().ComptimeMaxSteps;
        auto Bytes = Session.context().limits().ComptimeMaxHeapBytes;
        const auto Charge = [&](const auto& Self, const ComptimeValue& Item, std::uint64_t Copies) -> bool
        {
            const auto Size = sizeof(ComptimeValue) + (Item.Kind == ComptimeValueKind::String ? Item.stringValue().size() : 0U);
            INK_RETURN_IF(Copies > Steps || Copies > Bytes / Size, false);
            Steps -= Copies;
            Bytes -= Copies * Size;
            for (const auto& Child : Item.Elements)
            {
                INK_RETURN_IF(!Self(Self, Child, Copies), false);
            }
            return true;
        };
        bool IsConstant = true;
        for (std::size_t I = 0U; I < Values.size(); ++I)
        {
            auto& Value = Values[I];
            const auto& Item = Items[I];
            auto& Projection = Projections[I];
            if (Projection.IsSpread)
            {
                const auto Conversion = Conv.checkImplicitConversion(Value, *Element, Active->Source, Item.Span);
                INK_RETURN_IF(Conversion.Rank == ConversionRank::Inviable, Err);
                if (const auto* Cast = std::get_if<hir::HirCastKind>(&Conversion.Action))
                {
                    Projection.ElementCast = *Cast;
                }
            }
            else
            {
                Value = finalizeUntypedOrConvert(std::move(Value), Element, Item.Span);
            }
            INK_RETURN_IF(Value.isError() || !Value.expression(), Err);
            const bool NeedsCopy = Projection.Length && !Projection.ElementCast && (Value.Category != hir::PlaceCategory::Rvalue || (Repeat && *Repeat >= 2U));
            INK_RETURN_IF(NeedsCopy && !isCopyConstructible(*Element, Item.Span), errorExpr<core::DiagnosticKind::SemaNotCopyConstructible>(Item.Span, formatTypeName(Session, *Element)));
            Arguments.push_back(Value.expression());
            if (!Result.Trap)
            {
                Result.Trap = Value.Trap;
            }
            IsConstant &= Value.ConstValue.has_value() && !Projection.ElementCast;
            if (IsConstant && Projection.IsSpread && Values.size() == 1U && Session.constValPool().get(*Value.ConstValue).Type == Result.Type)
            {
                // Preserve even a target-sized repeat without expanding it.
                Result.ConstValue = Value.ConstValue;
            }
            else if (IsConstant && Projection.Length)
            {
                const auto& Constant = Session.constValPool().get(*Value.ConstValue);
                if (HasSpread && Values.size() > 1U)
                {
                    const auto Copies = Projection.IsSpread && Constant.IsArrayRepeat ? Projection.Length : 1U;
                    const auto Children = Projection.IsSpread ? std::span<const ComptimeValue>(Constant.Elements) : std::span<const ComptimeValue>(&Constant, 1U);
                    IsConstant = std::ranges::all_of(Children, [&](const ComptimeValue& Child)
                                                     {
                                                         return Charge(Charge, Child, Copies);
                                                     });
                    if (!IsConstant)
                    {
                        continue;
                    }
                }
                if (Projection.IsSpread)
                {
                    for (std::uint64_t J = 0; J < Projection.Length; ++J)
                    {
                        const auto* Child = Constant.projectedElement(J);
                        if (!Child)
                        {
                            IsConstant = false;
                            break;
                        }
                        Constants.push_back(*Child);
                    }
                }
                else
                {
                    Constants.push_back(Constant);
                }
            }
        }
        hir::ConstructPlan Plan;
        Plan.InitKind = hir::ConstructInitKind::ArrayElementsOrRepeat;
        Plan.ConstructedType = Result.Type;
        const auto Mode = Repeat ? hir::ConstructArrayMode::Repeat : hir::ConstructArrayMode::Elements;
        const auto ProjectionMap = HasSpread ? std::span<const hir::HirArrayProjection>(Projections) : std::span<const hir::HirArrayProjection>{};
        Result.Payload = Active->Builder->buildConstruct(Plan, hir::HirDestination::none(), Arguments, {}, Span, Mode, ProjectionMap);
        if (IsConstant && !Result.ConstValue)
        {
            auto Value = Repeat && Length ? ComptimeValue::makeRepeatedArray(Result.Type, std::move(Constants.front())) : ComptimeValue::makeAggregate(Result.Type, std::move(Constants));
            Result.ConstValue = Session.constValPool().intern(std::move(Value));
        }
        return Result;
    }
} // namespace ink::sema
