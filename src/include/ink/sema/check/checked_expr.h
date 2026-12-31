#ifndef INK_SEMA_CHECK_CHECKED_EXPR_H
#define INK_SEMA_CHECK_CHECKED_EXPR_H

#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/hir_expr.h"
#include "ink/sema/check/untyped_numeric.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

namespace ink::frontend::ast
{
    class BinaryExpr;
}

namespace ink::sema
{
    struct ConditionalArgument;
    struct ShiftArgument;

    // A folded runtime operation may trap. Only a required constant evaluation
    // that reaches this operation turns it into a compile-time error.
    struct ConstantTrap
    {
            hir::HirTrapKind Kind;
            core::SourceRange Span;
    };

    // A single method declaration may contribute several instantiated signatures.
    struct CandidateHosts
    {
            std::unordered_map<hir::DefId, std::vector<const hir::MonomorphKey*>, hir::DefIdHash> Instances;

            void add(hir::DefId Def, const hir::MonomorphKey* Key)
            {
                auto& Hosts = Instances[Def];
                if (!std::ranges::contains(Hosts, Key))
                {
                    Hosts.push_back(Key);
                }
            }

            const hir::MonomorphKey* first(hir::DefId Def, const hir::MonomorphKey* Fallback = nullptr) const
            {
                const auto It = Instances.find(Def);
                return It == Instances.end() ? Fallback : It->second.front();
            }

            static std::vector<hir::ResolvedMethodRef> bind(std::span<const hir::DefId> Layer, const CandidateHosts* Hosts, const hir::MonomorphKey* Fallback);
    };

    struct CheckedExprResult
    {
            struct Error
            {
            };
            struct NullLiteral
            {
            };
            enum class PointerMethod
            {
                Addr,
                FromAddr,
                Add,
            };
            using OverloadSet = std::vector<hir::DefId>;
            using Conditional = std::shared_ptr<const ConditionalArgument>;
            using Shift = std::shared_ptr<const ShiftArgument>;

            hir::TypeId Type;
            hir::PlaceCategory Category = hir::PlaceCategory::Rvalue;
            std::variant<Error, const hir::HirExpr*, UntypedNumericValue, NullLiteral, OverloadSet, Conditional, Shift, PointerMethod> Payload;
            std::optional<hir::ConstValId> ConstValue;
            std::optional<ConstantTrap> Trap;
            // An inline comptime argument crosses into runtime only after its parameter type is known.
            std::optional<core::SourceRange> PendingMaterialization;
            // Only a consumer that actually acquires a value can prove that
            // removing the move will not turn a temporary into a borrow.
            std::optional<core::SourceRange> RedundantMove;
            bool IsExplicitMove = false;
            bool IsDivergent = false;
            bool BypassVirtualDispatch = false;
            hir::TypeId QualifiedReceiverType;
            const hir::HirExpr* Receiver = nullptr;
            std::vector<OverloadSet> FallbackLayers;
            std::optional<hir::DefId> GenericTypeDef;
            bool IsGenericTypeMember = false;
            const hir::MonomorphKey* HostInstanceKey = nullptr;
            CandidateHosts CandidateHostInstances;
            bool HasExplicitGenericArgs = false;
            std::span<const frontend::ast::GenericArg> ExplicitGenericArgs;

            static CheckedExprResult error(hir::TypeId ErrorType)
            {
                CheckedExprResult Result;
                Result.Type = ErrorType;
                return Result;
            }

            bool isError() const noexcept
            {
                return std::holds_alternative<Error>(Payload) && !GenericTypeDef.has_value();
            }

            const hir::HirExpr* expression() const noexcept
            {
                const auto* Value = std::get_if<const hir::HirExpr*>(&Payload);
                return Value ? *Value : nullptr;
            }

            const UntypedNumericValue* untyped() const noexcept
            {
                return std::get_if<UntypedNumericValue>(&Payload);
            }

            bool isUntypedInt() const noexcept
            {
                return untyped() && untyped()->Kind == UntypedNumericKind::Int;
            }

            bool isUntypedFloat() const noexcept
            {
                return untyped() && untyped()->Kind == UntypedNumericKind::Float;
            }

            bool isNullPtr() const noexcept
            {
                return std::holds_alternative<NullLiteral>(Payload);
            }

            std::span<const hir::DefId> overloads() const noexcept
            {
                const auto* Set = std::get_if<OverloadSet>(&Payload);
                return Set ? std::span<const hir::DefId>(*Set) : std::span<const hir::DefId>{};
            }

            bool isFuncName() const noexcept
            {
                return expression() && expression()->kind() == hir::HirExprKind::FuncRef;
            }

            const ShiftArgument* shift() const noexcept
            {
                const auto* Value = std::get_if<Shift>(&Payload);
                return Value ? Value->get() : nullptr;
            }

            const ConditionalArgument* conditional() const noexcept
            {
                const auto* Value = std::get_if<Conditional>(&Payload);
                return Value ? Value->get() : nullptr;
            }
    };

    // Retain the exact left operand and the already checked count until the
    // winning signature fixes the shift width.
    struct ShiftArgument
    {
            const frontend::ast::BinaryExpr* Expr;
            CheckedExprResult Left;
            CheckedExprResult Count;
    };

    // Only call arguments can defer materialization. The condition is checked once,
    // and each candidate sees the original exact values of the two arms.
    struct ConditionalArgument
    {
            const hir::HirExpr* Condition;
            CheckedExprResult ThenValue;
            CheckedExprResult ElseValue;
            core::SourceRange ThenSpan;
            core::SourceRange ElseSpan;
            core::SourceRange Span;
            // When a provisional default conflicts with a concrete arm, only
            // a fixed parameter can supply a target for a new conversion plan.
            hir::TypeId ConflictingDefault;
    };
} // namespace ink::sema

#endif
