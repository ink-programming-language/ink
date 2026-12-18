#ifndef INK_FRONTEND_PARSER_INTERNAL_H
#define INK_FRONTEND_PARSER_INTERNAL_H

#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_pattern.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"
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
            ast::Decl* parseSpliceDecl(ast::DeclSlotKind Slot);
            ast::Decl* parseSpliceDeclFromSeed(ast::DeclSlotKind Slot, ast::SpliceExpr* Seed);
            ast::ComptimeDeclMatchArm parseComptimeDeclMatchArm(ast::DeclSlotKind Slot);

            // --- Types (parser_type.cpp) ---
            ast::TypeNode* parseType();
            ast::NamedType* parseNamedType();
            ast::NamedType* parseNamedTypeFromFirstName(ast::DeclName FirstName);
            ast::TypeNode* parseTypeFromFirstDeclName(ast::DeclName FirstName);
            ast::FuncType* parseFuncType(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc);
            std::span<const ast::GenericArg> parseGenericArgs();

            // --- Statements (parser_stmt.cpp) ---
            ast::BlockStmt* parseBlock();
            ast::SpliceBlockStmt* parseSpliceBlock();
            ast::Stmt* parseStmt();
            ast::Stmt* parseNonDeclStmt(bool AllowBlockScopedStmts = false);
            ast::Stmt* parseSimpleStmt(bool ConsumeSemicolon);
            ast::Stmt* parseSimpleStmtFromExpr(ast::Expr* LeftExpr, bool ConsumeSemicolon);
            ast::ForHeader parseForHeader(bool AllowRefBinding = false);
            ast::MatchStmtArm parseMatchStmtArm();
            ast::ComptimeMatchStmtArm parseComptimeMatchStmtArm();
            ast::ComptimeStmtBranch parseComptimeStmtBranch();

            // --- Patterns (parser_pattern.cpp) ---
            ast::Pattern* parsePattern();
            ast::Pattern* parsePatternAtom();
            ast::Pattern* parsePatternFromFirstDeclName(ast::DeclName FirstName);
            ast::Pattern* parsePatternAtomFromFirstDeclName(ast::DeclName FirstName);
            ast::Pattern* parsePatternFromBindingPrefix(ast::MutabilityKind Mutability, ast::DeclName Name, SourceLocation StartLoc);
            ast::BindingTarget* parseBindingTarget();
            ast::BindingTarget* parseTupleBinding();

            // --- Expressions (parser_expr.cpp) ---
            ast::Expr* parseExpr();
            ast::Expr* parseLogicalOrExpr();
            ast::Expr* parseLogicalOrExprWithLeadingAttrs(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc);
            ast::Expr* parseExprFromPrimary(ast::Expr* Primary);
            ast::Expr* parseLogicalOrExprFromPrimary(ast::Expr* Primary);
            ast::SpliceExpr* parseSpliceExpr();
            ast::MatchExprArm parseMatchExprArm();
            std::span<const ast::MatchExprArm> parseMatchExprArmList(bool AllowEmpty);

            // --- Quote (parser_quote.cpp) ---
            ast::QuoteExpr* parseQuoteExpr();
            ast::SpliceExpr* makePreparsedSpliceExpr(const PreparsedSpliceInfo& Info);

            // --- Shared helpers (parser_core.cpp) ---
            ast::DeclName parseDeclName();
            ast::BindingName parseBindingName();
            std::span<const ast::Attribute> parseAttributes();
            std::span<const ast::Decorator> parseDecorators();
            ast::TemplateHeader* parseTemplateHeader();
            ast::WhereClause* parseWhereClause();
            std::span<const ast::Argument> parseArgumentList();
            ast::ParamList parseParamList();
            ast::ParamModifierKind parseOptionalParamModifier();
            std::span<const ast::BaseType> parseBaseClause();
            std::span<const ast::MetaOption> parseMetaOptionList();

            // --- Cursor & diagnostics helpers (parser_core.cpp) ---
            const Token& peek(std::size_t Offset = 0) const noexcept
            {
                return Cursor.peek(Offset);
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
                return !Cursor.isPreparsedSplice(0) && peek().is(Kind);
            }

            bool isFuncTypeKeyword(std::size_t Offset = 0) const noexcept
            {
                return !Cursor.isPreparsedSplice(Offset) && peek(Offset).isOneOf(TokenKind::KwFunc, TokenKind::KwFuncPtr);
            }

            bool isAtSpliceStart() const noexcept
            {
                return Cursor.isPreparsedSplice(0) || peek().is(TokenKind::Dollar);
            }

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
            ast::TypeSegment parseTypeSegment(ast::DeclName Name);

            // Internal expression helpers (parser_expr.cpp)
            ast::Expr* parseIfExpr(bool IsComptime, SourceLocation StartLoc);
            ast::Expr* parseMatchExpr(bool IsComptime, SourceLocation StartLoc);
            ast::Expr* parseLambdaExpr(std::span<const ast::Attribute> LeadingAttributes, bool IsComptime, bool IsUnsafe, SourceLocation StartLoc);
            ast::Expr* parseLogicalOrExprImpl(ast::Expr* Seed);
            ast::Expr* parseLogicalAndExpr(ast::Expr* Seed);
            ast::Expr* parseComparisonExpr(ast::Expr* Seed);
            ast::Expr* parseComparisonTail(ast::Expr* Left);
            ast::Expr* parseNullCoalesceExpr(ast::Expr* Seed);
            ast::Expr* parseNullCoalesceTail(ast::Expr* First);
            ast::Expr* parseRangeExpr(ast::Expr* Seed);
            ast::Expr* parseRangeTail(ast::Expr* Left);
            ast::Expr* parseBitOrExprPrecedence(Precedence MinPrecedence, ast::Expr* Seed);
            ast::Expr* parseUnaryExpr(ast::Expr* Seed);
            ast::Expr* parsePostfixExpr(ast::Expr* Seed);
            ast::Expr* parsePrimaryExpr();
            ast::Expr* parseParenOrTupleExpr();
            ast::Expr* parseTupleExprTail(ast::Expr* FirstExpr, SourceLocation FirstStart, SourceRange OpenSpan);
            ast::Expr* parseCollectionLiteral();
            ast::Expr* parseSuperExpr();
            ast::Expr* parseComptimeExpr();
            ast::Expr* parseUnsafeExpr();
            bool canStartBitOrExpr() const noexcept;

            // Internal quote helpers (parser_quote.cpp)
            std::span<const ast::QuoteToken> parseQuoteTokenSequence(TokenKind StopKind, SourceRange OpenSpan, CloseDelimiterMask EnclosingCloses);

            // Internal pattern helpers (parser_pattern.cpp)
            ast::Pattern* parseOrTail(ast::Pattern* FirstAtom);
            ast::RangeBound* parseRangeBound();
            ast::Pattern* parsePathPatternTail(ast::NamedType* Path, SourceLocation StartLoc);
            ast::PatternArgList parsePatternArgList();
            ast::Pattern* parseArrayPattern();
            ast::Pattern* parseParenOrTuplePattern();
            ast::SequencePatternItem parseSequencePatternItem();

            // Internal decl helpers (parser_decl.cpp)
            ast::Decl* parseImportDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc);
            ast::Decl* parseDeclWithPrefix(ast::DeclSlotKind Slot, std::span<const ast::Attribute> InitialAttributes, SourceLocation InitialStart, bool HasInitialAttributes);
            ast::Decl* parseEnumCaseDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc);
            ast::Decl* parseFuncDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, bool IsMethod, bool AllowBodyless);
            ast::Decl* parseCompositeTypeCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, ast::CompositeTypeKind Kind, bool AllowBodyless);
            ast::Decl* parseInterfaceDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers);
            ast::Decl* parseTypeAliasCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers);
            ast::Decl* parseInterfaceAssocTypeCore(ast::DeclModifiers Modifiers);
            ast::Decl* parseAssocTypeBindingCore(ast::DeclModifiers Modifiers);
            ast::Decl* parseExtendDeclCore(ast::DeclModifiers Modifiers);
            ast::Decl* parseAttributeDeclCore(ast::DeclModifiers Modifiers);
            ast::Decl* parseDecoratorDeclCore(ast::DeclModifiers Modifiers);
            ast::ComptimeDeclIf* parseComptimeDeclIf(ast::DeclSlotKind Slot);
            ast::Decl* parseComptimeDeclMatch(ast::DeclSlotKind Slot);
            ast::Decl* parseComptimeDeclFor(ast::DeclSlotKind Slot, core::Name Label = core::NAME_None, SourceRange LabelSpan = {}, SourceLocation OverrideStart = {});
            ast::Decl* parseComptimeBreakDecl(ast::DeclSlotKind Slot);
            ast::Decl* parseComptimeContinueDecl(ast::DeclSlotKind Slot);
            ast::DeclSpliceBranch parseDeclSpliceBranch(ast::DeclSlotKind Slot);
            std::span<ast::Decl* const> parseDeclListUntilRBrace(ast::DeclSlotKind Slot);
            void validateDeclModifiers(ast::DeclSlotKind Slot, std::string_view ConstructName, const ast::DeclModifiers& Modifiers, bool AllowDecorators, bool AllowTemplate, bool AllowVisibility, bool AllowStatic, bool AllowComptime, bool AllowUnsafe = false, bool ComptimeRequiresStatic = false);

            // Internal stmt helpers (parser_stmt.cpp)
            ast::IfStmt* parseIfStmt();
            ast::ComptimeIfStmt* parseComptimeIfStmt();
            ast::Stmt* parseWhileStmt();
            ast::Stmt* parseDoWhileStmt();
            ast::Stmt* parseForStmt();
            ast::Stmt* parseComptimeForStmt();
            ast::Stmt* parseMatchStmt();
            ast::Stmt* parseComptimeMatchStmt();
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
