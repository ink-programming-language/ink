#ifndef INK_SEMA_CHECK_CONVERSION_CHECKER_H
#define INK_SEMA_CHECK_CONVERSION_CHECKER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/types.h"
#include "ink/sema/check/checked_expr.h"

#include <cstdint>
#include <optional>
#include <span>
#include <variant>

namespace ink::sema
{
    class SemaSession;

    enum class CheckedCastAction : std::uint8_t
    {
        Identity,
        RequireNonNull,
        DynamicCheckCast,
    };

    enum class DynamicReachability : std::uint8_t
    {
        Unreachable,
        AlwaysTrue,
        RuntimeCheck,
    };

    enum class ConversionRank : std::uint8_t
    {
        Exact = 0,
        MutableToValue = 1,
        AddConst = 2,
        Literal = 3,
        CallableOrPolymorphic = 4,
        PolymorphicAddConst = 5,
        RetypedExact = 6,
        RetypedMutableToValue = 7,
        RetypedAddConst = 8,
        RetypedLiteral = 9,
        RetypedCallableOrPolymorphic = 10,
        RetypedPolymorphicAddConst = 11,
        CVariadic = 12,
        Inviable = 255,
    };

    constexpr ConversionRank retypedRank(ConversionRank Inner) noexcept
    {
        switch (Inner)
        {
        case ConversionRank::Exact:
            return ConversionRank::RetypedExact;
        case ConversionRank::MutableToValue:
            return ConversionRank::RetypedMutableToValue;
        case ConversionRank::AddConst:
            return ConversionRank::RetypedAddConst;
        case ConversionRank::Literal:
            return ConversionRank::RetypedLiteral;
        case ConversionRank::CallableOrPolymorphic:
            return ConversionRank::RetypedCallableOrPolymorphic;
        case ConversionRank::PolymorphicAddConst:
            return ConversionRank::RetypedPolymorphicAddConst;
        default:
            return Inner;
        }
    }

    struct SpecialFormDescriptor;
    struct ConditionalConversion;
    struct IdentityConversion
    {
    };
    struct ShiftConversion
    {
            hir::ConstValId LeftValue;
    };
    struct FunctionSelection
    {
            hir::DefId Def;
    };
    using ConversionAction = std::variant<IdentityConversion, ShiftConversion, FunctionSelection, hir::ConstValId, hir::HirCastKind, std::shared_ptr<const ConditionalConversion>>;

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
            ConversionPlan checkRefBinding(const CheckedExprResult& Value, hir::TypeId RefType, core::SourceId Source, core::SourceRange Span, bool EmitDiag = true) const;
            bool checkMutableRefBinding(const CheckedExprResult& Value, hir::TypeId ElementType, core::SourceId Source, core::SourceRange Span, bool EmitDiag = true) const;
            std::optional<CheckedCastAction> checkCheckedCast(hir::TypeId TargetType, const CheckedExprResult& Input, core::SourceId Source, core::SourceRange Span, bool InGenericInstantiation = false) const;
            std::optional<ConversionAction> checkExplicitCast(const SpecialFormDescriptor& Form, hir::TypeId TargetType, const CheckedExprResult& Input, core::SourceId Source, core::SourceRange Span, bool InGenericInstantiation = false) const;

            static bool isDerivedClassOf(const SemaSession& Session, hir::TypeId Derived, hir::TypeId Base) noexcept;
            static bool implementsInterface(const SemaSession& Session, hir::TypeId Type, hir::TypeId Iface) noexcept;
            static bool isFinalClass(const SemaSession& Session, hir::TypeId Type) noexcept;
            static DynamicReachability checkDynamicRelation(const SemaSession& Session, hir::TypeId SourceElem, hir::TypeId TargetElem) noexcept;
            static std::optional<hir::HirCastKind> polymorphicUpcastKind(const SemaSession& Session, hir::TypeId SourceElem, hir::TypeId TargetElem) noexcept;

        private:
            ConversionPlan selectFunction(std::span<const hir::DefId> Candidates, hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const;
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
