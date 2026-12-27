#include "ink/sema/check/type_checker.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/generics/pack_expander.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "scalar_constant_folder.h"
#include "type_checker_diagnostics.h"

#include <algorithm>

namespace ink::sema
{
    namespace
    {
        // Guard the compiler's eager deep copies independently of the program's
        // comptime heap. Keep the previous 64 MiB default protection even when
        // a user raises the language limit. Compact repeats need no expansion.
        constexpr std::size_t MaxSpreadStorage = 64U * 1024U * 1024U;

        bool fitsSpreadStorage(const ComptimeValue& Value, std::uint64_t Copies, std::size_t& Remaining)
        {
            INK_RETURN_IF(Copies > Remaining / sizeof(ComptimeValue), false);
            Remaining -= Copies * sizeof(ComptimeValue);
            if (Value.Kind == ComptimeValueKind::String && Copies)
            {
                const auto Bytes = Value.stringValue().size();
                INK_RETURN_IF(Bytes > Remaining / Copies, false);
                Remaining -= Bytes * Copies;
            }
            for (const auto& Child : Value.Elements)
            {
                INK_RETURN_IF(!fitsSpreadStorage(Child, Copies, Remaining), false);
            }
            return true;
        }
    } // namespace

    CheckedExprResult TypeChecker::checkTupleLiteral(const frontend::ast::TupleExpr& Expr, ScopeId CurrentScope, std::optional<hir::TypeId> ExpectedType)
    {
        auto& Table = Session.typeTable();
        const auto Err = CheckedExprResult::error(Table.builtinError());
        const auto Span = Expr.getSourceRange();
        const bool HasSplicePack = std::ranges::any_of(Expr.Elements, [](const frontend::ast::TupleElement& E)
                                                       {
                                                           return E.IsPackExpansion && E.Value != nullptr && E.Value->getKind() == frontend::ast::ExprKind::Splice;
                                                       });
        if (HasSplicePack)
        {
            std::vector<frontend::ast::TupleElement> ExpandedElems;
            const HygieneId SiteHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
            QuoteSpliceEngine Engine(Session);
            for (const frontend::ast::TupleElement& Elem : Expr.Elements)
            {
                if (Elem.IsPackExpansion && Elem.Value != nullptr && Elem.Value->getKind() == frontend::ast::ExprKind::Splice)
                {
                    const auto* Splice = frontend::ast::cast<frontend::ast::SpliceExpr>(Elem.Value);
                    const auto Val = resolveSpliceConstant(*Splice, CurrentScope);
                    INK_RETURN_IF(!Val, Err);
                    auto Seq = Engine.spliceSequence(*Val, frontend::ast::CodeSlotKind::Expr, SiteHyg, Active->OwnerModule, Splice->DollarTokenOrdinal, Active->Source, Elem.Span);
                    if (!Seq)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(Seq.error()));
                        return Err;
                    }
                    for (const SplicedCodeSlot& Item : *Seq)
                    {
                        if (Item.Slot.Expression != nullptr)
                        {
                            Active->ExprHygieneOverrides[Item.Slot.Expression] = Item.AppliedHygiene;
                            ExpandedElems.push_back(frontend::ast::TupleElement{Item.Slot.Expression, false, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Elem.Span});
                        }
                    }
                    continue;
                }
                ExpandedElems.push_back(Elem);
            }
            const auto* SynthTuple = Session.syntheticAstContext().make<frontend::ast::TupleExpr>(Session.syntheticAstContext().copySpan(ExpandedElems), Span);
            return checkTupleLiteral(*SynthTuple, CurrentScope, ExpectedType);
        }
        const auto* Target = ExpectedType ? &Table.get(*ExpectedType) : nullptr;
        const bool HasAnyPackExpansion = std::ranges::any_of(Expr.Elements, [](const frontend::ast::TupleElement& E)
                                                             {
                                                                 return E.IsPackExpansion;
                                                             });
        if (!HasAnyPackExpansion && Target && (Target->Kind != hir::SemTypeKind::Tuple || Target->TupleElements.size() != Expr.Elements.size()))
        {
            return errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, formatTypeName(Session, *ExpectedType), "tuple of length " + std::to_string(Expr.Elements.size()));
        }
        if (Target && Target->Kind != hir::SemTypeKind::Tuple)
        {
            return errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, formatTypeName(Session, *ExpectedType), "tuple literal");
        }
        std::vector<hir::TypeId> Components;
        std::vector<const hir::HirExpr*> Arguments;
        std::vector<ComptimeValue> Constants;
        CheckedExprResult Result;
        const auto AppendTupleVal = [&](CheckedExprResult Value, core::SourceRange ItemSpan) -> bool
        {
            const auto Expected = (Target && Arguments.size() < Target->TupleElements.size()) ? std::optional(Target->TupleElements[Arguments.size()]) : std::nullopt;
            const bool IsRef = Expected && Table.get(*Expected).Kind == hir::SemTypeKind::Reference;
            if (IsRef)
            {
                const auto* Bound = bindReference(std::move(Value), *Expected, ReferenceUse::Argument, ItemSpan);
                INK_RETURN_IF(!Bound, false);
                Arguments.push_back(Bound);
                Components.push_back(*Expected);
                return true;
            }
            Value = finalizeUntypedOrConvert(std::move(Value), Expected, ItemSpan);
            INK_RETURN_IF(Value.isError() || !Value.expression(), false);
            INK_RETURN_IF(!Types.validateTypeForPosition(Value.Type, TypePositionKind::TupleElement, Active->IsComptimeOnly, Active->Source, ItemSpan), false);
            INK_RETURN_IF(Value.Category != hir::PlaceCategory::Rvalue && !isCopyConstructible(Value.Type, ItemSpan), (errorExpr<core::DiagnosticKind::SemaNotCopyConstructible>(ItemSpan, formatTypeName(Session, Value.Type)), false));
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
            return true;
        };

        const PackLengthMap KnownPacks = HasAnyPackExpansion ? PackExpander::buildPackLengthMap(Session, CurrentScope, &Active->ValuePacks) : PackLengthMap{};
        for (const auto& Item : Expr.Elements)
        {
            if (Item.IsPackExpansion)
            {
                std::vector<core::Name> PackNames;
                std::size_t Len = 0U;
                INK_RETURN_IF(!PackExpander(Session).collectParticipatingPacks(Item.Value, KnownPacks, PackNames, Len, Active->Source, Item.Span), Err);
                const auto SavedValuePacks = Active->ValuePacks;
                for (std::size_t E = 0U; E < Len; ++E)
                {
                    const ScopeId ElemScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::TemplateParams);
                    Session.nameResolver().scope(ElemScope).ActiveSkeleton = Session.nameResolver().scope(CurrentScope).ActiveSkeleton;
                    Session.nameResolver().scope(ElemScope).ActiveSyntaxRoot = Session.nameResolver().scope(CurrentScope).ActiveSyntaxRoot;
                    for (const core::Name PName : PackNames)
                    {
                        for (ScopeId Cur = CurrentScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
                        {
                            const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                            if (const auto It = Bound.find(PName); It != Bound.end() && It->second.isPack())
                            {
                                Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = It->second.packElements()[E];
                                break;
                            }
                        }
                        if (const auto VIt = SavedValuePacks.find(PName); VIt != SavedValuePacks.end() && E < VIt->second.Elements.size())
                        {
                            const auto& Elem = VIt->second.Elements[E];
                            SemDeclHeader ParamHdr;
                            ParamHdr.OwnerDef = Active->OwnerDef;
                            ParamHdr.LexicalScope = ElemScope;
                            ParamHdr.Kind = SemDeclKind::Param;
                            ParamHdr.Name = PName;
                            ParamHdr.Origin.Source = Active->Source;
                            ParamHdr.Origin.Span = Item.Span;
                            const hir::DefId TempDef = Session.allocateDefId(Active->OwnerModule, std::move(ParamHdr));
                            const hir::TypeId SlotTy = Elem.SlotType;
                            SemVarDetail Var;
                            Var.Type = SlotTy;
                            Var.Mutability = (Session.typeTable().get(SlotTy).Kind == hir::SemTypeKind::Reference || (Elem.Mode && *Elem.Mode == hir::ForwardMode::OwnedRvalue)) ? frontend::ast::MutabilityKind::Const : frontend::ast::MutabilityKind::Var;
                            Var.HasInitializer = true;
                            Session.storeVarDetail(TempDef, std::move(Var));
                            Session.nameResolver().scope(ElemScope).Symbols[PName].push_back(ScopeBindingEntry{.Def = TempDef, .IsValueBinding = true});
                            Active->LocalSlotsByDef[TempDef] = Elem.RootSlot;
                            if (Elem.Mode)
                            {
                                Active->ForwardParamModes[TempDef] = *Elem.Mode;
                            }
                        }
                    }
                    const auto Expected = (Target && Arguments.size() < Target->TupleElements.size()) ? std::optional(Target->TupleElements[Arguments.size()]) : std::nullopt;
                    const bool IsRef = Expected && Table.get(*Expected).Kind == hir::SemTypeKind::Reference;
                    auto Value = checkExpr(Item.Value, ElemScope, IsRef ? std::optional(Table.get(*Expected).ElementType) : Expected);
                    INK_RETURN_IF(Value.isError() || !AppendTupleVal(std::move(Value), Item.Span), Err);
                }
                continue;
            }
            const auto Expected = (Target && Arguments.size() < Target->TupleElements.size()) ? std::optional(Target->TupleElements[Arguments.size()]) : std::nullopt;
            const bool IsRef = Expected && Table.get(*Expected).Kind == hir::SemTypeKind::Reference;
            auto Value = checkExpr(Item.Value, CurrentScope, IsRef ? std::optional(Table.get(*Expected).ElementType) : Expected);
            INK_RETURN_IF(Value.isError() || !AppendTupleVal(std::move(Value), Item.Span), Err);
        }
        if (Target && Target->TupleElements.size() != Components.size())
        {
            return errorExpr<core::DiagnosticKind::SemaTypeMismatch>(Span, formatTypeName(Session, *ExpectedType), "tuple of length " + std::to_string(Components.size()));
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
        if (Expr.getKind() == ast::ExprKind::ArrayLiteral)
        {
            const auto& Arr = *ast::cast<ast::ArrayLiteralExpr>(&Expr);
            const bool HasSplicePack = std::ranges::any_of(Arr.Elements, [](const ast::ArrayElement& E)
                                                           {
                                                               return E.IsPackExpansion && E.Value != nullptr && E.Value->getKind() == ast::ExprKind::Splice;
                                                           });
            if (HasSplicePack)
            {
                std::vector<ast::ArrayElement> ExpandedElems;
                const HygieneId SiteHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
                QuoteSpliceEngine Engine(Session);
                for (const ast::ArrayElement& Elem : Arr.Elements)
                {
                    if (Elem.IsPackExpansion && Elem.Value != nullptr && Elem.Value->getKind() == ast::ExprKind::Splice)
                    {
                        const auto* Splice = ast::cast<ast::SpliceExpr>(Elem.Value);
                        const auto Val = resolveSpliceConstant(*Splice, CurrentScope);
                        INK_RETURN_IF(!Val, Err);
                        auto Seq = Engine.spliceSequence(*Val, ast::CodeSlotKind::Expr, SiteHyg, Active->OwnerModule, Splice->DollarTokenOrdinal, Active->Source, Elem.Span);
                        if (!Seq)
                        {
                            Session.diagEmitter().emitErrorDiagnostic(std::move(Seq.error()));
                            return Err;
                        }
                        for (const SplicedCodeSlot& Item : *Seq)
                        {
                            if (Item.Slot.Expression != nullptr)
                            {
                                Active->ExprHygieneOverrides[Item.Slot.Expression] = Item.AppliedHygiene;
                                ExpandedElems.push_back(ast::ArrayElement{Item.Slot.Expression, false, frontend::tokenizer::Token::InvalidPrePruneOrdinal, Elem.Span});
                            }
                        }
                        continue;
                    }
                    ExpandedElems.push_back(Elem);
                }
                const auto* SynthArr = Session.syntheticAstContext().make<ast::ArrayLiteralExpr>(Session.syntheticAstContext().copySpan(ExpandedElems), Span);
                return checkArrayLiteral(*SynthArr, CurrentScope, ExpectedType);
            }
        }
        if (Expr.getKind() == ast::ExprKind::ArrayRepeat)
        {
            const auto& Repeated = *ast::cast<ast::ArrayRepeatExpr>(&Expr);
            const auto Count = evalConstantExpr(Repeated.Count, SizeType, CurrentScope, Active->Source, true);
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
        std::vector<ast::ArrayElement> ExpandedItems;
        std::uint64_t Length = 0U;
        bool HasSpread = false;
        const PackLengthMap KnownPacks = PackExpander::buildPackLengthMap(Session, CurrentScope, &Active->ValuePacks);
        for (const auto& Item : Items)
        {
            if (Item.IsPackExpansion && !KnownPacks.empty())
            {
                std::vector<core::Name> PackNames;
                std::size_t PackLen = 0U;
                INK_RETURN_IF(!PackExpander(Session).collectParticipatingPacks(Item.Value, KnownPacks, PackNames, PackLen, Active->Source, Item.Span, true), Err);
                if (!PackNames.empty())
                {
                    // Participating packs expand directly (empty pack produces 0 elements, NEVER falls back to container spread!).
                    const auto SavedValuePacks = Active->ValuePacks;
                    for (std::size_t E = 0U; E < PackLen; ++E)
                    {
                        const ScopeId ElemScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::TemplateParams);
                        Session.nameResolver().scope(ElemScope).ActiveSkeleton = Session.nameResolver().scope(CurrentScope).ActiveSkeleton;
                        Session.nameResolver().scope(ElemScope).ActiveSyntaxRoot = Session.nameResolver().scope(CurrentScope).ActiveSyntaxRoot;
                        for (const core::Name PName : PackNames)
                        {
                            for (ScopeId Cur = CurrentScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
                            {
                                const auto& Bound = Session.nameResolver().scope(Cur).BoundTemplateArgs;
                                if (const auto It = Bound.find(PName); It != Bound.end() && It->second.isPack())
                                {
                                    Session.nameResolver().scope(ElemScope).BoundTemplateArgs[PName] = It->second.packElements()[E];
                                    break;
                                }
                            }
                            if (const auto VIt = SavedValuePacks.find(PName); VIt != SavedValuePacks.end() && E < VIt->second.Elements.size())
                            {
                                const auto& Elem = VIt->second.Elements[E];
                                SemDeclHeader ParamHdr;
                                ParamHdr.OwnerDef = Active->OwnerDef;
                                ParamHdr.LexicalScope = ElemScope;
                                ParamHdr.Kind = SemDeclKind::Param;
                                ParamHdr.Name = PName;
                                ParamHdr.Origin.Source = Active->Source;
                                ParamHdr.Origin.Span = Item.Span;
                                const hir::DefId TempDef = Session.allocateDefId(Active->OwnerModule, std::move(ParamHdr));
                                const hir::TypeId SlotTy = Elem.SlotType;
                                SemVarDetail Var;
                                Var.Type = SlotTy;
                                Var.Mutability = (Session.typeTable().get(SlotTy).Kind == hir::SemTypeKind::Reference || (Elem.Mode && *Elem.Mode == hir::ForwardMode::OwnedRvalue)) ? frontend::ast::MutabilityKind::Const : frontend::ast::MutabilityKind::Var;
                                Var.HasInitializer = true;
                                Session.storeVarDetail(TempDef, std::move(Var));
                                Session.nameResolver().scope(ElemScope).Symbols[PName].push_back(ScopeBindingEntry{.Def = TempDef, .IsValueBinding = true});
                                Active->LocalSlotsByDef[TempDef] = Elem.RootSlot;
                                if (Elem.Mode)
                                {
                                    Active->ForwardParamModes[TempDef] = *Elem.Mode;
                                }
                            }
                        }
                        auto Val = checkExpr(Item.Value, ElemScope, Element);
                        INK_RETURN_IF(Val.isError(), Err);
                        INK_RETURN_IF(1U > MaxLength - Length, errorExpr<core::DiagnosticKind::SemaCollectionCapacityOverflow>(Item.Span));
                        Projections.push_back({Length, 1U, false, std::nullopt});
                        Length += 1U;
                        Values.push_back(std::move(Val));
                        ExpandedItems.push_back({Item.Value, false, Item.EllipsisTokenOrdinal, Item.Span});
                    }
                    continue;
                }
            }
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
            ExpandedItems.push_back(Item);
        }
        Items = std::move(ExpandedItems);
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
            IsConstant &= Value.ConstValue.has_value();
        }
        hir::ConstructPlan Plan;
        Plan.InitKind = hir::ConstructInitKind::ArrayElementsOrRepeat;
        Plan.ConstructedType = Result.Type;
        const auto Mode = Repeat ? hir::ConstructArrayMode::Repeat : hir::ConstructArrayMode::Elements;
        const auto ProjectionMap = HasSpread ? std::span<const hir::HirArrayProjection>(Projections) : std::span<const hir::HirArrayProjection>{};
        Result.Payload = Active->Builder->buildConstruct(Plan, hir::HirDestination::none(), Arguments, {}, Span, Mode, ProjectionMap);
        INK_RETURN_IF(!IsConstant || (HasSpread && Active->SkipSpreadExpansion), Result);
        auto& Pool = Session.constValPool();
        const bool SingleSpread = HasSpread && Values.size() == 1U;
        if (SingleSpread && !Projections.front().ElementCast && Pool.get(*Values.front().ConstValue).Type == Result.Type)
        {
            Result.ConstValue = Values.front().ConstValue;
            return Result;
        }

        // Fold each physical scalar once. A repeated source keeps just one
        // ID, and mixed spreads never intern a second intermediate array.
        std::vector<std::vector<hir::ConstValId>> Converted;
        for (std::size_t I = 0; I < Values.size(); ++I)
        {
            const auto& Projection = Projections[I];
            if (!Projection.ElementCast || !Projection.Length)
            {
                continue;
            }
            INK_RETURN_IF(*Projection.ElementCast == hir::HirCastKind::ArrayToSliceView, Result);
            if (Converted.empty())
            {
                Converted.resize(Values.size());
            }
            const auto& Source = Values[I];
            const auto& Array = Pool.get(*Source.ConstValue);
            for (std::size_t J = 0; J < Array.Elements.size(); ++J)
            {
                const auto* Child = Array.projectedElement(J);
                INK_RETURN_IF(!Child, Result);
                const auto Folded = tryFoldScalarCast(Session, *Projection.ElementCast, Source.Type, *Element, Pool.intern(*Child));
                INK_RETURN_IF(!Folded, Result);
                Converted[I].push_back(*Folded);
            }
            if (SingleSpread && Array.IsArrayRepeat)
            {
                Result.ConstValue = Pool.intern(ComptimeValue::makeRepeatedArray(Result.Type, Pool.get(Converted[I].front())));
                return Result;
            }
        }

        std::vector<ComptimeValue> Constants;
        if (HasSpread && !SingleSpread)
        {
            std::size_t Remaining = MaxSpreadStorage;
            auto Steps = Active->SpreadSteps.value_or(0U);
            const auto Limit = Session.context().limits().ComptimeMaxSteps;
            for (std::size_t I = 0; I < Values.size(); ++I)
            {
                const auto& Projection = Projections[I];
                const auto& Constant = Pool.get(*Values[I].ConstValue);
                if (Projection.IsSpread && !(Active->Progress && Active->Progress->TypeOnly))
                {
                    // Direct items already have their own expression. Only the
                    // spread consumes a bulk operation and its logical elements.
                    INK_RETURN_IF(Projection.Length >= Limit - Steps, errorExpr<core::DiagnosticKind::SemaComptimeStepLimitExceeded>(Items[I].Span, Limit));
                    Steps += 1U + Projection.Length;
                }
                const auto Copies = Projection.IsSpread && Constant.IsArrayRepeat ? Projection.Length : 1U;
                const auto Children = Projection.IsSpread ? std::span<const ComptimeValue>(Constant.Elements) : std::span<const ComptimeValue>(&Constant, 1U);
                for (const auto& Child : Children)
                {
                    INK_RETURN_IF(!fitsSpreadStorage(Child, Copies, Remaining), errorExpr<core::DiagnosticKind::SemaUnsupportedSyntax>(Items[I].Span, "expanded constant array exceeds compiler storage capacity"));
                }
            }
            Active->SpreadSteps = Steps;
            INK_RETURN_IF(Length > Constants.max_size(), errorExpr<core::DiagnosticKind::SemaUnsupportedSyntax>(Span, "expanded constant array exceeds compiler storage capacity"));
            Constants.reserve(static_cast<std::size_t>(Length));
        }
        for (std::size_t I = 0; I < Values.size(); ++I)
        {
            const auto& Constant = Pool.get(*Values[I].ConstValue);
            const auto& Projection = Projections[I];
            if (Projection.IsSpread)
            {
                for (std::uint64_t J = 0; J < Projection.Length; ++J)
                {
                    const auto* Child = Projection.ElementCast ? &Pool.get(Converted[I][Constant.IsArrayRepeat ? 0U : static_cast<std::size_t>(J)]) : Constant.projectedElement(J);
                    INK_RETURN_IF(!Child, Result);
                    Constants.push_back(*Child);
                }
            }
            else if (Projection.Length)
            {
                Constants.push_back(Constant);
            }
        }
        auto Value = Repeat && Length ? ComptimeValue::makeRepeatedArray(Result.Type, std::move(Constants.front())) : ComptimeValue::makeAggregate(Result.Type, std::move(Constants));
        Result.ConstValue = Pool.intern(std::move(Value));
        return Result;
    }
} // namespace ink::sema
