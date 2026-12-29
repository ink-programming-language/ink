#include "meta_option_util.h"

#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sema_session.h"

namespace ink::sema
{
    bool evalMetaOptionEnumList(SemaSession& Session, const frontend::ast::MetaOption& Opt, hir::TypeId ExpectedEnumTy, ScopeId Scope, core::SourceId Source, const AttributeEvalCallback& Evaluate, const MetaOptionErrorReporter& ReportError, std::vector<std::uint64_t>& OutOrdinals)
    {
        if (Opt.Value == nullptr)
        {
            ReportError(Opt.Span, "missing option value");
            return false;
        }
        if (!ExpectedEnumTy.valid() || !Evaluate)
        {
            ReportError(Opt.Span, "built-in meta enum is unavailable");
            return false;
        }
        if (const auto* Arr = frontend::ast::dynCast<frontend::ast::ArrayLiteralExpr>(Opt.Value))
        {
            if (Arr->Elements.empty())
            {
                ReportError(Opt.Span, "option list cannot be empty");
                return false;
            }
            bool ElemOk = true;
            for (const auto& Elem : Arr->Elements)
            {
                if (Elem.IsPackExpansion || Elem.Value == nullptr)
                {
                    ReportError(Elem.Span, "invalid element in meta option list");
                    ElemOk = false;
                    continue;
                }
                const auto Val = Evaluate(Elem.Value, ExpectedEnumTy, Scope, Source);
                if (!Val)
                {
                    ElemOk = false;
                    continue;
                }
                const auto Ord = Session.constValPool().get(*Val).intValue().tryGetUInt64();
                if (!Ord)
                {
                    ReportError(Elem.Span, "invalid enum value");
                    ElemOk = false;
                    continue;
                }
                OutOrdinals.push_back(*Ord);
            }
            return ElemOk;
        }
        const auto Val = Evaluate(Opt.Value, ExpectedEnumTy, Scope, Source);
        if (!Val)
        {
            return false;
        }
        const auto Ord = Session.constValPool().get(*Val).intValue().tryGetUInt64();
        if (!Ord)
        {
            ReportError(Opt.Span, "invalid enum value");
            return false;
        }
        OutOrdinals.push_back(*Ord);
        return true;
    }
} // namespace ink::sema
