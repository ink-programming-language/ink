#include "ink/sema/resolve/qualified_path_util.h"

#include "ink/core/name/name_pool.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <string>

namespace ink::sema
{
    std::optional<std::vector<core::Name>> flattenQualifiedExprPath(const frontend::ast::Expr* Expr)
    {
        if (Expr == nullptr || Expr->getKind() != frontend::ast::ExprKind::MemberAccess)
        {
            return std::nullopt;
        }
        std::vector<core::Name> Segments;
        const frontend::ast::Expr* Cursor = Expr;
        while (Cursor != nullptr)
        {
            if (Cursor->getKind() == frontend::ast::ExprKind::MemberAccess)
            {
                const auto* Mem = frontend::ast::cast<frontend::ast::MemberAccessExpr>(Cursor);
                if (Mem->AccessKind != frontend::ast::MemberAccessKind::Dot || !Mem->Member.isIdentifier())
                {
                    return std::nullopt;
                }
                Segments.push_back(Mem->Member.identifier());
                Cursor = Mem->Base;
            }
            else if (Cursor->getKind() == frontend::ast::ExprKind::Identifier)
            {
                Segments.push_back(frontend::ast::cast<frontend::ast::IdentifierExpr>(Cursor)->Name);
                Cursor = nullptr;
            }
            else
            {
                return std::nullopt;
            }
        }
        if (Segments.size() < 2U)
        {
            return std::nullopt;
        }
        std::reverse(Segments.begin(), Segments.end());
        return Segments;
    }

    bool diagnoseQualifiedLookupFailure(SemaSession& Session, const QualifiedPathResult& Qual, std::span<const core::Name> Segments, core::SourceId Source, core::SourceRange FallbackSpan, std::span<const core::SourceRange> SegmentSpans)
    {
        if (Segments.empty())
        {
            return false;
        }
        const auto SpanAt = [&](std::size_t Index) -> core::SourceRange
        {
            if (!SegmentSpans.empty())
            {
                return SegmentSpans[std::min(Index, SegmentSpans.size() - 1U)];
            }
            return FallbackSpan;
        };
        const auto& Names = core::NamePool::instance();
        const std::size_t LeafIdx = Segments.size() - 1U;
        if (Qual.WasInitHook)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Source, SpanAt(LeafIdx), {}, std::string(Names.text(Segments.back()))));
            return true;
        }
        if (Qual.Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol)
        {
            const std::size_t AmbigIdx = std::min(Qual.FailedSegmentIndex, LeafIdx);
            const ModuleInterface* TargetMod = Qual.TargetModule.has_value() ? Session.getModule(*Qual.TargetModule) : nullptr;
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaImportAmbiguousModuleOrSymbol>(Source, SpanAt(AmbigIdx), {}, std::string(Names.text(Segments[AmbigIdx])), TargetMod != nullptr ? std::string(TargetMod->canonicalPath()) : std::string{}));
            return true;
        }
        if (Qual.WasPrivate)
        {
            const ModuleInterface* TargetMod = Qual.TargetModule.has_value() ? Session.getModule(*Qual.TargetModule) : nullptr;
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaPrivateAccessViolation>(Source, SpanAt(LeafIdx), {}, std::string(Names.text(Segments.back())), TargetMod != nullptr ? std::string(TargetMod->canonicalPath()) : std::string{}));
            return true;
        }
        return false;
    }
} // namespace ink::sema
