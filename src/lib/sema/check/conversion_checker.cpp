#include "ink/sema/check/conversion_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <string>

namespace ink::sema
{
    namespace
    {
        int bitCastWidthGroup(const hir::SemType& Info) noexcept
        {
            if (Info.Kind == hir::SemTypeKind::Int || Info.Kind == hir::SemTypeKind::UInt)
            {
                return static_cast<int>(Info.BitWidth);
            }
            if (Info.Kind == hir::SemTypeKind::Float32)
            {
                return 32;
            }
            if (Info.Kind == hir::SemTypeKind::Float64)
            {
                return 64;
            }
            if (Info.Kind == hir::SemTypeKind::ISize || Info.Kind == hir::SemTypeKind::USize)
            {
                return -1; // Separate pointer-sized group: isize <-> usize only!
            }
            return 0;
        }

        bool hasStandaloneDefaultType(const CheckedExprResult& Expr) noexcept
        {
            if (Expr.IsDivergent)
            {
                return true;
            }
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
                return hasStandaloneDefaultType(Branch->ThenValue) && hasStandaloneDefaultType(Branch->ElseValue);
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
        if (Value.IsDivergent)
        {
            return true;
        }
        if (Value.Category != hir::PlaceCategory::MutablePlace)
        {
            if (EmitDiag)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Source, Span, {}, "mutable reference requires a mutable place"));
            }
            return false;
        }
        if (Value.Type != ElementType)
        {
            if (EmitDiag)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeMismatch>(Source, Span, {}, formatTypeName(Session, ElementType), formatTypeName(Session, Value.Type)));
            }
            return false;
        }
        return true;
    }

    ConversionPlan ConversionChecker::checkImplicitConversion(const CheckedExprResult& Input, hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        ConversionPlan Plan;
        if (Input.IsDivergent)
        {
            Plan.Rank = ConversionRank::Exact;
            return Plan;
        }
        if (!Input.Type.valid() || !TargetType.valid())
        {
            return Plan;
        }
        if (Input.Type == Session.typeTable().builtinError() || TargetType == Session.typeTable().builtinError())
        {
            Plan.Rank = ConversionRank::Exact;
            return Plan;
        }

        const hir::SemType& SrcInfo = Session.typeTable().get(Input.Type);
        const hir::SemType& DstInfo = Session.typeTable().get(TargetType);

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

        // 4. Function name / func_ptr -> Function value conversions.
        if (SrcInfo.Kind == hir::SemTypeKind::Function && DstInfo.Kind == hir::SemTypeKind::Function && SrcInfo.FuncSig != nullptr && DstInfo.FuncSig != nullptr)
        {
            const bool SameParams = SrcInfo.FuncSig->Params.size() == DstInfo.FuncSig->Params.size() && std::equal(SrcInfo.FuncSig->Params.begin(), SrcInfo.FuncSig->Params.end(), DstInfo.FuncSig->Params.begin());
            const bool SameSig = SrcInfo.FuncSig->Abi == DstInfo.FuncSig->Abi && SrcInfo.FuncSig->IsCVariadic == DstInfo.FuncSig->IsCVariadic && SrcInfo.FuncSig->ReturnType == DstInfo.FuncSig->ReturnType && SameParams;
            if (SameSig && DstInfo.FuncSig->Abi == hir::AbiKind::Ink)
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
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeMismatch>(Source, Span, {}, formatTypeName(Session, TargetType), formatTypeName(Session, Input.Type)));
        }
        return Plan;
    }

    std::optional<CheckedCastAction> ConversionChecker::checkCheckedCast(hir::TypeId TargetType, const CheckedExprResult& Input, core::SourceId Source, core::SourceRange Span) const
    {
        const auto& Target = Session.typeTable().get(TargetType);
        if (Target.Kind == hir::SemTypeKind::Void || Target.Kind == hir::SemTypeKind::Reference || hir::hasTypeFlag(Target.Flags, hir::TypeFlags::IsOpaqueFfi))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCastForm>(Source, Span, {}, "checkCast", formatTypeName(Session, TargetType)));
            return std::nullopt;
        }
        if (Input.IsDivergent)
        {
            return CheckedCastAction::Identity;
        }
        if (Input.isNullPtr() || Input.untyped() != nullptr || Input.Type != TargetType)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, {}, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), "checkCast"));
            return std::nullopt;
        }
        const bool FunctionPointer = Target.Kind == hir::SemTypeKind::Function && Target.FuncSig != nullptr && hir::isSingleSlotFunction(*Target.FuncSig);
        return Target.Kind == hir::SemTypeKind::Pointer || FunctionPointer ? CheckedCastAction::RequireNonNull : CheckedCastAction::Identity;
    }

    std::optional<ConversionAction> ConversionChecker::checkExplicitCast(const SpecialFormDescriptor& Form, hir::TypeId TargetType, const CheckedExprResult& Input, core::SourceId Source, core::SourceRange Span) const
    {
        if (!TargetType.valid() || TargetType == Session.typeTable().builtinError() || (!Input.IsDivergent && (!Input.Type.valid() || Input.Type == Session.typeTable().builtinError())))
        {
            return std::nullopt;
        }

        const hir::SemType& DstInfo = Session.typeTable().get(TargetType);

        if (DstInfo.Kind == hir::SemTypeKind::Void || DstInfo.Kind == hir::SemTypeKind::Reference || hir::hasTypeFlag(DstInfo.Flags, hir::TypeFlags::IsOpaqueFfi))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCastForm>(Source, Span, {}, std::string(Form.Name), formatTypeName(Session, TargetType)));
            return std::nullopt;
        }

        if (Input.IsDivergent)
        {
            return IdentityConversion{};
        }

        const hir::SemType& SrcInfo = Session.typeTable().get(Input.Type);

        if (Form.Kind == WellKnownItemKind::CastSpecialForm)
        {
            // Untyped int -> concrete integer truncates directly from 256-bit signed value!
            if (Input.isUntypedInt() && hir::isIntegerType(DstInfo))
            {
                const std::uint32_t DstBits = hir::integerBitWidth(DstInfo, Session.target());
                if (const auto Trunc = Input.untyped()->IntBits.truncate(DstBits); Trunc.has_value())
                {
                    if (hir::isSignedIntegerType(DstInfo))
                    {
                        return Session.constValPool().intern(ComptimeValue::makeSignedInt(TargetType, *Trunc));
                    }
                    else
                    {
                        return Session.constValPool().intern(ComptimeValue::makeUnsignedInt(TargetType, *Trunc));
                    }
                }
            }

            // Untyped float -> float narrows with rounding & range check.
            if (Input.isUntypedFloat() && hir::isFloatType(DstInfo))
            {
                UntypedNumericEvaluator NumEval(Session);
                if (const auto Narrowed = NumEval.narrowUntypedToConcrete(*Input.untyped(), TargetType, Source, Span, true); Narrowed.has_value())
                {
                    return *Narrowed;
                }
                return std::nullopt;
            }

            // Identity scalar cast (non-untyped, non-func-name). Per conv-redundant-cast, only Rvalue operands are redundant.
            if (Input.untyped() == nullptr && !Input.isFuncName() && Input.Type == TargetType)
            {
                if (Input.Category == hir::PlaceCategory::Rvalue && (hir::isNumericScalarType(SrcInfo) || SrcInfo.Kind == hir::SemTypeKind::Bool || SrcInfo.Kind == hir::SemTypeKind::Char))
                {
                    static_cast<void>(Session.diagEmitter().emitWarning<core::DiagnosticKind::SemaWarnRedundantCast>(Source, Span, {}, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType)));
                }
                return IdentityConversion{};
            }

            // Int <-> Int
            if (hir::isIntegerType(SrcInfo) && hir::isIntegerType(DstInfo))
            {
                return hir::HirCastKind::IntExtendOrTrunc;
            }
            // Float <-> Float
            if (hir::isFloatType(SrcInfo) && hir::isFloatType(DstInfo))
            {
                return hir::HirCastKind::FloatExtendOrTrunc;
            }
            // Int -> Float
            if (hir::isIntegerType(SrcInfo) && hir::isFloatType(DstInfo))
            {
                return hir::HirCastKind::IntToFloat;
            }
            // Float -> Int (saturating)
            if (hir::isFloatType(SrcInfo) && hir::isIntegerType(DstInfo))
            {
                return hir::HirCastKind::FloatToIntSaturating;
            }
            // Bool -> Int (Int -> Bool forbidden!)
            if (SrcInfo.Kind == hir::SemTypeKind::Bool && hir::isIntegerType(DstInfo))
            {
                return hir::HirCastKind::BoolToInt;
            }
            // Char -> Int
            if (SrcInfo.Kind == hir::SemTypeKind::Char && hir::isIntegerType(DstInfo))
            {
                return hir::HirCastKind::CharToInt;
            }
            // u8 -> Char
            if (SrcInfo.Kind == hir::SemTypeKind::UInt && SrcInfo.BitWidth == 8U && DstInfo.Kind == hir::SemTypeKind::Char)
            {
                return hir::HirCastKind::U8ToChar;
            }

            // Fall back to implicit conversions (nullptr -> ptr, *T -> *const T, etc.).
            const ConversionPlan Imp = checkImplicitConversion(Input, TargetType, Source, Span, false);
            if (Imp.Rank != ConversionRank::Inviable)
            {
                return Imp.Action;
            }

            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, {}, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), std::string(Form.Name)));
            return std::nullopt;
        }

        if (Form.Kind == WellKnownItemKind::ConstCastSpecialForm)
        {
            if (SrcInfo.Kind == hir::SemTypeKind::Pointer && DstInfo.Kind == hir::SemTypeKind::Pointer && SrcInfo.ElementType == DstInfo.ElementType)
            {
                return hir::HirCastKind::ExplicitConstCast;
            }
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, {}, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), std::string(Form.Name)));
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
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, {}, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), std::string(Form.Name)));
                    return std::nullopt;
                }
                return hir::HirCastKind::PtrBitCast;
            }
            if (SrcIsCAbiFn && DstIsCAbiFn)
            {
                return hir::HirCastKind::PtrBitCast;
            }
            const hir::TypeId U8 = Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned);
            const bool SamePtrWidths = Session.target().pointerByteWidth() == Session.target().functionPointerByteWidth();
            if (SamePtrWidths && SrcIsDataPtr && SrcInfo.ElementType == U8 && DstIsCAbiFn)
            {
                return hir::HirCastKind::PtrBitCast;
            }
            if (SamePtrWidths && SrcIsCAbiFn && DstIsDataPtr && DstInfo.IsConstQual && DstInfo.ElementType == U8)
            {
                return hir::HirCastKind::PtrBitCast;
            }
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, {}, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), std::string(Form.Name)));
            return std::nullopt;
        }

        if (Form.Kind == WellKnownItemKind::BitCastSpecialForm)
        {
            if (Input.untyped() != nullptr || Input.isNullPtr())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, {}, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), std::string(Form.Name)));
                return std::nullopt;
            }
            const int SrcGroup = bitCastWidthGroup(SrcInfo);
            const int DstGroup = bitCastWidthGroup(DstInfo);
            if (SrcGroup != 0 && SrcGroup == DstGroup)
            {
                return hir::HirCastKind::BitCast;
            }
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaIllegalCastConversion>(Source, Span, {}, formatTypeName(Session, Input.Type), formatTypeName(Session, TargetType), std::string(Form.Name)));
            return std::nullopt;
        }

        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidCastForm>(Source, Span, {}, std::string(Form.Name), formatTypeName(Session, TargetType)));
        return std::nullopt;
    }
} // namespace ink::sema
