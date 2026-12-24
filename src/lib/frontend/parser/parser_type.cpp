#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    bool ParserImpl::skipTypeSegmentSuffixes(TokenCursor::LookaheadScanner& Scan) const noexcept
    {
        while (true)
        {
            const CursorItem Item = Scan.peekItem();
            if (Item.isToken(TokenKind::LBracket))
            {
                if (!Scan.skipBalancedDelimiter())
                {
                    return false;
                }
                continue;
            }
            if (Item.isToken(TokenKind::Ellipsis))
            {
                TokenCursor::LookaheadScanner Next = Scan;
                Next.advanceRaw();
                if (Next.peekItem().isToken(TokenKind::LBracket))
                {
                    if (!Next.skipBalancedDelimiter())
                    {
                        return false;
                    }
                    Scan = Next;
                    continue;
                }
            }
            break;
        }
        return true;
    }

    bool ParserImpl::hasInstanceMethodQualifierDot() const noexcept
    {
        TokenCursor::LookaheadScanner Scan = Cursor.lookahead();
        const CursorItem First = Scan.peekItem();
        if (First.isToken(TokenKind::LParen))
        {
            if (!Scan.skipBalancedDelimiter())
            {
                return false;
            }
        }
        else if (First.isSpliceExpr())
        {
            if (Scan.isPreparsedPlaceholder())
            {
                Scan.advanceRaw();
            }
            else
            {
                Scan.advanceRaw();
                if (!Scan.skipBalancedDelimiter())
                {
                    return false;
                }
            }
        }
        else if (First.isToken(TokenKind::Identifier) || First.isDynamicIdent())
        {
            if (!skipDeclName(Scan))
            {
                return false;
            }
        }
        else
        {
            return false;
        }
        return skipTypeSegmentSuffixes(Scan) && Scan.peekItem().isToken(TokenKind::Dot);
    }

    bool ParserImpl::hasDotAfterTypeSegmentSuffixes() const noexcept
    {
        TokenCursor::LookaheadScanner Scan = Cursor.lookahead();
        return skipTypeSegmentSuffixes(Scan) && Scan.peekItem().isToken(TokenKind::Dot);
    }

    void ParserImpl::parseInstanceMethodName(ast::TypeNode*& OutQualifier, ast::DeclName& OutName)
    {
        if (!hasInstanceMethodQualifierDot())
        {
            OutQualifier = nullptr;
            OutName = parseDeclName();
            return;
        }
        const SourceLocation QualStart = peek().Span.getBegin();
        const bool IsParen = check(TokenKind::LParen);
        ast::Expr* ParenInner = nullptr;
        std::span<const ast::TypeSegmentSuffix> ParenSuffixes;
        std::vector<ast::TypeSegment> Segments;
        if (IsParen)
        {
            const SourceRange OpenSpan = advance().Span;
            ParenInner = parseExpr();
            expectClosing(TokenKind::RParen, OpenSpan);
            ParenSuffixes = parseTypeSegmentSuffixes();
        }
        else
        {
            Segments.push_back(parseTypeHeadSegment());
        }
        SourceLocation QualEnd = previous().Span.getEnd();
        expect(TokenKind::Dot);
        while (true)
        {
            const SourceLocation SegStart = peek().Span.getBegin();
            const ast::DeclName SegName = parseDeclName();
            if (hasDotAfterTypeSegmentSuffixes())
            {
                const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
                QualEnd = previous().Span.getEnd();
                Segments.push_back(ast::TypeSegment{SegName, Suffixes, spanFrom(SegStart)});
                expect(TokenKind::Dot);
                continue;
            }
            OutQualifier = IsParen ? static_cast<ast::TypeNode*>(Ast.make<ast::ParenType>(ParenInner, ParenSuffixes, Ast.copySpan(Segments), SourceRange(QualStart, QualEnd))) : static_cast<ast::TypeNode*>(Ast.make<ast::NamedType>(Ast.copySpan(Segments), SourceRange(QualStart, QualEnd)));
            OutName = SegName;
            return;
        }
    }

    std::span<const ast::TypeSegmentSuffix> ParserImpl::parseTypeSegmentSuffixes()
    {
        std::vector<ast::TypeSegmentSuffix> Suffixes;
        while (!atEnd())
        {
            if (check(TokenKind::LBracket))
            {
                const SourceLocation StartLoc = peek().Span.getBegin();
                const std::span<const ast::GenericArg> Args = parseArgumentList(TokenKind::LBracket);
                Suffixes.push_back(ast::TypeSegmentSuffix{Args, spanFrom(StartLoc)});
            }
            else if (check(TokenKind::Ellipsis) && checkAt(1, TokenKind::LBracket))
            {
                const SourceLocation StartLoc = advance().Span.getBegin();
                ast::Expr* Index = parseBracketedExpr();
                Suffixes.push_back(ast::TypeSegmentSuffix{Index, spanFrom(StartLoc)});
            }
            else
            {
                break;
            }
        }
        return Ast.copySpan(Suffixes);
    }

    ast::TypeSegment ParserImpl::parseTypeHeadSegment()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (isAtSpliceExpr())
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
            return ast::TypeSegment{Splice, Suffixes, spanFrom(StartLoc)};
        }
        const ast::DeclName Name = parseDeclName();
        const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
        return ast::TypeSegment{Name, Suffixes, spanFrom(StartLoc)};
    }

    ast::TypeSegment ParserImpl::parseTypeMemberSegment()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        const ast::DeclName Name = parseDeclName();
        const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
        return ast::TypeSegment{Name, Suffixes, spanFrom(StartLoc)};
    }

    ast::NamedType* ParserImpl::parseNamedType()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        std::vector<ast::TypeSegment> Segments;
        Segments.push_back(parseTypeHeadSegment());
        while (match(TokenKind::Dot))
        {
            Segments.push_back(parseTypeMemberSegment());
        }
        return Ast.make<ast::NamedType>(Ast.copySpan(Segments), spanFrom(StartLoc));
    }

    ast::FuncType* ParserImpl::parseFuncType(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc)
    {
        const Token& Keyword = advance();
        const ast::FuncTypeSpelling Spelling = Keyword.is(TokenKind::KwFuncPtr) ? ast::FuncTypeSpelling::FuncPtr : ast::FuncTypeSpelling::Func;
        const SourceRange ParenOpen = peek().Span;
        std::vector<ast::FuncTypeParam> Params;
        bool HasCVariadic = false;
        SourceRange VariadicSpan;
        if (expect(TokenKind::LParen))
        {
            parseCommaSeparated([this]()
                                {
                                    return check(TokenKind::RParen);
                                },
                                true, [&]() -> bool
                                {
                                    if (tryConsumeCVariadic(!Params.empty(), true, "function type parameter list", "C variadic '...' requires at least one preceding parameter type", HasCVariadic, VariadicSpan))
                                    {
                                        return false;
                                    }
                                    Params.push_back(parseExpandableType());
                                    return true;
                                });
            expectClosing(TokenKind::RParen, ParenOpen);
        }
        expect(TokenKind::Arrow);
        ast::TypeNode* ReturnType = parseType();
        return Ast.make<ast::FuncType>(LeadingAttributes, Spelling, Ast.copySpan(Params), HasCVariadic, VariadicSpan, ReturnType, spanFrom(StartLoc));
    }

    ast::TypeNode* ParserImpl::parseType()
    {
        RecursionScope Guard(*this, "type");
        if (!Guard)
        {
            return Ast.make<ast::ErrorType>(currentSpan());
        }
        if (check(TokenKind::Star))
        {
            const SourceLocation StartLoc = advance().Span.getBegin();
            const bool IsConst = match(TokenKind::KwConst);
            const SourceRange PrefixSpan = spanFrom(StartLoc);
            ast::TypeNode* Inner = parseType();
            return Ast.make<ast::PointerType>(Inner, IsConst, PrefixSpan, spanFrom(StartLoc));
        }
        if (check(TokenKind::Amp))
        {
            const SourceLocation StartLoc = advance().Span.getBegin();
            const bool IsConst = match(TokenKind::KwConst);
            const SourceRange PrefixSpan = spanFrom(StartLoc);
            ast::TypeNode* Inner = parseType();
            return Ast.make<ast::ReferenceType>(Inner, IsConst, PrefixSpan, spanFrom(StartLoc));
        }
        if (check(TokenKind::LParen))
        {
            const SourceRange OpenSpan = advance().Span;
            ast::Expr* Inner = parseExpr();
            expectClosing(TokenKind::RParen, OpenSpan);
            const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
            std::vector<ast::TypeSegment> Tail;
            while (match(TokenKind::Dot))
            {
                Tail.push_back(parseTypeMemberSegment());
            }
            return Ast.make<ast::ParenType>(Inner, Suffixes, Ast.copySpan(Tail), spanFrom(OpenSpan.getBegin()));
        }
        if (check(TokenKind::Hash) || isFuncTypeKeyword())
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = check(TokenKind::Hash) ? parseAttributes() : std::span<const ast::Attribute>{};
            if (isFuncTypeKeyword())
            {
                return parseFuncType(Attrs, StartLoc);
            }
            reportExpected("'func' or 'func_ptr' after type attributes");
            return Ast.make<ast::ErrorType>(spanFrom(StartLoc));
        }
        if (isAtDeclNameStart() || isAtSpliceExpr())
        {
            return parseNamedType();
        }
        reportExpected("type");
        return Ast.make<ast::ErrorType>(currentSpan());
    }

    ast::ExpandableType ParserImpl::parseExpandableType()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        ast::TypeNode* Type = parseType();
        std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
        const bool IsPack = matchPackEllipsis(PackOrdinal);
        return ast::ExpandableType{Type, IsPack, PackOrdinal, spanFrom(StartLoc)};
    }

    ast::ComptimeBaseBranch ParserImpl::parseComptimeBaseBranch()
    {
        if (isAtSpliceBlockStart())
        {
            auto [Items, Span] = parseSpliceBraceBody("'$' and '{' must be adjacent in comptime base splice branch", [this]()
                                                      {
                                                          return parseBaseItemList(true);
                                                      });
            return ast::ComptimeBaseBranch{Items, Span};
        }
        const ast::BaseType Single = parseExpandableType();
        return ast::ComptimeBaseBranch{Single, Single.Span};
    }

    ast::ComptimeBaseIf* ParserImpl::parseComptimeBaseIf()
    {
        RecursionScope Guard(*this, "comptime if base clause");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::ComptimeBaseIf>(ast::ComptimeBaseIf{Ast.make<ast::ErrorExpr>(Span), {}, {}, std::nullopt, Span});
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        expect(TokenKind::KwIf);
        ast::Expr* Condition = parseParenthesizedExpr();
        const ast::ComptimeBaseBranch ThenBranch = parseComptimeBaseBranch();
        const auto ElifBranches = parseElifBranches<ast::ComptimeBaseElifBranch>([this]()
                                                                                 {
                                                                                     return parseComptimeBaseBranch();
                                                                                 });
        const auto ElseBranch = parseComptimeElseBranch<ast::ComptimeBaseBranch>(
            "comptime if base clause",
            [this]()
            {
                return parseComptimeBaseBranch();
            },
            [this]()
            {
                (void)parseComptimeBaseIf();
            });
        return Ast.make<ast::ComptimeBaseIf>(ast::ComptimeBaseIf{Condition, ThenBranch, ElifBranches, ElseBranch, spanFrom(StartLoc)});
    }

    ast::BaseItem ParserImpl::parseBaseItem()
    {
        if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwIf))
        {
            ast::ComptimeBaseIf* CondBase = parseComptimeBaseIf();
            return ast::BaseItem{CondBase, CondBase->Span};
        }
        const ast::BaseType Base = parseExpandableType();
        return ast::BaseItem{Base, Base.Span};
    }

    std::span<const ast::BaseItem> ParserImpl::parseBaseItemList(bool StopAtRBrace)
    {
        const auto AtListEnd = [this, StopAtRBrace]() noexcept -> bool
        {
            return StopAtRBrace ? check(TokenKind::RBrace) : (check(TokenKind::LBrace) || check(TokenKind::Semicolon));
        };
        std::vector<ast::BaseItem> Items;
        parseCommaSeparated(AtListEnd, true, [&]()
                            {
                                Items.push_back(parseBaseItem());
                            });
        return Ast.copySpan(Items);
    }

    std::span<const ast::BaseItem> ParserImpl::parseBaseClause()
    {
        const SourceLocation ColonStart = advance().Span.getBegin();
        const std::span<const ast::BaseItem> Items = parseBaseItemList(false);
        if (Items.empty())
        {
            reportInvalidSyntax(spanFrom(ColonStart), "base clause", "base clause requires at least one base item");
        }
        return Items;
    }
} // namespace ink::frontend::parser::detail
