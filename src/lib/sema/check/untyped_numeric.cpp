#include "ink/sema/check/untyped_numeric.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/float_text.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <charconv>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace ink::sema
{
    namespace
    {
        // Decimal parsing reports both overflow and rounding to zero as out of range.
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
            INK_RETURN_IF(First == std::string_view::npos, true);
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
                INK_RETURN_IF(std::from_chars(Exponent.data(), Exponent.data() + Exponent.size(), Magnitude).ec == std::errc::result_out_of_range, Negative);
            }
            INK_RETURN_IF(Negative, WholeDigits <= LeadingZeros || Magnitude >= WholeDigits - LeadingZeros);
            return WholeDigits <= LeadingZeros && Magnitude <= LeadingZeros - WholeDigits;
        }

        template <typename Float>
        bool parseDecimal(std::string_view Text, Float& Value) noexcept
        {
            const auto Result = core::parseDecimalFloat<Float>(Text);
            if (Result)
            {
                Value = *Result;
                return true;
            }
            if (Result.error() == std::errc::result_out_of_range && magnitudeBelowOne(Text))
            {
                Value = Text.starts_with('-') ? -Float{0} : Float{0};
                return true;
            }
            return false;
        }

    } // namespace

    UntypedNumericEvaluator::UntypedNumericEvaluator(SemaSession& Session)
        : Session(Session)
    {
    }

    std::optional<UntypedNumericValue> UntypedNumericEvaluator::parseIntegerLiteral(std::string_view RawText, core::NumericBase Base, core::SourceId Source, core::SourceRange Span) const
    {
        auto Parsed = core::IntegerBits::parseUnsigned(ComptimeIntBitWidth, RawText, Base);
        if (!Parsed || Parsed->isNegative())
        {
            if ((!Parsed && Parsed.error() == std::errc::result_out_of_range) || (Parsed && Parsed->isNegative()))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedIntOverflow256>(Source, Span);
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
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN>(Source, Span, hir::describeBuiltin(DefaultFloat).Name);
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
            INK_RETURN_IF(Op == frontend::ast::UnaryOpKind::Plus, Operand);
            if (Op == frontend::ast::UnaryOpKind::Minus)
            {
                const auto Neg = Operand.IntBits.checkedNegateSigned();
                if (!Neg.has_value())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedIntOverflow256>(Source, Span);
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

        INK_RETURN_IF(Op == frontend::ast::UnaryOpKind::Plus, Operand);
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
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedIntOverflow256>(Source, Span);
                    break;
                case core::SignedArithmeticError::DivisionByZero:
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedIntDivZeroOrNegShift>(Source, Span, "division or remainder by zero");
                    break;
                case core::SignedArithmeticError::NegativeShift:
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedIntDivZeroOrNegShift>(Source, Span, "negative shift count");
                    break;
                case core::SignedArithmeticError::WidthMismatch:
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedIntOverflow256>(Source, Span);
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
            INK_RETURN_IF(!Checked.has_value(), ReportSignedError(Checked.error()));
            UntypedNumericValue Out;
            Out.Kind = UntypedNumericKind::Int;
            Out.IntBits = *Checked;
            return Out;
        }

        INK_RETURN_IF(Lhs.Kind != Rhs.Kind, std::nullopt);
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
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedFloatInvalidArithmetic>(Source, Span);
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
            INK_TRY_OPTIONAL_ASSIGN(const auto Cmp, Lhs.IntBits.compareSigned(Rhs.IntBits));
            return evalOrdering(Op, Cmp);
        }
        INK_RETURN_IF(Lhs.Kind != Rhs.Kind, std::nullopt);
        return evalOrdering(Op, Lhs.FloatVal <=> Rhs.FloatVal);
    }

    hir::TypeId UntypedNumericEvaluator::defaultConcreteTypeFor(UntypedNumericKind Kind) const noexcept
    {
        return hir::TypeTable::builtin(Kind == UntypedNumericKind::Int ? DefaultInt : DefaultFloat);
    }

    std::optional<hir::ConstValId> UntypedNumericEvaluator::narrowUntypedToConcrete(const UntypedNumericValue& Value, std::optional<hir::TypeId> ExplicitTarget, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const
    {
        const bool IsDefaultLanding = !ExplicitTarget.has_value();
        const hir::TypeId Target = ExplicitTarget.value_or(defaultConcreteTypeFor(Value.Kind));
        const hir::SemType& TargetInfo = Session.typeTable().get(Target);

        if (Value.Kind == UntypedNumericKind::Int)
        {
            INK_RETURN_IF(!hir::isIntegerType(TargetInfo), std::nullopt);
            const std::uint32_t TargetBits = hir::integerBitWidth(TargetInfo, Session.target());
            const bool TargetSigned = hir::isSignedIntegerType(TargetInfo);

            const bool Fits = TargetSigned ? Value.IntBits.fitsSigned(TargetBits) : (!Value.IntBits.isNegative() && Value.IntBits.fitsUnsigned(TargetBits));
            if (!Fits)
            {
                if (EmitDiag)
                {
                    if (IsDefaultLanding)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow>(Source, Span);
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedIntOutOfRangeForTarget>(Source, Span, Value.IntBits.toDecimalString(true), hir::TypeTable::builtinName(TargetInfo));
                    }
                }
                return std::nullopt;
            }

            INK_TRY_OPTIONAL_ASSIGN(auto Truncated, Value.IntBits.truncate(TargetBits));
            INK_RETURN_IF(TargetSigned, Session.constValPool().intern(ComptimeValue::makeSignedInt(Target, std::move(Truncated))));
            return Session.constValPool().intern(ComptimeValue::makeUnsignedInt(Target, std::move(Truncated)));
        }

        INK_RETURN_IF(!hir::isFloatType(TargetInfo), std::nullopt);

        const auto FloatOverflow = [&]()
        {
            if (EmitDiag)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN>(Source, Span, hir::TypeTable::builtinName(TargetInfo));
            }
            return std::nullopt;
        };
        if (TargetInfo.Kind == hir::SemTypeKind::Float32)
        {
            float F32 = 0.0F;
            if (Value.IsSingleFloatLiteral && !Value.OriginalFloatLiteral.empty())
            {
                const std::string Lit = Value.IsNegatedFloatLiteral ? ("-" + Value.OriginalFloatLiteral) : Value.OriginalFloatLiteral;
                INK_RETURN_IF(!parseDecimal(Lit, F32), FloatOverflow());
            }
            else
            {
                F32 = static_cast<float>(Value.FloatVal);
                INK_RETURN_IF(!std::isfinite(F32), FloatOverflow());
            }
            return Session.constValPool().intern(ComptimeValue::makeFloat32(Target, F32));
        }

        INK_RETURN_IF(!std::isfinite(Value.FloatVal), FloatOverflow());
        return Session.constValPool().intern(ComptimeValue::makeFloat64(Target, Value.FloatVal));
    }
} // namespace ink::sema
