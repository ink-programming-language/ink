#ifndef INK_FRONTEND_PARSER_INTERNAL_H
#define INK_FRONTEND_PARSER_INTERNAL_H

#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/frontend/ast/ast_visitor.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/parser/token_cursor.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::frontend::parser::detail
{
    using core::DiagnosticKind;
    using core::DiagnosticRelatedKind;
    using core::SourceLocation;
    using core::SourceRange;
    using tokenizer::Token;
    using tokenizer::TokenKind;

    enum class Precedence : std::uint8_t
    {
        BitOr,
        BitXor,
        BitAnd,
        Shift,
        Additive,
        Multiplicative,
        Unary,
    };

    enum class CloseDelimiterMask : std::uint8_t
    {
        None = 0,
        Brace = 1U << 0U,
        Paren = 1U << 1U,
        Bracket = 1U << 2U,
    };

    constexpr CloseDelimiterMask operator|(CloseDelimiterMask Left, CloseDelimiterMask Right) noexcept
    {
        return static_cast<CloseDelimiterMask>(static_cast<std::uint8_t>(Left) | static_cast<std::uint8_t>(Right));
    }

    constexpr bool hasCloseDelimiter(CloseDelimiterMask Mask, CloseDelimiterMask Flag) noexcept
    {
        return (static_cast<std::uint8_t>(Mask) & static_cast<std::uint8_t>(Flag)) != 0U;
    }

    struct TokenIntroducer
    {
            core::SourceId Source;
            core::SourceRange Span;
            std::uint32_t Ordinal = Token::InvalidPrePruneOrdinal;
    };

    class ParserImpl final
    {
        public:
            ParserImpl(FrontendContext& Context, ast::ASTContext& Ast, TokenCursor Cursor, core::SourceId Source);

            ast::TranslationUnit* parseTranslationUnit();
            ParsedCodeSlot parseCodeSlot(ast::CodeSlotKind Slot);

            bool succeeded() const noexcept
            {
                return !HasError;
            }

            // --- Declarations (parser_decl.cpp) ---
            ast::Decl* parseTopLevelItem();
            ast::Decl* parseTopLevelDecl();
            ast::Decl* parseTypeMember();
            ast::Decl* parseInterfaceMember();
            ast::Decl* parseLocalDeclWithLeadingAttributes(std::span<const ast::Attribute> LeadingAttributes, SourceRange PrefixStart);
            ast::Decl* parseLocalDecl();
            ast::Decl* parseVarDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, bool IsTypedOnly);
            ast::Decl* parseSpliceDecl(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes = {}, SourceLocation OverrideStart = {});
            ast::Decl* parseSpliceDeclFromSeed(ast::DeclSlotKind Slot, ast::SpliceExpr* Seed, std::span<const ast::Attribute> Attributes = {}, SourceLocation OverrideStart = {});

            // --- Types (parser_type.cpp) ---
            ast::TypeNode* parseType();
            ast::NamedType* parseNamedType();
            ast::FuncType* parseFuncType(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc);
            std::span<const ast::GenericArg> parseGenericArgs();

            // --- Statements (parser_stmt.cpp) ---
            ast::BlockStmt* parseBlock();
            ast::SpliceBlockStmt* parseSpliceBlock();
            ast::Stmt* parseStmt();
            ast::Stmt* parseSimpleStmt(bool ConsumeSemicolon);
            ast::Stmt* parseSimpleStmtFromExpr(ast::Expr* LeftExpr, bool ConsumeSemicolon);
            ast::InitExprHeader parseInitExprHeader();
            ast::ForHeader parseForHeader();
            ast::ForInHeader parseForInHeader();
            ast::ComptimeStmtBranch parseComptimeStmtBranch();

            // --- Expressions (parser_expr.cpp) ---
            ast::Expr* parseExpr();
            ast::Expr* parseOrElseExpr();
            ast::Expr* parseOrElseExprWithLeadingAttrs(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc);
            ast::Expr* parseExprFromPrimary(ast::Expr* Primary);
            ast::SpliceExpr* parseSpliceExpr(TokenIntroducer* OutIntroducer = nullptr);
            ast::DynamicIdentExpr* parseDynamicIdentExpr(TokenIntroducer* OutIntroducer = nullptr);

            // --- Quote (parser_quote.cpp) ---
            ast::QuoteExpr* parseQuoteExpr();
            ast::SpliceExpr* makePreparsedSpliceExpr(const PreparsedPlaceholderInfo& Info);
            ast::DynamicIdentExpr* makePreparsedDynamicIdentExpr(const PreparsedPlaceholderInfo& Info);

            // --- Shared helpers (parser_core.cpp) ---
            ast::DeclName parseDeclName(TokenIntroducer* OutIntroducer = nullptr);
            ast::BindingName parseBindingName(TokenIntroducer* OutIntroducer = nullptr);
            ast::BindingTarget* parseBindingTarget();
            ast::BindingTarget* parseTupleBinding();
            ast::MetaPath parseMetaPath();
            std::span<const ast::Attribute> parseAttributes();
            std::span<const ast::Decorator> parseDecorators();
            ast::TemplateHeader* parseTemplateHeader();
            std::span<const ast::TemplateParam> parseTemplateParamList(bool AllowEmpty);
            ast::WhereClause* parseWhereClause();
            std::span<const ast::Argument> parseArgumentList();
            ast::ParamList parseParamList(bool AllowCVariadic);
            ast::RefModifierKind parseOptionalRefModifier();
            std::span<const ast::BaseItem> parseBaseClause();
            std::span<const ast::BaseItem> parseBaseItemList(bool AllowEmpty, bool StopAtRBrace);
            ast::BaseItem parseBaseItem();
            ast::BaseType parseBaseType();
            ast::ComptimeBaseIf* parseComptimeBaseIf();
            ast::ComptimeBaseBranch parseComptimeBaseBranch();
            std::span<const ast::MetaOption> parseMetaOptionList();

            // --- Cursor & diagnostics helpers (parser_core.cpp) ---
            const Token& peek(std::size_t Offset = 0) const noexcept
            {
                return Cursor.peek(Offset);
            }

            CursorItem peekItem(std::size_t Offset = 0) const noexcept
            {
                return Cursor.peekItem(Offset);
            }

            std::optional<CursorItem> peekAfterDeclName(std::size_t Offset = 0) const noexcept
            {
                return Cursor.peekAfterDeclName(Offset);
            }

            const Token& advance() noexcept
            {
                return Cursor.advance();
            }

            const Token& previous() const noexcept
            {
                return Cursor.previous();
            }

            bool atEnd() const noexcept
            {
                return Cursor.atEnd();
            }

            bool check(TokenKind Kind) const noexcept
            {
                return Cursor.peekItem(0).isToken(Kind);
            }

            bool checkAt(std::size_t Offset, TokenKind Kind) const noexcept
            {
                return Cursor.peekItem(Offset).isToken(Kind);
            }

            bool isFuncTypeKeyword(std::size_t Offset = 0) const noexcept
            {
                const CursorItem Item = Cursor.peekItem(Offset);
                return Item.isToken(TokenKind::KwFunc) || Item.isToken(TokenKind::KwFuncPtr);
            }

            bool isAtSpliceExpr(std::size_t Offset = 0) const noexcept
            {
                return Cursor.peekItem(Offset).isSpliceExpr();
            }

            bool isAtDynamicIdent(std::size_t Offset = 0) const noexcept
            {
                return Cursor.peekItem(Offset).isDynamicIdent();
            }

            bool isAtDeclNameStart(std::size_t Offset = 0) const noexcept
            {
                const CursorItem Item = Cursor.peekItem(Offset);
                return Item.isToken(TokenKind::Identifier) || Item.isDynamicIdent();
            }

            bool isAtSpliceBlockStart(std::size_t Offset = 0) const noexcept
            {
                return checkAt(Offset, TokenKind::Dollar) && checkAt(Offset + 1, TokenKind::LBrace);
            }

            bool isAtFuncModifierSequence(std::size_t Offset = 0) const noexcept;
            bool isAtLambdaModifierSequence(std::size_t Offset = 0) const noexcept;
            bool isAtInvalidGeneratorLambdaSequence(std::size_t Offset = 0) const noexcept;

            bool match(TokenKind Kind) noexcept
            {
                if (check(Kind))
                {
                    advance();
                    return true;
                }
                return false;
            }

            bool expect(TokenKind Kind);
            bool expectClosing(TokenKind ClosingKind, SourceRange OpeningSpan);

            TokenIntroducer introducerFromToken(const Token& Entry) const noexcept
            {
                return TokenIntroducer{Source, Entry.Span, Entry.PrePruneOrdinal};
            }

            core::Name internToken(const Token& IdentifierToken);
            static std::string describeTokenKind(TokenKind Kind);
            std::string describeToken(const Token& Entry) const;
            std::string_view tokenRaw(const Token& Entry) const noexcept
            {
                return Cursor.raw(Entry);
            }

            SourceRange spanFrom(SourceLocation Start) const noexcept;
            SourceRange currentSpan() const noexcept
            {
                return peek().Span;
            }

            void reportExpected(std::string Expected);
            void reportUnexpected(std::string ContextName);
            void reportInvalidSyntax(SourceRange Span, std::string ContextName, std::string Description);
            void reportInvalidModifier(SourceRange Span, std::string ContextName, std::string Description);
            void reportAdjacency(SourceRange Span, std::string Description);
            void reportNestingLimit(std::string ContextName);
            void reportUnclosed(SourceRange OpeningSpan, std::string Expected);

            void synchronizeToSlotBoundary(ast::DeclSlotKind Slot);
            void synchronizeToDeclBoundary();
            void synchronizeToStmtBoundary();

            bool enterRecursion(std::string_view ContextName);
            void leaveRecursion() noexcept;

            struct RecursionScope final
            {
                    ParserImpl& Owner;
                    bool Active = false;

                    RecursionScope(ParserImpl& Owner, std::string_view ContextName)
                        : Owner(Owner),
                          Active(Owner.enterRecursion(ContextName))
                    {
                    }

                    ~RecursionScope()
                    {
                        if (Active)
                        {
                            Owner.leaveRecursion();
                        }
                    }

                    explicit operator bool() const noexcept
                    {
                        return Active;
                    }
            };

            FrontendContext& Context;
            ast::ASTContext& Ast;
            TokenCursor Cursor;
            core::SourceId Source;
            std::size_t MaxRecursionDepth = 0;
            std::size_t RecursionDepth = 0;
            bool HasError = false;

        private:
            // Internal type helpers (parser_type.cpp)
            std::span<const ast::TypeSegmentSuffix> parseTypeSegmentSuffixes();
            ast::TypeSegment parseTypeHeadSegment();
            ast::TypeSegment parseTypeMemberSegment();

            // Internal expression helpers (parser_expr.cpp)
            ast::Expr* parseIfExpr(bool IsComptime, SourceLocation StartLoc);
            ast::Expr* parseLambdaExpr(std::span<const ast::Attribute> LeadingAttributes, bool IsComptime, bool IsAsync, SourceRange AsyncSpan, SourceLocation StartLoc);
            ast::Expr* parseOrElseExprImpl(ast::Expr* Seed);
            ast::Expr* parseOrElseTail(ast::Expr* First);
            ast::Expr* parseLogicalOrExpr(ast::Expr* Seed);
            ast::Expr* parseLogicalAndExpr(ast::Expr* Seed);
            ast::Expr* parseComparisonTail(ast::Expr* Left);
            ast::Expr* parseRangeExpr(ast::Expr* Seed);
            ast::Expr* parseRangeTail(ast::Expr* Left);
            ast::Expr* parseBitOrExprPrecedence(Precedence MinPrecedence, ast::Expr* Seed);
            ast::Expr* parseUnaryExpr(ast::Expr* Seed);
            ast::Expr* parsePostfixTail(ast::Expr* Result);
            ast::Expr* parsePrimaryExpr();
            ast::Expr* parseParenOrTupleExpr();
            ast::Expr* parseTupleExprTail(ast::Expr* FirstExpr, SourceLocation FirstStart, SourceRange OpenSpan);
            ast::Expr* parseCollectionLiteral();
            ast::Expr* parseSuperExpr();
            ast::Expr* parseNewExpr();
            template <typename ExprT>
            ast::Expr* parseKeywordExpr();
            bool canStartBitOrExpr() const noexcept;

            // Internal quote helpers (parser_quote.cpp)
            std::span<const ast::QuoteToken> parseQuoteTokenSequence(TokenKind StopKind, SourceRange OpenSpan, CloseDelimiterMask EnclosingCloses);

            // Internal decl helpers (parser_decl.cpp)
            ast::Decl* parseImportDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc);
            ast::Decl* parseDeclWithPrefix(ast::DeclSlotKind Slot, std::span<const ast::Attribute> InitialAttributes, SourceLocation InitialStart, bool HasInitialAttributes, bool AllowImport = false);
            ast::Decl* parseEnumCaseDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc);
            void parseInstanceMethodName(ast::TypeNode*& OutQualifier, ast::DeclName& OutName);
            ast::Decl* parseFuncDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, bool IsInstanceMethod, bool AllowBodyless, bool AllowCVariadic);
            ast::Decl* parseCompositeTypeCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, ast::CompositeTypeKind Kind, bool AllowBodyless);
            ast::Decl* parseInterfaceDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers);
            ast::Decl* parseTypeAliasCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers);
            ast::Decl* parseExtendDeclCore(ast::DeclModifiers Modifiers);
            ast::Decl* parseAttributeDeclCore(ast::DeclModifiers Modifiers);
            ast::Decl* parseDecoratorDeclCore(ast::DeclModifiers Modifiers);
            ast::ComptimeDeclIf* parseComptimeDeclIf(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, SourceLocation StartLoc);
            ast::Decl* parseComptimeDeclFor(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, ast::DeclName Label, SourceLocation StartLoc);
            ast::Decl* parseComptimeBreakDecl(ast::DeclSlotKind Slot);
            ast::Decl* parseComptimeContinueDecl(ast::DeclSlotKind Slot);
            ast::DeclSpliceBranch parseDeclSpliceBranch(ast::DeclSlotKind Slot);
            std::span<ast::Decl* const> parseDeclListUntilRBrace(ast::DeclSlotKind Slot);
            void parseFuncModifiersInto(ast::DeclModifiers& Modifiers, std::string_view ContextName, bool AllowStandaloneComptime);
            void validateDeclModifiers(ast::DeclSlotKind Slot, std::string_view ConstructName, const ast::DeclModifiers& Modifiers, bool AllowAttributes, bool AllowDecorators, bool AllowTemplate, bool AllowVisibility, bool AllowStatic, bool AllowComptime, bool AllowCoroutine = false, bool ComptimeRequiresStatic = false);

            // Internal stmt helpers (parser_stmt.cpp)
            ast::IfStmt* parseIfStmt();
            ast::ComptimeIfStmt* parseComptimeIfStmt();
            ast::SwitchStmt* parseSwitchStmt();
            ast::Stmt* parseWhileStmt();
            ast::Stmt* parseDoWhileStmt();
            ast::Stmt* parseForStmt();
            ast::Stmt* parseComptimeForStmt();
            ast::Stmt* parseReturnStmt();
            ast::Stmt* parseBreakStmt();
            ast::Stmt* parseContinueStmt();
            ast::Stmt* parseComptimeBreakStmt();
            ast::Stmt* parseComptimeContinueStmt();
            ast::Stmt* parseDeferStmt();
            ast::Stmt* parseYieldStmt();
            std::span<ast::Stmt* const> parseSimpleStmtList();
    };
} // namespace ink::frontend::parser::detail

#endif
