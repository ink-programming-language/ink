#include "ink/sema/resolve/qualified_path_util.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <string>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

        bool expressionMatchesIdentifier(const ast::Expr* Expr, const auto& Names);
        bool typeMatchesIdentifier(const ast::TypeNode* Node, const auto& Names);

        bool expressionMatchesIdentifier(const ast::Expr* Expr, const auto& Names)
        {
            INK_RETURN_IF(Expr == nullptr || Names.empty(), false);
            switch (Expr->getKind())
            {
            case ast::ExprKind::Self:
            case ast::ExprKind::SuperMember:
            case ast::ExprKind::SuperCall:
                return Names.contains(core::NamePool::instance().intern("self"));
            case ast::ExprKind::Identifier:
                return Names.contains(ast::cast<ast::IdentifierExpr>(Expr)->Name);
            case ast::ExprKind::DynamicIdent:
                if constexpr (requires { Names.recordMember(core::NAME_None); })
                {
                    Names.recordMember(core::NAME_None);
                }
                return expressionMatchesIdentifier(ast::cast<ast::DynamicIdentExpr>(Expr)->NameExpr, Names);
            case ast::ExprKind::Splice:
                return expressionMatchesIdentifier(ast::cast<ast::SpliceExpr>(Expr)->Inner, Names);
            case ast::ExprKind::Quote:
                {
                    const auto* Quote = ast::cast<ast::QuoteExpr>(Expr);
                    INK_RETURN_IF(expressionMatchesIdentifier(Quote->KindExpr, Names), true);
                    ast::QuoteTraversal Traversal(Quote->Tokens);
                    while (const auto Step = Traversal.next())
                    {
                        const auto* Placeholder = Step->Item.placeholder();
                        INK_RETURN_IF(Placeholder && expressionMatchesIdentifier(Placeholder->Inner, Names), true);
                    }
                    return false;
                }
            case ast::ExprKind::Paren:
                return expressionMatchesIdentifier(ast::cast<ast::ParenExpr>(Expr)->Inner, Names);
            case ast::ExprKind::Unary:
                return expressionMatchesIdentifier(ast::cast<ast::UnaryExpr>(Expr)->Operand, Names);
            case ast::ExprKind::Await:
                return expressionMatchesIdentifier(ast::cast<ast::AwaitExpr>(Expr)->Operand, Names);
            case ast::ExprKind::Binary:
                {
                    const auto* Bin = ast::cast<ast::BinaryExpr>(Expr);
                    return expressionMatchesIdentifier(Bin->Left, Names) || expressionMatchesIdentifier(Bin->Right, Names);
                }
            case ast::ExprKind::Range:
                {
                    const auto* Rng = ast::cast<ast::RangeExpr>(Expr);
                    return expressionMatchesIdentifier(Rng->Start, Names) || expressionMatchesIdentifier(Rng->End, Names);
                }
            case ast::ExprKind::TypeTest:
                {
                    const auto* Test = ast::cast<ast::TypeTestExpr>(Expr);
                    return expressionMatchesIdentifier(Test->Value, Names) || typeMatchesIdentifier(Test->TargetType, Names);
                }
            case ast::ExprKind::Call:
                {
                    const auto* Call = ast::cast<ast::CallExpr>(Expr);
                    INK_RETURN_IF(expressionMatchesIdentifier(Call->Callee, Names), true);
                    for (const auto& Arg : Call->Args)
                    {
                        INK_RETURN_IF(expressionMatchesIdentifier(Arg.Value, Names), true);
                    }
                    return false;
                }
            case ast::ExprKind::SubscriptOrGeneric:
                {
                    const auto* Sub = ast::cast<ast::SubscriptOrGenericExpr>(Expr);
                    INK_RETURN_IF(expressionMatchesIdentifier(Sub->Target, Names), true);
                    for (const auto& Arg : Sub->Args)
                    {
                        INK_RETURN_IF(expressionMatchesIdentifier(Arg.Value, Names), true);
                    }
                    return false;
                }
            case ast::ExprKind::PackIndex:
                {
                    const auto* Idx = ast::cast<ast::PackIndexExpr>(Expr);
                    return expressionMatchesIdentifier(Idx->Target, Names) || expressionMatchesIdentifier(Idx->Index, Names);
                }
            case ast::ExprKind::MemberAccess:
                if constexpr (requires { Names.recordMember(core::NAME_None); })
                {
                    const auto& Member = ast::cast<ast::MemberAccessExpr>(Expr)->Member;
                    Names.recordMember(Member.isIdentifier() ? Member.identifier() : core::NAME_None);
                }
                return expressionMatchesIdentifier(ast::cast<ast::MemberAccessExpr>(Expr)->Base, Names);
            case ast::ExprKind::Tuple:
                for (const auto& Elem : ast::cast<ast::TupleExpr>(Expr)->Elements)
                {
                    INK_RETURN_IF(expressionMatchesIdentifier(Elem.Value, Names), true);
                }
                return false;
            case ast::ExprKind::ArrayLiteral:
                for (const auto& Elem : ast::cast<ast::ArrayLiteralExpr>(Expr)->Elements)
                {
                    INK_RETURN_IF(expressionMatchesIdentifier(Elem.Value, Names), true);
                }
                return false;
            case ast::ExprKind::ArrayRepeat:
                {
                    const auto* Rep = ast::cast<ast::ArrayRepeatExpr>(Expr);
                    return expressionMatchesIdentifier(Rep->Value, Names) || expressionMatchesIdentifier(Rep->Count, Names);
                }
            case ast::ExprKind::If:
                {
                    const auto* IfE = ast::cast<ast::IfExpr>(Expr);
                    INK_RETURN_IF(expressionMatchesIdentifier(IfE->Condition, Names) || expressionMatchesIdentifier(IfE->ThenExpr, Names) || expressionMatchesIdentifier(IfE->ElseExpr, Names), true);
                    for (const auto& Elif : IfE->ElifBranches)
                    {
                        INK_RETURN_IF(expressionMatchesIdentifier(Elif.Condition, Names) || expressionMatchesIdentifier(Elif.ThenExpr, Names), true);
                    }
                    return false;
                }
            case ast::ExprKind::Forward:
                return expressionMatchesIdentifier(ast::cast<ast::ForwardExpr>(Expr)->Inner, Names);
            case ast::ExprKind::Comptime:
                return expressionMatchesIdentifier(ast::cast<ast::ComptimeExpr>(Expr)->Inner, Names);
            case ast::ExprKind::FuncType:
                return typeMatchesIdentifier(ast::cast<ast::FuncTypeExpr>(Expr)->Type, Names);
            case ast::ExprKind::New:
                {
                    const auto* NewE = ast::cast<ast::NewExpr>(Expr);
                    INK_RETURN_IF(expressionMatchesIdentifier(NewE->Placement, Names) || typeMatchesIdentifier(NewE->TargetType, Names), true);
                    for (const auto& Arg : NewE->Args)
                    {
                        INK_RETURN_IF(expressionMatchesIdentifier(Arg.Value, Names), true);
                    }
                    return false;
                }
            default:
                return false;
            }
        }

        bool typeMatchesIdentifier(const ast::TypeNode* Node, const auto& Names)
        {
            INK_RETURN_IF(Node == nullptr || Names.empty(), false);
            switch (Node->getKind())
            {
            case ast::TypeKind::Pointer:
                return typeMatchesIdentifier(ast::cast<ast::PointerType>(Node)->Inner, Names);
            case ast::TypeKind::Reference:
                return typeMatchesIdentifier(ast::cast<ast::ReferenceType>(Node)->Inner, Names);
            case ast::TypeKind::Named:
                {
                    const auto* Named = ast::cast<ast::NamedType>(Node);
                    for (std::size_t I = 0U; I < Named->Segments.size(); ++I)
                    {
                        const auto& Seg = Named->Segments[I];
                        if (I == 0U && Seg.name() != nullptr && Seg.name()->isIdentifier() && Names.contains(Seg.name()->identifier()))
                        {
                            return true;
                        }
                        for (const auto& Suffix : Seg.Suffixes)
                        {
                            if (const auto* Idx = Suffix.packIndex(); Idx != nullptr && expressionMatchesIdentifier(Idx, Names))
                            {
                                return true;
                            }
                            if (const auto* Args = Suffix.genericArgs())
                            {
                                for (const auto& Arg : *Args)
                                {
                                    INK_RETURN_IF(expressionMatchesIdentifier(Arg.Value, Names), true);
                                }
                            }
                        }
                    }
                    return false;
                }
            case ast::TypeKind::Func:
                {
                    const auto* Fn = ast::cast<ast::FuncType>(Node);
                    for (const auto& Param : Fn->Params)
                    {
                        INK_RETURN_IF(typeMatchesIdentifier(Param.Type, Names), true);
                    }
                    return typeMatchesIdentifier(Fn->ReturnType, Names);
                }
            case ast::TypeKind::Paren:
                return expressionMatchesIdentifier(ast::cast<ast::ParenType>(Node)->Inner, Names);
            case ast::TypeKind::Error:
                return false;
            }
            return false;
        }
    } // namespace

    void collectUnboundReferences(const frontend::ast::Expr* Expr, std::vector<core::Name>& References)
    {
        struct Collector
        {
                std::vector<core::Name>& References;
                bool empty() const noexcept
                {
                    return false;
                }
                void recordMember(core::Name Name) const
                {
                    References.push_back(Name);
                }
                bool contains(core::Name Name) const
                {
                    References.push_back(Name);
                    return false;
                }
        };
        expressionMatchesIdentifier(Expr, Collector{References});
    }

    bool exprMentionsAnyName(const frontend::ast::Expr* Expr, const std::unordered_set<core::Name>& Names)
    {
        return expressionMatchesIdentifier(Expr, Names);
    }

    bool typeMentionsAnyName(const frontend::ast::TypeNode* Node, const std::unordered_set<core::Name>& Names)
    {
        return typeMatchesIdentifier(Node, Names);
    }

    std::vector<core::Name> typeParameterReferences(const SemaSession& Session, const frontend::ast::TypeNode* Node, ScopeId Scope)
    {
        struct ParameterUses
        {
                const NameResolver& Resolver;
                ScopeId From;
                std::vector<core::Name>& Uses;
                bool empty() const noexcept
                {
                    return !From.valid();
                }
                bool contains(core::Name Name) const
                {
                    Uses.push_back(Resolver.isOuterTemplateParamName(From, Name) ? Name : core::NAME_None);
                    return false;
                }
        };
        std::vector<core::Name> Uses;
        typeMatchesIdentifier(Node, ParameterUses{Session.nameResolver(), Scope, Uses});
        // Non-dependent spelling differences (including aliases) do not distinguish interfaces.
        if (std::ranges::all_of(Uses, [](core::Name Name)
                                {
                                    return Name == core::NAME_None;
                                }))
        {
            Uses.clear();
        }
        return Uses;
    }

    bool referencesTemplateParameter(const SemaSession& Session, const frontend::ast::Expr* Expr, ScopeId Scope)
    {
        struct VisibleParameters
        {
                const NameResolver& Resolver;
                ScopeId From;

                bool empty() const noexcept
                {
                    return !From.valid();
                }

                bool contains(core::Name Name) const noexcept
                {
                    return Resolver.isOuterTemplateParamName(From, Name);
                }
        };
        return expressionMatchesIdentifier(Expr, VisibleParameters{Session.nameResolver(), Scope});
    }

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
