#ifndef INK_FRONTEND_PARSER_INTERNAL_H
#define INK_FRONTEND_PARSER_INTERNAL_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "token_cursor.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ink::frontend::parser::detail
{
    using core::DiagnosticKind;
    using core::DiagnosticRelatedKind;
    using core::SourceLocation;
    using core::SourceRange;
    using tokenizer::Token;
    using tokenizer::TokenKind;

    // Single-TU enums are forward-declared here and defined in their owning .cpp file.
    enum class Precedence : std::uint8_t;
    enum class CloseDelimiterMask : std::uint8_t;
    enum class DeclModifier : std::uint8_t;

    enum class DeclListKind : std::uint8_t
    {
        TranslationUnit,
        CodeSlot,
        Braced,
    };

    struct ParsedDeclPrefix
    {
            ast::DeclModifiers Modifiers;
            SourceRange VisibilitySpan;
            SourceRange StaticSpan;
            SourceRange ComptimeSpan;
            SourceLocation StartLocation;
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

        private:
            // --- Declarations (parser_decl.cpp) ---
            ast::Decl* parseVarDeclCore(ast::DeclSlotKind Slot, const ParsedDeclPrefix& Prefix);
            ast::SpliceDecl* parseSpliceDecl(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes = {}, SourceLocation OverrideStart = {});

            // --- Types & base clauses (parser_type.cpp) ---
            ast::TypeNode* parseType();
            ast::NamedType* parseNamedType();
            ast::FuncType* parseFuncType(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc);
            ast::ExpandableType parseExpandableType();
            std::span<const ast::BaseItem> parseBaseClause();
            std::span<const ast::BaseItem> parseBaseItemList(bool StopAtRBrace);
            ast::BaseItem parseBaseItem();
            ast::ComptimeBaseIf* parseComptimeBaseIf();
            ast::ComptimeBaseBranch parseComptimeBaseBranch();
            void parseInstanceMethodName(ast::TypeNode*& OutQualifier, ast::DeclName& OutName);
            bool skipTypeSegmentSuffixes(TokenCursor::LookaheadScanner& Scan) const noexcept;
            bool hasInstanceMethodQualifierDot() const noexcept;
            bool hasDotAfterTypeSegmentSuffixes() const noexcept;

            // --- Statements (parser_stmt.cpp) ---
            std::span<const ast::Stmt* const> parseStmtList(TokenKind StopKind = TokenKind::RBrace);
            ast::BlockStmt* parseBlock();
            ast::SpliceBlockStmt* parseSpliceBlock();
            ast::Stmt* parseStmt();
            ast::DeclStmt* parseLocalDeclStmt(std::span<const ast::Attribute> Attributes = {}, SourceLocation StartLoc = {});
            ast::Stmt* parseSimpleStmt(bool ConsumeSemicolon);
            ast::Stmt* parseSimpleStmtFromExpr(ast::Expr* LeftExpr, bool ConsumeSemicolon);
            ast::InitExprHeader parseInitExprHeader();
            ast::ForHeader parseForHeader(bool IsAwait);
            ast::ForInHeader parseForInHeader();
            ast::ComptimeStmtBranch parseComptimeStmtBranch();
            bool hasTopLevelSemicolonBeforeRParen() const noexcept;

            // --- Expressions (parser_expr.cpp) ---
            ast::Expr* parseExpr();
            ast::Expr* parseOrElseExpr(ast::Expr* Seed = nullptr);
            ast::Expr* parseOrElseExprWithLeadingAttrs(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc);
            ast::SpliceExpr* parseSpliceExpr(ast::TokenOrigin* OutIntroducer = nullptr);
            ast::DynamicIdentExpr* parseDynamicIdentExpr(ast::TokenOrigin* OutIntroducer = nullptr);
            template <typename ExprT>
            ExprT* parseInterpolation(ast::TokenOrigin* OutIntroducer);
            std::optional<ast::Expr*> parseRawInterpolationBody(const Token& DollarToken, bool IsDynamicIdent, std::string_view ContextName);

            // --- Quote (parser_quote.cpp) ---
            ast::QuoteExpr* parseQuoteExpr();

            // --- Shared helpers (parser_core.cpp) ---
            bool skipDeclName(TokenCursor::LookaheadScanner& Scan) const noexcept;
            std::optional<CursorItem> peekAfterDeclName() const noexcept;
            ast::DeclName parseDeclName(ast::TokenOrigin* OutIntroducer = nullptr);
            ast::BindingName parseBindingName(ast::TokenOrigin* OutIntroducer = nullptr);
            ast::BindingTarget* parseBindingTarget();
            ast::BindingTarget* parseTupleBinding();
            ast::MetaPath parseMetaPath();
            std::span<const ast::Attribute> parseAttributes();
            std::span<const ast::Decorator> parseDecorators();
            ast::TemplateHeader* parseTemplateHeader();
            std::span<const ast::TemplateParam> parseTemplateParamList();
            ast::WhereClause* parseWhereClause();
            std::span<const ast::Argument> parseArgumentList(TokenKind Opening = TokenKind::LParen);
            ast::ParamList parseParamList(bool AllowCVariadic);
            ast::SpliceItem parseSpliceItem(ast::TokenOrigin* OutIntroducer = nullptr);
            void parseParamPackOrDefault(bool& OutIsPack, std::uint32_t& OutEllipsisOrdinal, const ast::Expr*& OutDefaultValue, std::string_view ContextName, std::string_view PackDefaultMessage, bool RejectDefault = false, std::string_view RejectDefaultMessage = {});
            bool tryConsumeCVariadic(bool HasPrecedingParams, bool AllowCVariadic, std::string_view ContextName, std::string_view PrecedingMessage, bool& OutHasCVariadic, SourceRange& OutVariadicSpan);
            ast::RefModifierKind parseOptionalRefModifier();
            std::span<const ast::MetaOption> parseMetaOptionList();
            std::size_t functionModifierCount() const noexcept;
            void parseFuncModifiersInto(ParsedDeclPrefix& Prefix, std::string_view ContextName);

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
                return Cursor.peekItem(0).isToken(Kind);
            }

            bool checkAt(std::size_t Offset, TokenKind Kind) const noexcept
            {
                return Cursor.peekItem(Offset).isToken(Kind);
            }

            bool isFuncTypeKeyword() const noexcept
            {
                return check(TokenKind::KwFunc) || check(TokenKind::KwFuncPtr);
            }

            // Enter the expected production on a spaced prefix too, so it
            // can diagnose adjacency at the original delimiter.
            bool isAtSpliceExpr() const noexcept
            {
                const auto Item = Cursor.peekItem();
                return Item.isSpliceExpr() || (Item.isToken(TokenKind::Dollar) && checkAt(1, TokenKind::LParen));
            }

            bool isAtDynamicIdent() const noexcept
            {
                const auto Item = Cursor.peekItem();
                return Item.isDynamicIdent() || (Item.isToken(TokenKind::Dollar) && checkAt(1, TokenKind::Hash));
            }

            bool isAtDeclNameStart() const noexcept
            {
                return check(TokenKind::Identifier) || isAtDynamicIdent();
            }

            bool isAtSpliceBlockStart() const noexcept
            {
                return check(TokenKind::Dollar) && checkAt(1, TokenKind::LBrace);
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
            void expectTerminatingSemicolon(ast::DeclSlotKind Slot = ast::DeclSlotKind::Local);
            bool expectClosing(TokenKind ClosingKind, SourceRange OpeningSpan);

            bool matchPackEllipsis(std::uint32_t& OutOrdinal) noexcept
            {
                if (check(TokenKind::Ellipsis))
                {
                    OutOrdinal = advance().PrePruneOrdinal;
                    return true;
                }
                OutOrdinal = Token::InvalidPrePruneOrdinal;
                return false;
            }

            void checkAdjacent(const Token& First, const Token& Second, std::string_view Message)
            {
                if (!TokenCursor::areAdjacent(First, Second))
                {
                    reportAdjacency(SourceRange(First.Span.getBegin(), Second.Span.getEnd()), Message);
                }
            }

            ast::Expr* parseBracketedExpr()
            {
                const SourceRange BracketOpen = advance().Span;
                ast::Expr* Inner = parseExpr();
                expectClosing(TokenKind::RBracket, BracketOpen);
                return Inner;
            }

            template <typename ParseItemFn>
            void parseCommaSeparated(TokenKind Closing, ParseItemFn&& ParseItem)
            {
                const auto AtStop = [this, Closing]()
                {
                    return check(Closing);
                };
                parseCommaSeparated(AtStop, std::forward<ParseItemFn>(ParseItem));
            }

            template <typename StopFn, typename ParseItemFn>
            void parseCommaSeparated(StopFn&& AtStop, ParseItemFn&& ParseItem)
            {
                while (!atEnd() && !AtStop())
                {
                    if constexpr (std::is_same_v<decltype(ParseItem()), bool>)
                    {
                        if (!ParseItem())
                        {
                            break;
                        }
                    }
                    else
                    {
                        ParseItem();
                    }
                    if (!match(TokenKind::Comma))
                    {
                        break;
                    }
                }
            }

            template <typename NormalParamType, typename ParseNormalFn>
            void parseSpliceableParam(std::vector<ast::SpliceableParam<NormalParamType>>& Params, ParseNormalFn&& ParseNormal)
            {
                const SourceLocation ParamStart = peek().Span.getBegin();
                ast::TokenOrigin Intro;
                if (isAtSpliceExpr())
                {
                    const ast::SpliceItem Item = parseSpliceItem(&Intro);
                    Params.push_back({Item, Intro, spanFrom(ParamStart)});
                    return;
                }
                NormalParamType Normal;
                ParseNormal(Normal, Intro);
                Params.push_back({Normal, Intro, spanFrom(ParamStart)});
            }

            template <typename ParseBodyFn>
            auto parseSpliceBraceBody(std::string_view AdjacencyMessage, ParseBodyFn&& ParseBody)
            {
                const Token& DollarToken = advance();
                checkAdjacent(DollarToken, peek(), AdjacencyMessage);
                const SourceRange BraceOpen = advance().Span;
                const SourceRange GroupOpen(DollarToken.Span.getBegin(), BraceOpen.getEnd());
                auto Body = ParseBody();
                expectClosing(TokenKind::RBrace, GroupOpen);
                return std::pair{std::move(Body), spanFrom(DollarToken.Span.getBegin())};
            }

            template <typename BranchType, typename ParseBranchFn>
            std::span<const BranchType> parseElifBranches(ParseBranchFn&& ParseBranch)
            {
                std::vector<BranchType> ElifBranches;
                while (check(TokenKind::KwElif))
                {
                    const SourceLocation ElifStart = advance().Span.getBegin();
                    ast::Expr* ElifCond = parseParenthesizedExpr();
                    auto ElifBody = ParseBranch();
                    ElifBranches.push_back(BranchType{ElifCond, std::move(ElifBody), spanFrom(ElifStart)});
                }
                return Ast.copySpan(ElifBranches);
            }

            template <typename BranchType, typename ParseBranchFn>
            std::optional<BranchType> parseComptimeElseBranch(std::string_view ContextName, ParseBranchFn&& ParseBranch)
            {
                if (!match(TokenKind::KwElse))
                {
                    return std::nullopt;
                }
                // A malformed chain is flat. Consume it without growing the host stack
                // and keep any trailing else attached to the rejected branch.
                bool Recovering = false;
                while (check(TokenKind::KwIf) || (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwIf)))
                {
                    Recovering = true;
                    const bool IsComptime = check(TokenKind::KwComptime);
                    reportInvalidSyntax(peek().Span, ContextName, IsComptime ? "use 'elif' instead of 'else comptime if'" : "use 'elif' instead of 'else if'");
                    if (IsComptime)
                    {
                        advance();
                    }
                    advance();
                    parseParenthesizedExpr();
                    (void)ParseBranch();
                    while (check(TokenKind::KwElif))
                    {
                        advance();
                        parseParenthesizedExpr();
                        (void)ParseBranch();
                    }
                    if (!match(TokenKind::KwElse))
                    {
                        return std::nullopt;
                    }
                }
                if (Recovering)
                {
                    (void)ParseBranch();
                    return std::nullopt;
                }
                return ParseBranch();
            }

            template <typename ParseFn, typename FallbackFn>
            auto parseParenthesized(ParseFn&& ParseInner, FallbackFn&& MakeFallback)
            {
                const SourceRange OpenSpan = peek().Span;
                if (!expect(TokenKind::LParen))
                {
                    return MakeFallback();
                }
                auto Value = ParseInner();
                expectClosing(TokenKind::RParen, OpenSpan);
                return Value;
            }

            ast::Expr* parseParenthesizedExpr()
            {
                return parseParenthesized(
                    [this]()
                    {
                        return parseExpr();
                    },
                    [this]() -> ast::Expr*
                    {
                        return Ast.make<ast::ErrorExpr>(currentSpan());
                    });
            }

            ast::InitExprHeader parseParenthesizedInitExprHeader()
            {
                return parseParenthesized(
                    [this]()
                    {
                        return parseInitExprHeader();
                    },
                    [this]()
                    {
                        const SourceRange Span = currentSpan();
                        return ast::InitExprHeader{{}, Ast.make<ast::ErrorExpr>(Span), Span};
                    });
            }

            ast::ForHeader parseParenthesizedForHeader(bool IsAwait = false)
            {
                return parseParenthesized(
                    [this, IsAwait]()
                    {
                        return parseForHeader(IsAwait);
                    },
                    []()
                    {
                        return ast::ForHeader{};
                    });
            }

            ast::TokenOrigin introducerFromToken(const Token& Entry) const noexcept
            {
                return ast::TokenOrigin{Source, Entry.Span, Entry.PrePruneOrdinal};
            }

            const ast::DeclModifiers* internModifiers(const ast::DeclModifiers& Modifiers)
            {
                return Modifiers.empty() ? nullptr : Ast.make<ast::DeclModifiers>(Modifiers);
            }

            core::Name internPreviousIdentifier()
            {
                return Cursor.previousIdentifierName(Ast);
            }

            SourceRange spanFrom(SourceLocation Start) const noexcept;
            SourceRange currentSpan() const noexcept
            {
                return peek().Span;
            }

            void reportExpected(std::string_view Expected);
            void reportUnexpected(std::string_view ContextName);
            void reportInvalidSyntax(SourceRange Span, std::string_view ContextName, std::string_view Description);
            void reportInvalidModifier(SourceRange Span, std::string_view ContextName, std::string_view Description);
            void reportAdjacency(SourceRange Span, std::string_view Description);
            void reportNestingLimit(std::string_view ContextName);
            void reportUnclosed(SourceRange OpeningSpan, std::string_view Expected);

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

            // Internal type helpers (parser_type.cpp)
            std::span<const ast::TypeSegmentSuffix> parseTypeSegmentSuffixes();
            ast::TypeSegment parseTypeHeadSegment();
            ast::TypeSegment parseTypeMemberSegment();

            // Internal expression helpers (parser_expr.cpp)
            ast::Expr* parseIfExpr(bool IsComptime, SourceLocation StartLoc);
            ast::Expr* parseLambdaExpr(std::span<const ast::Attribute> LeadingAttributes, bool IsComptime, bool IsAsync, SourceRange AsyncSpan, SourceLocation StartLoc);
            std::span<const ast::CaptureItem> parseLambdaCaptureList();
            std::span<const ast::LambdaParam> parseLambdaParamList();
            ast::ExpandableExpr parseExpandableExpr();
            ast::Expr* parseLogicalOrExpr(ast::Expr* Seed);
            ast::Expr* parseLogicalAndExpr(ast::Expr* Seed);
            ast::Expr* parseComparisonTail(ast::Expr* Left);
            ast::Expr* parseRangeExpr(ast::Expr* Seed);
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
            std::span<const ast::QuoteToken> parseQuoteTokenSequence(TokenKind StopKind, CloseDelimiterMask EnclosingCloses);

            // Internal decl helpers (parser_decl.cpp)
            ast::DottedName parseDottedName(std::string_view MissingFirstExpected);
            core::Name parseOptionalAlias();
            ast::Decl* parseImportDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc);
            SourceLocation declarationStart(const ParsedDeclPrefix& Prefix) const noexcept
            {
                return Prefix.StartLocation.isValid() ? Prefix.StartLocation : peek().Span.getBegin();
            }

            ParsedDeclPrefix parseDeclPrefix(std::span<const ast::Attribute> InitialAttributes);
            ast::Decl* parseDeclWithPrefix(ast::DeclSlotKind Slot, std::span<const ast::Attribute> InitialAttributes = {}, SourceLocation InitialStart = {}, bool AllowImport = false);
            ast::Decl* parseEnumCaseDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc);
            ast::Decl* parseFuncDeclCore(ast::DeclSlotKind Slot, const ParsedDeclPrefix& Prefix);
            ast::Decl* parseCompositeTypeCore(ast::DeclSlotKind Slot, const ParsedDeclPrefix& Prefix, ast::CompositeTypeKind Kind);
            ast::Decl* parseInterfaceDeclCore(ast::DeclSlotKind Slot, const ParsedDeclPrefix& Prefix);
            ast::Decl* parseTypeAliasCore(ast::DeclSlotKind Slot, const ParsedDeclPrefix& Prefix);
            ast::Decl* parseExtendDeclCore(const ParsedDeclPrefix& Prefix);
            ast::Decl* parseAttributeDeclCore(const ParsedDeclPrefix& Prefix);
            ast::Decl* parseDecoratorDeclCore(const ParsedDeclPrefix& Prefix);
            ast::ComptimeDeclIf* parseComptimeDeclIf(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, SourceLocation StartLoc);
            ast::Decl* parseComptimeDeclFor(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, ast::DeclName Label, SourceLocation StartLoc);
            template <typename DeclT>
            ast::Decl* parseComptimeJumpDecl(ast::DeclSlotKind Slot);
            ast::DeclSpliceBranch parseDeclSpliceBranch(ast::DeclSlotKind Slot);
            std::span<const ast::Decl* const> parseDeclList(ast::DeclSlotKind Slot, DeclListKind Kind = DeclListKind::Braced);
            void validateDeclModifiers(std::string_view ConstructName, const ParsedDeclPrefix& Prefix, DeclModifier Allowed);

            // Internal stmt helpers (parser_stmt.cpp)
            ast::IfStmt* parseIfStmt();
            ast::ComptimeIfStmt* parseComptimeIfStmt();
            ast::SwitchStmt* parseSwitchStmt();
            ast::Stmt* parseWhileStmt();
            ast::Stmt* parseDoWhileStmt();
            ast::Stmt* parseForStmt();
            ast::Stmt* parseComptimeForStmt();
            ast::Stmt* parseReturnStmt();
            template <typename StmtT>
            ast::Stmt* parseLabeledJumpStmt(bool IsComptime);
            ast::Stmt* parseDeferStmt();
            ast::Stmt* parseYieldStmt();
            std::span<const ast::Stmt* const> parseSimpleStmtList();
    };
} // namespace ink::frontend::parser::detail

#endif
