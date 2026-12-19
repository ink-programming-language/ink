#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_pattern.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"

namespace ink::frontend::ast
{
    std::string_view visibilityKindName(VisibilityKind Kind) noexcept
    {
        switch (Kind)
        {
        case VisibilityKind::Default:
            return "default";
        case VisibilityKind::Public:
            return "public";
        case VisibilityKind::Private:
            return "private";
        }
        return "unknown";
    }

    std::string_view mutabilityKindName(MutabilityKind Kind) noexcept
    {
        switch (Kind)
        {
        case MutabilityKind::Var:
            return "var";
        case MutabilityKind::Const:
            return "const";
        }
        return "unknown";
    }

    std::string_view paramModifierKindName(ParamModifierKind Kind) noexcept
    {
        switch (Kind)
        {
        case ParamModifierKind::None:
            return "value";
        case ParamModifierKind::Ref:
            return "ref";
        case ParamModifierKind::ConstRef:
            return "const ref";
        case ParamModifierKind::Forward:
            return "forward";
        }
        return "unknown";
    }

    std::string_view compositeTypeKindName(CompositeTypeKind Kind) noexcept
    {
        switch (Kind)
        {
        case CompositeTypeKind::Struct:
            return "struct";
        case CompositeTypeKind::Class:
            return "class";
        case CompositeTypeKind::Union:
            return "union";
        case CompositeTypeKind::Enum:
            return "enum";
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
            return "+";
        case UnaryOpKind::Minus:
            return "-";
        case UnaryOpKind::LogicalNot:
            return "!";
        case UnaryOpKind::BitNot:
            return "~";
        case UnaryOpKind::AddressOf:
            return "&";
        case UnaryOpKind::Deref:
            return "*";
        case UnaryOpKind::Try:
            return "try";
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
        case BinaryOpKind::OrElse:
            return "orelse";
        case BinaryOpKind::LogicalOr:
            return "||";
        case BinaryOpKind::LogicalAnd:
            return "&&";
        case BinaryOpKind::Equal:
            return "==";
        case BinaryOpKind::NotEqual:
            return "!=";
        case BinaryOpKind::Less:
            return "<";
        case BinaryOpKind::LessEqual:
            return "<=";
        case BinaryOpKind::Greater:
            return ">";
        case BinaryOpKind::GreaterEqual:
            return ">=";
        case BinaryOpKind::In:
            return "in";
        case BinaryOpKind::NotIn:
            return "!in";
        case BinaryOpKind::BitOr:
            return "|";
        case BinaryOpKind::BitXor:
            return "^";
        case BinaryOpKind::BitAnd:
            return "&";
        case BinaryOpKind::ShiftLeft:
            return "<<";
        case BinaryOpKind::ShiftRight:
            return ">>";
        case BinaryOpKind::Add:
            return "+";
        case BinaryOpKind::Sub:
            return "-";
        case BinaryOpKind::Mul:
            return "*";
        case BinaryOpKind::Div:
            return "/";
        case BinaryOpKind::Mod:
            return "%";
        }
        return "unknown";
    }

    std::string_view assignOpKindName(AssignOpKind Kind) noexcept
    {
        switch (Kind)
        {
        case AssignOpKind::Assign:
            return "=";
        case AssignOpKind::PlusAssign:
            return "+=";
        case AssignOpKind::MinusAssign:
            return "-=";
        case AssignOpKind::StarAssign:
            return "*=";
        case AssignOpKind::SlashAssign:
            return "/=";
        case AssignOpKind::PercentAssign:
            return "%=";
        case AssignOpKind::AmpAssign:
            return "&=";
        case AssignOpKind::PipeAssign:
            return "|=";
        case AssignOpKind::CaretAssign:
            return "^=";
        case AssignOpKind::ShiftLeftAssign:
            return "<<=";
        case AssignOpKind::ShiftRightAssign:
            return ">>=";
        }
        return "unknown";
    }

    std::string_view collectionKindName(CollectionKind Kind) noexcept
    {
        switch (Kind)
        {
        case CollectionKind::Array:
            return "array";
        case CollectionKind::Map:
            return "map";
        case CollectionKind::UnresolvedSpread:
            return "unresolved-spread";
        }
        return "unknown";
    }

    std::string_view codeSlotKindName(CodeSlotKind Kind) noexcept
    {
        switch (Kind)
        {
        case CodeSlotKind::Expr:
            return "Expr";
        case CodeSlotKind::Stmt:
            return "Stmt";
        case CodeSlotKind::Decl:
            return "Decl";
        case CodeSlotKind::TypeMember:
            return "TypeMember";
        case CodeSlotKind::InterfaceMember:
            return "InterfaceMember";
        case CodeSlotKind::Param:
            return "Param";
        case CodeSlotKind::MatchStmtArm:
            return "MatchStmtArm";
        case CodeSlotKind::ComptimeMatchStmtArm:
            return "ComptimeMatchStmtArm";
        case CodeSlotKind::MatchExprArm:
            return "MatchExprArm";
        case CodeSlotKind::DeclMatchArm:
            return "DeclMatchArm";
        case CodeSlotKind::TypeMemberMatchArm:
            return "TypeMemberMatchArm";
        case CodeSlotKind::InterfaceMatchArm:
            return "InterfaceMatchArm";
        }
        return "unknown";
    }

    std::string_view quoteTokenKindName(QuoteTokenKind Kind) noexcept
    {
        switch (Kind)
        {
        case QuoteTokenKind::RawToken:
            return "RawToken";
        case QuoteTokenKind::Splice:
            return "Splice";
        case QuoteTokenKind::Substitution:
            return "Substitution";
        case QuoteTokenKind::SpliceBraceGroup:
            return "SpliceBraceGroup";
        case QuoteTokenKind::EscapedSpliceGroup:
            return "EscapedSpliceGroup";
        case QuoteTokenKind::DelimitedGroup:
            return "DelimitedGroup";
        }
        return "unknown";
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

    std::string_view patternKindName(PatternKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_AST_PATTERN(KindValue, ClassName) \
    case PatternKind::KindValue:              \
        return #ClassName;
#include "ink/frontend/ast/ast_pattern.def"
#undef INK_AST_PATTERN
        }
        return "UnknownPattern";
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
