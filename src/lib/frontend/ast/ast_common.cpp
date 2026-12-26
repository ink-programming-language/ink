#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/frontend/tokenizer/token.h"

namespace ink::frontend::ast
{
    using tokenizer::TokenKind;
    using tokenizer::tokenSpelling;

    std::string_view visibilityKindName(VisibilityKind Kind) noexcept
    {
        switch (Kind)
        {
        case VisibilityKind::Default:
            return tokenSpelling(TokenKind::KwDefault);
        case VisibilityKind::Public:
            return tokenSpelling(TokenKind::KwPublic);
        case VisibilityKind::Private:
            return tokenSpelling(TokenKind::KwPrivate);
        }
        return "unknown";
    }

    std::string_view mutabilityKindName(MutabilityKind Kind) noexcept
    {
        switch (Kind)
        {
        case MutabilityKind::Var:
            return tokenSpelling(TokenKind::KwVar);
        case MutabilityKind::Const:
            return tokenSpelling(TokenKind::KwConst);
        }
        return "unknown";
    }

    std::string_view refModifierKindName(RefModifierKind Kind) noexcept
    {
        switch (Kind)
        {
        case RefModifierKind::None:
            return "value";
        case RefModifierKind::Ref:
            return "ref";
        case RefModifierKind::ConstRef:
            return "const ref";
        }
        return "unknown";
    }

    std::string_view forInBindingModeName(ForInBindingMode Mode) noexcept
    {
        switch (Mode)
        {
        case ForInBindingMode::Default:
            return "";
        case ForInBindingMode::Var:
            return tokenSpelling(TokenKind::KwVar);
        case ForInBindingMode::Const:
            return tokenSpelling(TokenKind::KwConst);
        case ForInBindingMode::Ref:
            return "ref";
        case ForInBindingMode::ConstRef:
            return "const ref";
        }
        return "unknown";
    }

    std::string_view memberAccessKindName(MemberAccessKind Kind) noexcept
    {
        switch (Kind)
        {
        case MemberAccessKind::Dot:
            return tokenSpelling(TokenKind::Dot);
        case MemberAccessKind::Arrow:
            return tokenSpelling(TokenKind::Arrow);
        case MemberAccessKind::QuestionDot:
            return tokenSpelling(TokenKind::QuestionDot);
        }
        return "unknown";
    }

    std::string_view compositeTypeKindName(CompositeTypeKind Kind) noexcept
    {
        switch (Kind)
        {
        case CompositeTypeKind::Struct:
            return tokenSpelling(TokenKind::KwStruct);
        case CompositeTypeKind::Class:
            return tokenSpelling(TokenKind::KwClass);
        case CompositeTypeKind::Union:
            return tokenSpelling(TokenKind::KwUnion);
        case CompositeTypeKind::Enum:
            return tokenSpelling(TokenKind::KwEnum);
        }
        return "unknown";
    }

    std::string_view declSlotKindName(DeclSlotKind Kind) noexcept
    {
        switch (Kind)
        {
        case DeclSlotKind::TopLevel:
            return "top-level";
        case DeclSlotKind::TypeMember:
            return "type-member";
        case DeclSlotKind::InterfaceMember:
            return "interface-member";
        case DeclSlotKind::Local:
            return "local";
        }
        return "unknown";
    }

    std::string_view unaryOpKindName(UnaryOpKind Kind) noexcept
    {
        switch (Kind)
        {
        case UnaryOpKind::Plus:
            return tokenSpelling(TokenKind::Plus);
        case UnaryOpKind::Minus:
            return tokenSpelling(TokenKind::Minus);
        case UnaryOpKind::LogicalNot:
            return tokenSpelling(TokenKind::Bang);
        case UnaryOpKind::BitNot:
            return tokenSpelling(TokenKind::Tilde);
        case UnaryOpKind::Delete:
            return tokenSpelling(TokenKind::KwDelete);
        case UnaryOpKind::AddressOf:
            return tokenSpelling(TokenKind::Amp);
        case UnaryOpKind::Deref:
            return tokenSpelling(TokenKind::Star);
        case UnaryOpKind::ConstPointer:
            return "*const";
        case UnaryOpKind::ConstReference:
            return "&const";
        }
        return "unknown";
    }

    std::string_view binaryOpKindName(BinaryOpKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_AST_BINARY_OP(Name, TokenName, Level) \
    case BinaryOpKind::Name:                      \
        return tokenSpelling(TokenKind::TokenName);
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_BINARY_OP
        }
        return "unknown";
    }

    std::string_view assignOpKindName(AssignOpKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_AST_ASSIGN_OP(Name) \
    case AssignOpKind::Name:    \
        return tokenSpelling(TokenKind::Name);
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_ASSIGN_OP
        }
        return "unknown";
    }

    std::string_view codeSlotKindName(CodeSlotKind Kind) noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < CodeSlotKindCount ? CodeSlotKindNames[Index] : "unknown";
    }

    std::string_view quoteDelimiterKindName(QuoteDelimiterKind Kind) noexcept
    {
        switch (Kind)
        {
        case QuoteDelimiterKind::Brace:
            return "{}";
        case QuoteDelimiterKind::Paren:
            return "()";
        case QuoteDelimiterKind::Bracket:
            return "[]";
        }
        return "unknown";
    }

    std::string_view typeKindName(TypeKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_AST_TYPE(KindValue, ClassName) \
    case TypeKind::KindValue:              \
        return #ClassName;
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
        }
        return "UnknownType";
    }

    std::string_view exprKindName(ExprKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_AST_EXPR(KindValue, ClassName) \
    case ExprKind::KindValue:              \
        return #ClassName;
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR
        }
        return "UnknownExpr";
    }

    std::string_view stmtKindName(StmtKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_AST_STMT(KindValue, ClassName) \
    case StmtKind::KindValue:              \
        return #ClassName;
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT
        }
        return "UnknownStmt";
    }

    std::string_view declKindName(DeclKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_AST_DECL(KindValue, ClassName) \
    case DeclKind::KindValue:              \
        return #ClassName;
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL
        }
        return "UnknownDecl";
    }
} // namespace ink::frontend::ast
