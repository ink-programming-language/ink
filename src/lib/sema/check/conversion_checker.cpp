#include "ink/sema/check/conversion_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <string>

namespace ink::sema
{
    namespace
    {
        bool canBitCast(const hir::SemType& Src, const hir::SemType& Dst) noexcept
        {
            INK_RETURN_IF(!hir::isNumericScalarType(Src) || !hir::isNumericScalarType(Dst), false);
            // isize and usize form a separate group even when their width matches a fixed-width scalar.
            const auto IsPointerSized = [](const hir::SemType& Info)
            {
                return Info.Kind == hir::SemTypeKind::ISize || Info.Kind == hir::SemTypeKind::USize;
            };
            return IsPointerSized(Src) == IsPointerSized(Dst) && Src.BitWidth == Dst.BitWidth;
        }

        bool sameFunctionSignature(const hir::SemFuncSig& A, const hir::SemFuncSig& B) noexcept
        {
            return A.Abi == B.Abi && A.IsCVariadic == B.IsCVariadic && A.ReceiverType == B.ReceiverType && A.ReturnType == B.ReturnType && std::ranges::equal(A.Params, B.Params);
        }

        bool hasStandaloneDefaultType(const CheckedExprResult& Expr) noexcept
        {
            INK_RETURN_IF(!Expr.overloads().empty(), false);
            INK_RETURN_IF(Expr.IsDivergent, true);
            if (const auto* Untyped = Expr.untyped())
            {
                return UntypedNumericEvaluator::fitsDefault(*Untyped);
            }
            if (const auto* Shift = Expr.shift())
            {
                return Shift->Left.untyped() != nullptr && UntypedNumericEvaluator::fitsDefault(*Shift->Left.untyped());
            }
            if (const auto* Branch = Expr.conditional())
            {
                return !Branch->ConflictingDefault.valid() && hasStandaloneDefaultType(Branch->ThenValue) && hasStandaloneDefaultType(Branch->ElseValue);
            }
            return true;
        }
    } // namespace

    ConversionChecker::ConversionChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    bool ConversionChecker::checkMutableRefBinding(const CheckedExprResult& Value, hir::TypeId ElementType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        INK_RETURN_IF(Value.IsDivergent, true);
        if (Value.Category != hir::PlaceCategory::MutablePlace)
        {
            if (EmitDiag)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Source, Span, "mutable reference requires a mutable place");
            }
            return false;
        }
        if (Value.Type != ElementType)
        {
            if (EmitDiag)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Source, Span, formatTypeName(Session, ElementType), formatTypeName(Session, Value.Type));
            }
            return false;
        }
        return true;
    }

    ConversionPlan ConversionChecker::selectFunction(std::span<const hir::DefId> Candidates, hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        const auto& Target = Session.typeTable().get(TargetType);
        const auto* First = Session.findLoadedDeclHeader(Candidates.front());
        const auto Name = First ? core::NamePool::instance().text(First->Name) : std::string_view("<func>");
        std::optional<hir::DefId> Selected;
        if (Target.Kind == hir::SemTypeKind::Function && Target.FuncSig)
        {
            for (const auto Def : Candidates)
            {
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (!Header || Header->IsComptime || Header->isInitHook())
                {
                    continue;
                }
                const auto* Detail = Session.readFunctionSignature(Def, Source, Span);
                if (!Detail || !sameFunctionSignature(Detail->Signature.CanonicalSig, *Target.FuncSig))
                {
                    continue;
                }
                if (Selected)
                {
                    if (EmitDiag)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaAmbiguousOverload>(Source, Span, Name);
                    }
                    return {};
                }
                Selected = Def;
            }
        }
        if (!Selected)
        {
            if (EmitDiag)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, Span, Name, "no function with signature '" + formatTypeName(Session, TargetType) + "'");
            }
            return {};
        }
        return {ConversionRank::CallableOrPolymorphic, FunctionSelection{*Selected}};
    }

    ConversionPlan ConversionChecker::checkImplicitConversion(const CheckedExprResult& Input, hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        ConversionPlan Plan;
        if (Input.IsDivergent)
        {
            Plan.Rank = ConversionRank::Exact;
            return Plan;
        }
        INK_RETURN_IF(!TargetType.valid(), Plan);
        INK_RETURN_IF(!Input.overloads().empty(), selectFunction(Input.overloads(), TargetType, Source, Span, EmitDiag));
        if (Input.Type == Session.typeTable().builtinError() || TargetType == Session.typeTable().builtinError())
        {
            Plan.Rank = ConversionRank::Exact;
            return Plan;
        }

        if (const auto* Shift = Input.shift())
        {
            const auto Left = checkImplicitConversion(Shift->Left, TargetType, Source, Span, EmitDiag);
            if (const auto* Constant = std::get_if<hir::ConstValId>(&Left.Action))
            {
                const bool HasStandaloneType = Shift->Left.isUntypedInt() && UntypedNumericEvaluator::fitsDefault(*Shift->Left.untyped());
                Plan.Rank = (!HasStandaloneType || Input.Type == TargetType) ? ConversionRank::Exact : retypedRank(ConversionRank::Exact);
                Plan.Action = ShiftConversion{*Constant};
            }
            return Plan;
        }

        if (const auto* Branch = Input.conditional())
        {
            const auto Then = checkImplicitConversion(Branch->ThenValue, TargetType, Source, Branch->ThenSpan, EmitDiag);
            const auto Else = checkImplicitConversion(Branch->ElseValue, TargetType, Source, Branch->ElseSpan, EmitDiag);
            if (Then.Rank != ConversionRank::Inviable && Else.Rank != ConversionRank::Inviable)
            {
                if (Input.Type == Session.typeTable().builtinUntypedNullptr())
                {
                    Plan.Rank = ConversionRank::CallableOrPolymorphic;
                }
                else
                {
                    const bool HasStandaloneType = hasStandaloneDefaultType(Input);
                    Plan.Rank = (!HasStandaloneType || Input.Type == TargetType) ? ConversionRank::Exact : retypedRank(ConversionRank::Exact);
                }
                Plan.Action = std::make_shared<ConditionalConversion>(Then.Action, Else.Action);
            }
            return Plan;
        }

        INK_RETURN_IF(!Input.Type.valid(), Plan);
        const hir::SemType& SrcInfo = Session.typeTable().get(Input.Type);
        const hir::SemType& DstInfo = Session.typeTable().get(TargetType);

        // 0. Exact match (non-untyped, non-nullptr).
        if (Input.untyped() == nullptr && !Input.isNullPtr() && Input.Type == TargetType)
        {
            if (Input.isFuncName())
            {
                Plan.Rank = ConversionRank::CallableOrPolymorphic;
                if (DstInfo.Kind == hir::SemTypeKind::Function && DstInfo.FuncSig != nullptr && DstInfo.FuncSig->Abi == hir::AbiKind::Ink && DstInfo.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::Func)
                {
                    Plan.Action = hir::HirCastKind::FuncNameToFuncValue;
                }
                return Plan;
            }
            Plan.Rank = Input.Category == hir::PlaceCategory::MutablePlace ? ConversionRank::MutableToValue : ConversionRank::Exact;
            return Plan;
        }

        // 1. Untyped integer/float literal narrowing.
        if (Input.untyped() != nullptr)
        {
            const bool CanTarget = (Input.isUntypedInt() && hir::isIntegerType(DstInfo)) || (Input.isUntypedFloat() && hir::isFloatType(DstInfo));
            if (CanTarget)
            {
                UntypedNumericEvaluator NumEval(Session);
                const auto Narrowed = NumEval.narrowUntypedToConcrete(*Input.untyped(), TargetType, Source, Span, EmitDiag);
                if (Narrowed.has_value())
                {
                    const bool FitsDefault = UntypedNumericEvaluator::fitsDefault(*Input.untyped());
                    Plan.Rank = (!FitsDefault || NumEval.defaultConcreteTypeFor(Input.untyped()->Kind) == TargetType) ? ConversionRank::Literal : retypedRank(ConversionRank::Literal);
                    Plan.Action = *Narrowed;
                }
                return Plan;
            }
        }

        // 2. nullptr -> pointer or single-slot function pointer (Ink func_ptr or non-Ink func).
        if (Input.isNullPtr() || SrcInfo.Kind == hir::SemTypeKind::UntypedNullptr)
        {
            const bool IsDataPtr = DstInfo.Kind == hir::SemTypeKind::Pointer;
            const bool IsSingleSlotFn = DstInfo.Kind == hir::SemTypeKind::Function && DstInfo.FuncSig != nullptr && hir::isSingleSlotFunction(*DstInfo.FuncSig);
            if (IsDataPtr || IsSingleSlotFn)
            {
                Plan.Rank = ConversionRank::CallableOrPolymorphic;
                Plan.Action = Session.constValPool().intern(ComptimeValue::makeNullPtr(TargetType));
                return Plan;
            }
        }

        // 3. *T -> *const T and &T -> &const T.
        if (SrcInfo.Kind == hir::SemTypeKind::Pointer && DstInfo.Kind == hir::SemTypeKind::Pointer && !SrcInfo.IsConstQual && DstInfo.IsConstQual && SrcInfo.ElementType == DstInfo.ElementType)
        {
            Plan.Rank = ConversionRank::AddConst;
            Plan.Action = hir::HirCastKind::ImplicitAddConst;
            return Plan;
        }
        if (SrcInfo.Kind == hir::SemTypeKind::Reference && DstInfo.Kind == hir::SemTypeKind::Reference && !SrcInfo.IsConstQual && DstInfo.IsConstQual && SrcInfo.ElementType == DstInfo.ElementType)
        {
            Plan.Rank = ConversionRank::AddConst;
            Plan.Action = hir::HirCastKind::ImplicitAddConst;
            return Plan;
        }

        if (DstInfo.Kind == hir::SemTypeKind::Slice && SrcInfo.ElementType == DstInfo.ElementType)
        {
            if (SrcInfo.Kind == hir::SemTypeKind::Slice && !SrcInfo.IsConstQual && DstInfo.IsConstQual)
            {
                return {ConversionRank::AddConst, hir::HirCastKind::ImplicitAddConst};
            }
            if (SrcInfo.Kind == hir::SemTypeKind::Array && (DstInfo.IsConstQual || Input.Category == hir::PlaceCategory::MutablePlace))
            {
                if (Input.expression() && Input.expression()->isUnalignedPacked())
                {
                    if (EmitDiag)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Source, Span, formatTypeName(Session, Input.Type), "array to slice conversion");
                    }
                    return {};
                }
                const bool AddConst = DstInfo.IsConstQual && Input.Category == hir::PlaceCategory::MutablePlace;
                return {AddConst ? ConversionRank::PolymorphicAddConst : ConversionRank::CallableOrPolymorphic, hir::HirCastKind::ArrayToSliceView};
            }
        }

        // 4. Function name / func_ptr -> Function value conversions.
        if (SrcInfo.Kind == hir::SemTypeKind::Function && DstInfo.Kind == hir::SemTypeKind::Function && SrcInfo.FuncSig != nullptr && DstInfo.FuncSig != nullptr)
        {
            if (sameFunctionSignature(*SrcInfo.FuncSig, *DstInfo.FuncSig) && DstInfo.FuncSig->Abi == hir::AbiKind::Ink)
            {
                if (Input.isFuncName() && DstInfo.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::FuncPtr)
                {
                    Plan.Rank = ConversionRank::CallableOrPolymorphic;
                    Plan.Action = IdentityConversion{};
                    return Plan;
                }
                if (!Input.isFuncName() && SrcInfo.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::FuncPtr && DstInfo.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::Func)
                {
                    Plan.Rank = ConversionRank::CallableOrPolymorphic;
                    Plan.Action = hir::HirCastKind::FuncPtrToFuncValue;
                    return Plan;
                }
            }
        }

        if (EmitDiag)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Source, Span, formatTypeName(Session, TargetType), formatTypeName(Session, Input.Type));
        }
        return Plan;
    }

    std::optional<CheckedCastAction> ConversionChecker::checkCheckedCast(hir::TypeId TargetType, const CheckedExprResult& Input, core::SourceId Source, core::SourceRange Span) const
    {
        constexpr auto FormName = std::ranges::find(SpecialForms, WellKnownItemKind::CheckCastSpecialForm, &SpecialFormDescriptor::Kind)->Name;
        const auto& Target = Session.typeTable().get(TargetType);
        if (Target.Kind == hir::SemTypeKind::Void || Target.Kind == hir::SemTypeKind::Reference || hir::hasTypeFlag(Target.Flags, hir::TypeFlags::IsOpaqueFfi))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidCastForm>(Source, Span, FormName, formatTypeName(Session, TargetType));
            return std::nullopt;
        }
        INK_RETURN_IF(Input.IsDivergent, CheckedCastAction::Identity);
        if (Input.isNullPtr() || Input.untyped() != nullptr || Input.Type != TargetType)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), FormName);
            return std::nullopt;
        }
        const bool FunctionPointer = Target.Kind == hir::SemTypeKind::Function && Target.FuncSig != nullptr && hir::isSingleSlotFunction(*Target.FuncSig);
        return Target.Kind == hir::SemTypeKind::Pointer || FunctionPointer ? CheckedCastAction::RequireNonNull : CheckedCastAction::Identity;
    }

    std::optional<ConversionAction> ConversionChecker::checkExplicitCast(const SpecialFormDescriptor& Form, hir::TypeId TargetType, const CheckedExprResult& Input, core::SourceId Source, core::SourceRange Span) const
    {
        INK_RETURN_IF(!TargetType.valid() || TargetType == Session.typeTable().builtinError() || (!Input.IsDivergent && (!Input.Type.valid() || Input.Type == Session.typeTable().builtinError())), std::nullopt);

        const hir::SemType& DstInfo = Session.typeTable().get(TargetType);

        if (DstInfo.Kind == hir::SemTypeKind::Void || DstInfo.Kind == hir::SemTypeKind::Reference || hir::hasTypeFlag(DstInfo.Flags, hir::TypeFlags::IsOpaqueFfi))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidCastForm>(Source, Span, Form.Name, formatTypeName(Session, TargetType));
            return std::nullopt;
        }

        INK_RETURN_IF(Input.IsDivergent, IdentityConversion{});

        const hir::SemType& SrcInfo = Session.typeTable().get(Input.Type);

        if (Form.Kind == WellKnownItemKind::CastSpecialForm)
        {
            // Untyped int -> concrete integer truncates directly from 256-bit signed value!
            if (Input.isUntypedInt() && hir::isIntegerType(DstInfo))
            {
                const std::uint32_t DstBits = hir::integerBitWidth(DstInfo, Session.target());
                if (const auto Trunc = Input.untyped()->IntBits.truncate(DstBits); Trunc.has_value())
                {
                    INK_RETURN_IF(hir::isSignedIntegerType(DstInfo), Session.constValPool().intern(ComptimeValue::makeSignedInt(TargetType, *Trunc)));
                    return Session.constValPool().intern(ComptimeValue::makeUnsignedInt(TargetType, *Trunc));
                }
            }

            // Untyped float -> float narrows with rounding & range check.
            if (Input.isUntypedFloat() && hir::isFloatType(DstInfo))
            {
                UntypedNumericEvaluator NumEval(Session);
                INK_TRY_OPTIONAL_ASSIGN(const auto Narrowed, NumEval.narrowUntypedToConcrete(*Input.untyped(), TargetType, Source, Span, true));
                return Narrowed;
            }

            // Identity scalar cast (non-untyped, non-func-name). Per conv-redundant-cast, only Rvalue operands are redundant.
            if (Input.untyped() == nullptr && !Input.isFuncName() && Input.Type == TargetType)
            {
                if (Input.Category == hir::PlaceCategory::Rvalue && (hir::isNumericScalarType(SrcInfo) || SrcInfo.Kind == hir::SemTypeKind::Bool || SrcInfo.Kind == hir::SemTypeKind::Char))
                {
                    Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnRedundantCast>(Source, Span, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType));
                }
                return IdentityConversion{};
            }

            // Int <-> Int
            INK_RETURN_IF(hir::isIntegerType(SrcInfo) && hir::isIntegerType(DstInfo), hir::HirCastKind::IntExtendOrTrunc);
            // Float <-> Float
            INK_RETURN_IF(hir::isFloatType(SrcInfo) && hir::isFloatType(DstInfo), hir::HirCastKind::FloatExtendOrTrunc);
            // Int -> Float
            INK_RETURN_IF(hir::isIntegerType(SrcInfo) && hir::isFloatType(DstInfo), hir::HirCastKind::IntToFloat);
            // Float -> Int (saturating)
            INK_RETURN_IF(hir::isFloatType(SrcInfo) && hir::isIntegerType(DstInfo), hir::HirCastKind::FloatToIntSaturating);
            // Bool -> Int (Int -> Bool forbidden!)
            INK_RETURN_IF(SrcInfo.Kind == hir::SemTypeKind::Bool && hir::isIntegerType(DstInfo), hir::HirCastKind::BoolToInt);
            // Char -> Int
            INK_RETURN_IF(SrcInfo.Kind == hir::SemTypeKind::Char && hir::isIntegerType(DstInfo), hir::HirCastKind::CharToInt);
            // u8 -> Char
            INK_RETURN_IF(Input.Type == hir::TypeTable::builtin(hir::BuiltinType::U8) && DstInfo.Kind == hir::SemTypeKind::Char, hir::HirCastKind::U8ToChar);

            // Fall back to implicit conversions (nullptr -> ptr, *T -> *const T, etc.).
            const ConversionPlan Imp = checkImplicitConversion(Input, TargetType, Source, Span, false);
            INK_RETURN_IF(Imp.Rank != ConversionRank::Inviable, Imp.Action);

            Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), Form.Name);
            return std::nullopt;
        }

        if (Form.Kind == WellKnownItemKind::ConstCastSpecialForm)
        {
            INK_RETURN_IF(SrcInfo.Kind == hir::SemTypeKind::Pointer && DstInfo.Kind == hir::SemTypeKind::Pointer && SrcInfo.ElementType == DstInfo.ElementType, hir::HirCastKind::ExplicitConstCast);
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), Form.Name);
            return std::nullopt;
        }

        if (Form.Kind == WellKnownItemKind::PtrCastSpecialForm)
        {
            const bool SrcIsDataPtr = SrcInfo.Kind == hir::SemTypeKind::Pointer;
            const bool DstIsDataPtr = DstInfo.Kind == hir::SemTypeKind::Pointer;
            const bool SrcIsCAbiFn = SrcInfo.Kind == hir::SemTypeKind::Function && SrcInfo.FuncSig != nullptr && SrcInfo.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::Func && SrcInfo.FuncSig->Abi != hir::AbiKind::Ink;
            const bool DstIsCAbiFn = DstInfo.Kind == hir::SemTypeKind::Function && DstInfo.FuncSig != nullptr && DstInfo.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::Func && DstInfo.FuncSig->Abi != hir::AbiKind::Ink;

            if (SrcIsDataPtr && DstIsDataPtr)
            {
                if (SrcInfo.IsConstQual && !DstInfo.IsConstQual)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), Form.Name);
                    return std::nullopt;
                }
                return hir::HirCastKind::PtrBitCast;
            }
            INK_RETURN_IF(SrcIsCAbiFn && DstIsCAbiFn, hir::HirCastKind::PtrBitCast);
            constexpr auto U8 = hir::TypeTable::builtin(hir::BuiltinType::U8);
            const bool SamePtrWidths = Session.target().pointerByteWidth() == Session.target().functionPointerByteWidth();
            INK_RETURN_IF(SamePtrWidths && SrcIsDataPtr && SrcInfo.ElementType == U8 && DstIsCAbiFn, hir::HirCastKind::PtrBitCast);
            INK_RETURN_IF(SamePtrWidths && SrcIsCAbiFn && DstIsDataPtr && DstInfo.IsConstQual && DstInfo.ElementType == U8, hir::HirCastKind::PtrBitCast);
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), Form.Name);
            return std::nullopt;
        }

        if (Form.Kind == WellKnownItemKind::BitCastSpecialForm)
        {
            if (Input.untyped() != nullptr || Input.isNullPtr())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), Form.Name);
                return std::nullopt;
            }
            INK_RETURN_IF(canBitCast(SrcInfo, DstInfo), hir::HirCastKind::BitCast);
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), Form.Name);
            return std::nullopt;
        }

        Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidCastForm>(Source, Span, Form.Name, formatTypeName(Session, TargetType));
        return std::nullopt;
    }
} // namespace ink::sema
