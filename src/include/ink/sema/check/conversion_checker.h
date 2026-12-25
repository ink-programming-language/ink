#ifndef INK_SEMA_CHECK_CONVERSION_CHECKER_H
#define INK_SEMA_CHECK_CONVERSION_CHECKER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/types.h"
#include "ink/sema/check/checked_expr.h"

#include <cstdint>
#include <optional>
#include <variant>

namespace ink::sema
{
    class SemaSession;

    enum class CheckedCastAction : std::uint8_t
    {
        Identity,
        RequireNonNull,
    };

    enum class ConversionRank : std::uint8_t
    {
        Exact = 0,
        MutableToValue = 1,
        AddConst = 2,
        Literal = 3,
        CallableOrPolymorphic = 4,
        RetypedLiteral = 5,
        CVariadic = 6,
        Inviable = 255,
    };

    struct SpecialFormDescriptor;
    struct ConditionalConversion;
    struct IdentityConversion
    {
    };
    using ConversionAction = std::variant<IdentityConversion, hir::ConstValId, hir::HirCastKind, std::shared_ptr<const ConditionalConversion>>;

    struct ConditionalConversion
    {
            ConversionAction ThenAction;
            ConversionAction ElseAction;
    };

    struct ConversionPlan
    {
            ConversionRank Rank = ConversionRank::Inviable;
            ConversionAction Action;
    };

    class ConversionChecker final
    {
        public:
            explicit ConversionChecker(SemaSession& Session);

            ConversionPlan checkImplicitConversion(const CheckedExprResult& Input, hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span, bool EmitDiag = true) const;
            std::optional<CheckedCastAction> checkCheckedCast(hir::TypeId TargetType, const CheckedExprResult& Input, core::SourceId Source, core::SourceRange Span) const;
            std::optional<ConversionAction> checkExplicitCast(const SpecialFormDescriptor& Form, hir::TypeId TargetType, const CheckedExprResult& Input, core::SourceId Source, core::SourceRange Span) const;

            static bool isIntegerType(const hir::SemType& Info) noexcept;
            static bool isSignedIntegerType(const hir::SemType& Info) noexcept;
            static bool isUnsignedIntegerType(const hir::SemType& Info) noexcept;
            static bool isFloatType(const hir::SemType& Info) noexcept;
            static bool isNumericScalarType(const hir::SemType& Info) noexcept;

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
