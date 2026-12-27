#ifndef INK_SEMA_SESSION_SEMA_SERVICES_H
#define INK_SEMA_SESSION_SEMA_SERVICES_H

#include "ink/core/source/source_id.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <functional>
#include <optional>

namespace ink::sema
{
    struct DeclAttrSummary;
    struct SemDeclHeader;

    struct FuncTypeAttrSummary
    {
            hir::AbiKind Abi = hir::AbiKind::Ink;
            std::uint64_t AllowMask = 0;
    };

    // Consumers borrow immutable summaries. Only the producer may rebuild a
    // declaration summary after the corresponding query has been invalidated.
    class AttributeSummaryReader
    {
        public:
            virtual const DeclAttrSummary* readDeclarationAttributes(const SemDeclHeader& Header) const = 0;
            virtual std::optional<FuncTypeAttrSummary> readFunctionTypeAttributes(const frontend::ast::FuncType& Node, ScopeId Scope, core::SourceId Source) const = 0;

        protected:
            ~AttributeSummaryReader() = default;
    };

    // The owning driver assembles this view before constructing the resolver.
    // Evaluation is invoked only after all phases have been constructed.
    struct SemaServices
    {
            const AttributeSummaryReader& Attributes;
            std::function<std::optional<hir::ConstValId>(const frontend::ast::Expr*, std::optional<hir::TypeId>, ScopeId, core::SourceId, bool*)> Evaluate;

            std::optional<hir::ConstValId> evaluateConstant(const frontend::ast::Expr* Expr, hir::TypeId Expected, ScopeId Scope, core::SourceId Source, bool* Overflow = nullptr) const
            {
                return Evaluate(Expr, Expected.valid() ? std::optional(Expected) : std::nullopt, Scope, Source, Overflow);
            }
    };
} // namespace ink::sema

#endif
