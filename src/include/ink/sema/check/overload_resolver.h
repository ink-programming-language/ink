#ifndef INK_SEMA_CHECK_OVERLOAD_RESOLVER_H
#define INK_SEMA_CHECK_OVERLOAD_RESOLVER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/types.h"
#include "ink/sema/check/checked_expr.h"
#include "ink/sema/check/conversion_checker.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class FfiValidator;
    struct SemDeclHeader;
    struct SemFunctionDetail;

    struct ArgumentPlan
    {
            hir::TypeId ParameterType;
            ConversionPlan Conversion;
    };

    struct DirectCallPlan
    {
            static constexpr std::uint32_t UseDefault = std::numeric_limits<std::uint32_t>::max();

            const SemDeclHeader* Header;
            const SemFunctionDetail* Detail;
            std::vector<ArgumentPlan> Arguments;
            std::vector<std::uint32_t> ParamToEvalOrderMap;
            std::vector<std::uint32_t> VariadicEvalIndices;
    };

    class OverloadResolver final
    {
        public:
            OverloadResolver(SemaSession& Session, FfiValidator& Ffi);

            std::optional<DirectCallPlan> resolveDirectCall(std::string_view CalleeName, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan);
            ConversionPlan matchArgument(const CheckedExprResult& Value, hir::TypeId ParameterType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const;
            ConversionPlan matchVariadicArgument(const CheckedExprResult& Value, hir::AbiKind Abi, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const;
            bool promoteVariadicArg(const CheckedExprResult& Arg, hir::AbiKind Abi, const hir::HirExpr*& OutExpr, hir::HirBuilder& Builder, core::SourceId Source, core::SourceRange Span) const;
            bool validateAndPromoteVariadicArg(const CheckedExprResult& Arg, hir::AbiKind Abi, const hir::HirExpr*& OutExpr, hir::HirBuilder& Builder, core::SourceId Source, core::SourceRange Span) const;

        private:
            SemaSession& Session;
            FfiValidator& Ffi;
    };
} // namespace ink::sema

#endif
