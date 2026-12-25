#include "ink/sema/check/untyped_numeric.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <charconv>
#include <cmath>
#include <limits>
#include <string>

namespace ink::sema
{
    namespace
    {
        // from_chars reports both overflow and rounding to zero as out of range.
        // For a complete decimal token only the latter can have magnitude below one.
        bool magnitudeBelowOne(std::string_view Text) noexcept
        {
            if (Text.starts_with('-'))
            {
                Text.remove_prefix(1);
            }
            const auto ExponentAt = Text.find_first_of("eE");
            const auto Mantissa = Text.substr(0, ExponentAt);
            const auto First = Mantissa.find_first_of("123456789");
            if (First == std::string_view::npos)
            {
                return true;
            }
            const auto Dot = Mantissa.find('.');
            const auto WholeDigits = Dot == std::string_view::npos ? Mantissa.size() : Dot;
            const auto LeadingZeros = First - (First > WholeDigits ? 1U : 0U);
            std::size_t Magnitude = 0;
            bool Negative = false;
            if (ExponentAt != std::string_view::npos)
            {
                auto Exponent = Text.substr(ExponentAt + 1U);
                Negative = Exponent.starts_with('-');
                if (Negative || Exponent.starts_with('+'))
                {
                    Exponent.remove_prefix(1);
                }
                if (std::from_chars(Exponent.data(), Exponent.data() + Exponent.size(), Magnitude).ec == std::errc::result_out_of_range)
                {
                    return Negative;
                }
            }
            if (Negative)
            {
                return WholeDigits <= LeadingZeros || Magnitude >= WholeDigits - LeadingZeros;
            }
            return WholeDigits <= LeadingZeros && Magnitude <= LeadingZeros - WholeDigits;
        }

        template <typename Float>
        bool parseDecimal(std::string_view Text, Float& Value) noexcept
        {
            const auto* End = Text.data() + Text.size();
            const auto Result = std::from_chars(Text.data(), End, Value);
            if (Result.ptr != End)
            {
                return false;
            }
            if (Result.ec == std::errc::result_out_of_range && magnitudeBelowOne(Text))
            {
                Value = Text.starts_with('-') ? -Float{0} : Float{0};
                return true;
            }
            return Result.ec == std::errc{} && std::isfinite(Value);
        }

    } // namespace

    UntypedNumericEvaluator::UntypedNumericEvaluator(SemaSession& Session)
        : Session(Session)
    {
    }

    std::optional<UntypedNumericValue> UntypedNumericEvaluator::parseIntegerLiteral(std::string_view RawText, core::NumericBase Base, core::SourceId Source, core::SourceRange Span) const
    {
        auto Parsed = core::parseComptimeInteger(RawText, Base);
        if (!Parsed)
        {
            if (Parsed.error() == std::errc::result_out_of_range)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntOverflow256>(Source, Span, {}));
            }
            return std::nullopt;
        }

        UntypedNumericValue Result;
        Result.Kind = UntypedNumericKind::Int;
        Result.IntBits = std::move(*Parsed);
        return Result;
    }

    std::optional<UntypedNumericValue> UntypedNumericEvaluator::parseFloatLiteral(std::string_view RawText, core::SourceId Source, core::SourceRange Span) const
    {
        double Value = 0.0;
        if (!parseDecimal(RawText, Value))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN>(Source, Span, {}, "f64"));
            return std::nullopt;
        }

        UntypedNumericValue Result;
        Result.Kind = UntypedNumericKind::Float;
        Result.FloatVal = Value;
        Result.OriginalFloatLiteral = std::string(RawText);
        Result.IsSingleFloatLiteral = true;
        Result.IsNegatedFloatLiteral = false;
        return Result;
    }

    std::optional<UntypedNumericValue> UntypedNumericEvaluator::evalUnary(frontend::ast::UnaryOpKind Op, const UntypedNumericValue& Operand, core::SourceId Source, core::SourceRange Span) const
    {
        if (Operand.Kind == UntypedNumericKind::Int)
        {
            if (Op == frontend::ast::UnaryOpKind::Plus)
            {
                return Operand;
            }
            if (Op == frontend::ast::UnaryOpKind::Minus)
            {
                const auto Neg = Operand.IntBits.checkedNegateSigned();
                if (!Neg.has_value())
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntOverflow256>(Source, Span, {}));
                    return std::nullopt;
                }
                UntypedNumericValue Out;
                Out.Kind = UntypedNumericKind::Int;
                Out.IntBits = *Neg;
                return Out;
            }
            if (Op == frontend::ast::UnaryOpKind::BitNot)
            {
                UntypedNumericValue Out;
                Out.Kind = UntypedNumericKind::Int;
                Out.IntBits = Operand.IntBits.bitwiseNot();
                return Out;
            }
            return std::nullopt;
        }

        if (Op == frontend::ast::UnaryOpKind::Plus)
        {
            return Operand;
        }
        if (Op == frontend::ast::UnaryOpKind::Minus)
        {
            UntypedNumericValue Out = Operand;
            Out.FloatVal = -Operand.FloatVal;
            Out.IsNegatedFloatLiteral = !Operand.IsNegatedFloatLiteral;
            return Out;
        }
        return std::nullopt;
    }

    std::optional<UntypedNumericValue> UntypedNumericEvaluator::evalBinary(frontend::ast::BinaryOpKind Op, const UntypedNumericValue& Lhs, const UntypedNumericValue& Rhs, core::SourceId Source, core::SourceRange Span) const
    {
        if (Lhs.Kind == UntypedNumericKind::Int && Rhs.Kind == UntypedNumericKind::Int)
        {
            auto ReportSignedError = [&](core::SignedArithmeticError Err) -> std::optional<UntypedNumericValue>
            {
                switch (Err)
                {
                case core::SignedArithmeticError::Overflow:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntOverflow256>(Source, Span, {}));
                    break;
                case core::SignedArithmeticError::DivisionByZero:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntDivZeroOrNegShift>(Source, Span, {}, "division or remainder by zero"));
                    break;
                case core::SignedArithmeticError::NegativeShift:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntDivZeroOrNegShift>(Source, Span, {}, "negative shift count"));
                    break;
                case core::SignedArithmeticError::WidthMismatch:
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntOverflow256>(Source, Span, {}));
                    break;
                }
                return std::nullopt;
            };

            std::expected<core::IntegerBits, core::SignedArithmeticError> Checked = core::IntegerBits{};
            switch (Op)
            {
            case frontend::ast::BinaryOpKind::Add:
                Checked = Lhs.IntBits.checkedAddSigned(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::Sub:
                Checked = Lhs.IntBits.checkedSubSigned(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::Mul:
                Checked = Lhs.IntBits.checkedMulSigned(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::Div:
                Checked = Lhs.IntBits.checkedDivSigned(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::Mod:
                Checked = Lhs.IntBits.checkedRemSigned(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::ShiftLeft:
                Checked = Lhs.IntBits.checkedShiftLeftSigned(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::ShiftRight:
                Checked = Lhs.IntBits.checkedShiftRightSigned(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::BitAnd:
                Checked = *Lhs.IntBits.bitwiseAnd(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::BitOr:
                Checked = *Lhs.IntBits.bitwiseOr(Rhs.IntBits);
                break;
            case frontend::ast::BinaryOpKind::BitXor:
                Checked = *Lhs.IntBits.bitwiseXor(Rhs.IntBits);
                break;
            default:
                return std::nullopt;
            }
            if (!Checked.has_value())
            {
                return ReportSignedError(Checked.error());
            }
            UntypedNumericValue Out;
            Out.Kind = UntypedNumericKind::Int;
            Out.IntBits = *Checked;
            return Out;
        }

        if (Lhs.Kind != Rhs.Kind)
        {
            return std::nullopt;
        }
        const double L = Lhs.FloatVal;
        const double R = Rhs.FloatVal;

        double Result = 0.0;
        switch (Op)
        {
        case frontend::ast::BinaryOpKind::Add:
            Result = L + R;
            break;
        case frontend::ast::BinaryOpKind::Sub:
            Result = L - R;
            break;
        case frontend::ast::BinaryOpKind::Mul:
            Result = L * R;
            break;
        case frontend::ast::BinaryOpKind::Div:
            Result = L / R;
            break;
        default:
            return std::nullopt;
        }

        if (!std::isfinite(Result))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedFloatInvalidArithmetic>(Source, Span, {}));
            return std::nullopt;
        }

        UntypedNumericValue Out;
        Out.Kind = UntypedNumericKind::Float;
        Out.FloatVal = Result;
        Out.IsSingleFloatLiteral = false;
        return Out;
    }

    std::optional<bool> UntypedNumericEvaluator::evalComparison(frontend::ast::BinaryOpKind Op, const UntypedNumericValue& Lhs, const UntypedNumericValue& Rhs, core::SourceId, core::SourceRange) const
    {
        if (Lhs.Kind == UntypedNumericKind::Int && Rhs.Kind == UntypedNumericKind::Int)
        {
            const std::optional<std::strong_ordering> Cmp = Lhs.IntBits.compareSigned(Rhs.IntBits);
            if (!Cmp.has_value())
            {
                return std::nullopt;
            }
            switch (Op)
            {
            case frontend::ast::BinaryOpKind::Equal:
                return *Cmp == std::strong_ordering::equal;
            case frontend::ast::BinaryOpKind::NotEqual:
                return *Cmp != std::strong_ordering::equal;
            case frontend::ast::BinaryOpKind::Less:
                return *Cmp == std::strong_ordering::less;
            case frontend::ast::BinaryOpKind::LessEqual:
                return *Cmp == std::strong_ordering::less || *Cmp == std::strong_ordering::equal;
            case frontend::ast::BinaryOpKind::Greater:
                return *Cmp == std::strong_ordering::greater;
            case frontend::ast::BinaryOpKind::GreaterEqual:
                return *Cmp == std::strong_ordering::greater || *Cmp == std::strong_ordering::equal;
            default:
                return std::nullopt;
            }
        }

        if (Lhs.Kind != Rhs.Kind)
        {
            return std::nullopt;
        }
        const double L = Lhs.FloatVal;
        const double R = Rhs.FloatVal;

        switch (Op)
        {
        case frontend::ast::BinaryOpKind::Equal:
            return L == R;
        case frontend::ast::BinaryOpKind::NotEqual:
            return L != R;
        case frontend::ast::BinaryOpKind::Less:
            return L < R;
        case frontend::ast::BinaryOpKind::LessEqual:
            return L <= R;
        case frontend::ast::BinaryOpKind::Greater:
            return L > R;
        case frontend::ast::BinaryOpKind::GreaterEqual:
            return L >= R;
        default:
            return std::nullopt;
        }
    }

    hir::TypeId UntypedNumericEvaluator::defaultConcreteTypeFor(UntypedNumericKind Kind) const noexcept
    {
        if (Kind == UntypedNumericKind::Int)
        {
            return Session.typeTable().builtinInt(64U, true);
        }
        return Session.typeTable().builtinFloat(64U);
    }

    std::optional<hir::ConstValId> UntypedNumericEvaluator::narrowUntypedToConcrete(const UntypedNumericValue& Value, std::optional<hir::TypeId> ExplicitTarget, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        const bool IsDefaultLanding = !ExplicitTarget.has_value();
        const hir::TypeId Target = ExplicitTarget.value_or(defaultConcreteTypeFor(Value.Kind));
        const hir::SemType& TargetInfo = Session.typeTable().get(Target);

        if (Value.Kind == UntypedNumericKind::Int)
        {
            std::uint32_t TargetBits = 0U;
            bool TargetSigned = false;
            if (TargetInfo.Kind == hir::SemTypeKind::Int)
            {
                TargetBits = TargetInfo.BitWidth;
                TargetSigned = true;
            }
            else if (TargetInfo.Kind == hir::SemTypeKind::UInt)
            {
                TargetBits = TargetInfo.BitWidth;
                TargetSigned = false;
            }
            else if (TargetInfo.Kind == hir::SemTypeKind::ISize)
            {
                TargetBits = static_cast<std::uint32_t>(Session.target().pointerWidth());
                TargetSigned = true;
            }
            else if (TargetInfo.Kind == hir::SemTypeKind::USize)
            {
                TargetBits = static_cast<std::uint32_t>(Session.target().pointerWidth());
                TargetSigned = false;
            }
            else
            {
                return std::nullopt;
            }

            const bool Fits = TargetSigned ? Value.IntBits.fitsSigned(TargetBits) : (!Value.IntBits.isNegative() && Value.IntBits.fitsUnsigned(TargetBits));
            if (!Fits)
            {
                if (EmitDiag)
                {
                    if (IsDefaultLanding)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow>(Source, Span, {}));
                    }
                    else
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedIntOutOfRangeForTarget>(Source, Span, {}, Value.IntBits.toDecimalString(true), hir::TypeTable::builtinName(TargetInfo)));
                    }
                }
                return std::nullopt;
            }

            const std::optional<core::IntegerBits> Truncated = Value.IntBits.truncate(TargetBits);
            if (!Truncated.has_value())
            {
                return std::nullopt;
            }
            if (TargetSigned)
            {
                return Session.constValPool().intern(ComptimeValue::makeSignedInt(Target, *Truncated));
            }
            return Session.constValPool().intern(ComptimeValue::makeUnsignedInt(Target, *Truncated));
        }

        if (TargetInfo.Kind != hir::SemTypeKind::Float32 && TargetInfo.Kind != hir::SemTypeKind::Float64)
        {
            return std::nullopt;
        }

        if (TargetInfo.Kind == hir::SemTypeKind::Float32)
        {
            float F32 = 0.0F;
            if (Value.IsSingleFloatLiteral && !Value.OriginalFloatLiteral.empty())
            {
                const std::string Lit = Value.IsNegatedFloatLiteral ? ("-" + Value.OriginalFloatLiteral) : Value.OriginalFloatLiteral;
                if (!parseDecimal(Lit, F32))
                {
                    if (EmitDiag)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN>(Source, Span, {}, "f32"));
                    }
                    return std::nullopt;
                }
            }
            else
            {
                F32 = static_cast<float>(Value.FloatVal);
                if (!std::isfinite(F32))
                {
                    if (EmitDiag)
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN>(Source, Span, {}, "f32"));
                    }
                    return std::nullopt;
                }
            }
            return Session.constValPool().intern(ComptimeValue::makeFloat32(Target, F32));
        }

        if (!std::isfinite(Value.FloatVal))
        {
            if (EmitDiag)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN>(Source, Span, {}, "f64"));
            }
            return std::nullopt;
        }
        return Session.constValPool().intern(ComptimeValue::makeFloat64(Target, Value.FloatVal));
    }
} // namespace ink::sema
