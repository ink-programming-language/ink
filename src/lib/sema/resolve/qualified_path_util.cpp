#include "ink/sema/resolve/qualified_path_util.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <string>

namespace ink::sema
{
    std::optional<std::vector<core::Name>> flattenQualifiedExprPath(const frontend::ast::Expr* Expr)
    {
        INK_RETURN_IF(Expr == nullptr || Expr->getKind() != frontend::ast::ExprKind::MemberAccess, std::nullopt);
        std::vector<core::Name> Segments;
        const frontend::ast::Expr* Cursor = Expr;
        while (Cursor != nullptr)
        {
            if (Cursor->getKind() == frontend::ast::ExprKind::MemberAccess)
            {
                const auto* Mem = frontend::ast::cast<frontend::ast::MemberAccessExpr>(Cursor);
                INK_RETURN_IF(Mem->AccessKind != frontend::ast::MemberAccessKind::Dot || !Mem->Member.isIdentifier(), std::nullopt);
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
        INK_RETURN_IF(Segments.size() < 2U, std::nullopt);
        std::reverse(Segments.begin(), Segments.end());
        return Segments;
    }

    bool diagnoseQualifiedLookupFailure(SemaSession& Session, const QualifiedPathResult& Qual, std::span<const core::Name> Segments, core::SourceId Source, core::SourceRange FallbackSpan, std::span<const core::SourceRange> SegmentSpans)
    {
        INK_RETURN_IF(Segments.empty(), false);
        const auto SpanAt = [&](std::size_t Index) -> core::SourceRange
        {
            INK_RETURN_IF(!SegmentSpans.empty(), SegmentSpans[std::min(Index, SegmentSpans.size() - 1U)]);
            return FallbackSpan;
        };
        const auto& Names = core::NamePool::instance();
        const std::size_t LeafIdx = Segments.size() - 1U;
        if (Qual.WasInitHook)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInitHookDirectReferenceForbidden>(Source, SpanAt(LeafIdx), Names.text(Segments.back()));
            return true;
        }
        if (Qual.Kind == LookupOutcomeKind::AmbiguousModuleAndSymbol)
        {
            const std::size_t AmbigIdx = std::min(Qual.FailedSegmentIndex, LeafIdx);
            const ModuleInterface* TargetMod = Qual.TargetModule.has_value() ? Session.getModule(*Qual.TargetModule) : nullptr;
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaImportAmbiguousModuleOrSymbol>(Source, SpanAt(AmbigIdx), Names.text(Segments[AmbigIdx]), TargetMod != nullptr ? TargetMod->canonicalPath() : std::string_view{});
            return true;
        }
        if (Qual.WasUnimportedModule)
        {
            const std::size_t PrefixEnd = std::min(Qual.FailedSegmentIndex, LeafIdx);
            std::string ModulePath;
            for (std::size_t I = 0; I <= PrefixEnd; ++I)
            {
                if (I > 0U)
                {
                    ModulePath.push_back('.');
                }
                ModulePath.append(Names.text(Segments[I]));
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnimportedSubmoduleAccess>(Source, SpanAt(PrefixEnd), ModulePath);
            return true;
        }
        if (Qual.WasPrivate)
        {
            const ModuleInterface* TargetMod = Qual.TargetModule.has_value() ? Session.getModule(*Qual.TargetModule) : nullptr;
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaPrivateAccessViolation>(Source, SpanAt(LeafIdx), Names.text(Segments.back()), TargetMod != nullptr ? TargetMod->canonicalPath() : std::string_view{});
            return true;
        }
        return false;
    }
} // namespace ink::sema
