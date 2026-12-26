#ifndef INK_SEMA_CHECK_UNTYPED_NUMERIC_H
#define INK_SEMA_CHECK_UNTYPED_NUMERIC_H

#include "ink/core/numeric/integer_bits.h"
#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/types.h"
#include "ink/sema/comptime/comptime_value.h"

#include <optional>
#include <string>
#include <string_view>

namespace ink::sema
{
    class SemaSession;

    enum class UntypedNumericKind : std::uint8_t
    {
        Int,
        Float,
    };

    struct UntypedNumericValue
    {
            UntypedNumericKind Kind = UntypedNumericKind::Int;
            core::IntegerBits IntBits;
            double FloatVal = 0.0;
            std::string OriginalFloatLiteral;
            bool IsSingleFloatLiteral = false;
            bool IsNegatedFloatLiteral = false;
    };

    class UntypedNumericEvaluator final
    {
        public:
            // Exact width used for Ink untyped comptime_int intermediate arithmetic.
            static constexpr std::uint32_t ComptimeIntBitWidth = 256U;
            static constexpr auto DefaultInt = hir::BuiltinType::I64;
            static constexpr auto DefaultFloat = hir::BuiltinType::F64;

            explicit UntypedNumericEvaluator(SemaSession& Session);

            std::optional<UntypedNumericValue> parseIntegerLiteral(std::string_view RawText, core::NumericBase Base, core::SourceId Source, core::SourceRange Span) const;
            std::optional<UntypedNumericValue> parseFloatLiteral(std::string_view RawText, core::SourceId Source, core::SourceRange Span) const;

            std::optional<UntypedNumericValue> evalUnary(frontend::ast::UnaryOpKind Op, const UntypedNumericValue& Operand, core::SourceId Source, core::SourceRange Span) const;
            std::optional<UntypedNumericValue> evalBinary(frontend::ast::BinaryOpKind Op, const UntypedNumericValue& Lhs, const UntypedNumericValue& Rhs, core::SourceId Source, core::SourceRange Span) const;
            std::optional<bool> evalComparison(frontend::ast::BinaryOpKind Op, const UntypedNumericValue& Lhs, const UntypedNumericValue& Rhs, core::SourceId Source, core::SourceRange Span) const;

            static bool fitsDefault(const UntypedNumericValue& Value) noexcept
            {
                return Value.Kind != UntypedNumericKind::Int || Value.IntBits.fitsSigned(hir::describeBuiltin(DefaultInt).FixedWidth);
            }

            hir::TypeId defaultConcreteTypeFor(UntypedNumericKind Kind) const noexcept;
            std::optional<hir::ConstValId> narrowUntypedToConcrete(const UntypedNumericValue& Value, std::optional<hir::TypeId> ExplicitTarget, core::SourceId Source, core::SourceRange Span, bool EmitDiag = true) const;

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
