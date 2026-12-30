#include "ink/core/support/enum_codec.h"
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

    namespace
    {
        constexpr core::EnumEntry<RefModifierKind> RefModifierKindTable[] = {
            {RefModifierKind::None, "value"},
            {RefModifierKind::Ref, "ref"},
            {RefModifierKind::ConstRef, "const ref"},
        };

        constexpr core::EnumEntry<DeclSlotKind> DeclSlotKindTable[] = {
            {DeclSlotKind::TopLevel, "top-level"},
            {DeclSlotKind::TypeMember, "type-member"},
            {DeclSlotKind::InterfaceMember, "interface-member"},
            {DeclSlotKind::Local, "local"},
        };

        constexpr core::EnumEntry<TypeKind> TypeKindTable[] = {
#define INK_AST_TYPE(KindValue, ClassName) {TypeKind::KindValue, #ClassName},
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
        };

        constexpr core::EnumEntry<ExprKind> ExprKindTable[] = {
#define INK_AST_EXPR(KindValue, ClassName) {ExprKind::KindValue, #ClassName},
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR
        };

        constexpr core::EnumEntry<StmtKind> StmtKindTable[] = {
#define INK_AST_STMT(KindValue, ClassName) {StmtKind::KindValue, #ClassName},
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT
        };

        constexpr core::EnumEntry<DeclKind> DeclKindTable[] = {
#define INK_AST_DECL(KindValue, ClassName) {DeclKind::KindValue, #ClassName},
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL
        };

        static_assert(core::hasUniqueEnumNames(RefModifierKindTable));
        static_assert(core::hasUniqueEnumNames(DeclSlotKindTable));
        static_assert(core::hasUniqueEnumNames(TypeKindTable));
        static_assert(core::hasUniqueEnumNames(ExprKindTable));
        static_assert(core::hasUniqueEnumNames(StmtKindTable));
        static_assert(core::hasUniqueEnumNames(DeclKindTable));
    } // namespace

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
        return core::lookupEnumName(RefModifierKindTable, Kind, "unknown");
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
        return core::lookupEnumName(DeclSlotKindTable, Kind, "unknown");
    }

    std::string_view unaryOpKindName(UnaryOpKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_AST_UNARY_OP(Name, TokenName) \
    case UnaryOpKind::Name:               \
        return tokenSpelling(TokenKind::TokenName);
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_UNARY_OP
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

    std::string_view quoteDelimiterKindName(QuoteDelimiterKind Kind) noexcept
    {
        const auto Spec = describeQuoteDelimiter(Kind);
        return Spec ? Spec->Name : "unknown";
    }

    std::string_view typeKindName(TypeKind Kind) noexcept
    {
        return core::lookupEnumName(TypeKindTable, Kind, "UnknownType");
    }

    std::string_view exprKindName(ExprKind Kind) noexcept
    {
        return core::lookupEnumName(ExprKindTable, Kind, "UnknownExpr");
    }

    std::string_view stmtKindName(StmtKind Kind) noexcept
    {
        return core::lookupEnumName(StmtKindTable, Kind, "UnknownStmt");
    }

    std::string_view declKindName(DeclKind Kind) noexcept
    {
        return core::lookupEnumName(DeclKindTable, Kind, "UnknownDecl");
    }
} // namespace ink::frontend::ast
