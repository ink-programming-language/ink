#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    std::span<const ast::GenericArg> ParserImpl::parseGenericArgs()
    {
        const SourceRange OpenSpan = peek().Span;
        if (!expect(TokenKind::LBracket))
        {
            return {};
        }
        std::vector<ast::GenericArg> Args;
        bool SeenNamed = false;
        while (!atEnd() && !check(TokenKind::RBracket))
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation ArgStart = peek().Span.getBegin();
            ast::GenericArg Arg;
            const std::optional<CursorItem> AfterName = peekAfterDeclName(0);
            if (AfterName.has_value() && AfterName->isToken(TokenKind::Assign))
            {
                SeenNamed = true;
                Arg.HasLabel = true;
                Arg.Label = parseDeclName();
                expect(TokenKind::Assign);
                Arg.Value = parseExpr();
            }
            else
            {
                Arg.Value = parseExpr();
                if (check(TokenKind::Ellipsis))
                {
                    const Token EllipsisToken = advance();
                    Arg.IsPackExpansion = true;
                    Arg.KeywordTokenOrdinal = EllipsisToken.PrePruneOrdinal;
                }
                if (SeenNamed)
                {
                    reportInvalidSyntax(spanFrom(ArgStart), "generic argument list", "positional generic argument cannot follow named generic argument");
                }
            }
            Arg.Span = spanFrom(ArgStart);
            Args.push_back(Arg);
            if (!match(TokenKind::Comma))
            {
                break;
            }
            if (check(TokenKind::RBracket))
            {
                break;
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        expectClosing(TokenKind::RBracket, OpenSpan);
        return Ast.copySpan(Args);
    }

    std::span<const ast::TypeSegmentSuffix> ParserImpl::parseTypeSegmentSuffixes()
    {
        std::vector<ast::TypeSegmentSuffix> Suffixes;
        while (!atEnd())
        {
            if (check(TokenKind::LBracket))
            {
                const SourceLocation StartLoc = peek().Span.getBegin();
                const std::span<const ast::GenericArg> Args = parseGenericArgs();
                Suffixes.push_back(ast::TypeSegmentSuffix{ast::TypeSegmentSuffixKind::GenericArgs, Args, nullptr, spanFrom(StartLoc)});
            }
            else if (check(TokenKind::Ellipsis) && checkAt(1, TokenKind::LBracket))
            {
                const SourceLocation StartLoc = advance().Span.getBegin();
                const SourceRange BracketOpen = advance().Span;
                ast::Expr* Index = parseExpr();
                expectClosing(TokenKind::RBracket, BracketOpen);
                Suffixes.push_back(ast::TypeSegmentSuffix{ast::TypeSegmentSuffixKind::PackIndex, {}, Index, spanFrom(StartLoc)});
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
        if (isAtSpliceExpr(0) || (check(TokenKind::Dollar) && checkAt(1, TokenKind::LParen)))
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
            return ast::TypeSegment{true, Splice, {}, Suffixes, spanFrom(StartLoc)};
        }
        const ast::DeclName Name = parseDeclName();
        const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
        return ast::TypeSegment{false, nullptr, Name, Suffixes, spanFrom(StartLoc)};
    }

    ast::TypeSegment ParserImpl::parseTypeMemberSegment()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        const ast::DeclName Name = parseDeclName();
        const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
        return ast::TypeSegment{false, nullptr, Name, Suffixes, spanFrom(StartLoc)};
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
        const Token Keyword = advance();
        const ast::FuncTypeSpelling Spelling = Keyword.is(TokenKind::KwFuncPtr) ? ast::FuncTypeSpelling::FuncPtr : ast::FuncTypeSpelling::Func;
        const SourceRange ParenOpen = peek().Span;
        std::vector<ast::FuncTypeParam> Params;
        bool HasCVariadic = false;
        SourceRange VariadicSpan;
        if (expect(TokenKind::LParen))
        {
            while (!atEnd() && !check(TokenKind::RParen))
            {
                const std::size_t Before = Cursor.progressStamp();
                if (check(TokenKind::Ellipsis))
                {
                    const Token EllipsisToken = advance();
                    if (Params.empty())
                    {
                        reportInvalidSyntax(EllipsisToken.Span, "function type parameter list", "C variadic '...' requires at least one preceding parameter type");
                    }
                    HasCVariadic = true;
                    VariadicSpan = EllipsisToken.Span;
                    match(TokenKind::Comma);
                    break;
                }
                const SourceLocation ParamStart = peek().Span.getBegin();
                ast::TypeNode* ParamType = parseType();
                bool IsPack = false;
                std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
                if (check(TokenKind::Ellipsis))
                {
                    const Token EllipsisToken = advance();
                    IsPack = true;
                    PackOrdinal = EllipsisToken.PrePruneOrdinal;
                }
                Params.push_back(ast::FuncTypeParam{ParamType, IsPack, PackOrdinal, spanFrom(ParamStart)});
                if (!match(TokenKind::Comma))
                {
                    break;
                }
                if (check(TokenKind::RParen))
                {
                    break;
                }
                if (Cursor.progressStamp() == Before)
                {
                    advance();
                }
            }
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
        if (check(TokenKind::Hash) || isFuncTypeKeyword(0))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = check(TokenKind::Hash) ? parseAttributes() : std::span<const ast::Attribute>{};
            if (isFuncTypeKeyword(0))
            {
                return parseFuncType(Attrs, StartLoc);
            }
            reportExpected("'func' or 'func_ptr' after type attributes");
            return Ast.make<ast::ErrorType>(spanFrom(StartLoc));
        }
        if (isAtDeclNameStart(0) || isAtSpliceExpr(0) || (check(TokenKind::Dollar) && (checkAt(1, TokenKind::LParen) || checkAt(1, TokenKind::Hash))))
        {
            return parseNamedType();
        }
        reportExpected("type");
        return Ast.make<ast::ErrorType>(currentSpan());
    }
} // namespace ink::frontend::parser::detail
