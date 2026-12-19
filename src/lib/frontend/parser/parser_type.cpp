#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    ast::TypeNode* ParserImpl::parseType()
    {
        RecursionScope Guard(*this, "type");
        if (!Guard)
        {
            return Ast.make<ast::ErrorType>(currentSpan());
        }
        if (check(TokenKind::Star) || check(TokenKind::Amp))
        {
            const bool IsPointer = check(TokenKind::Star);
            const SourceLocation Start = advance().Span.getBegin();
            const bool IsConst = match(TokenKind::KwConst);
            const SourceRange PrefixSpan = spanFrom(Start);
            ast::TypeNode* Inner = parseType();
            if (IsPointer)
            {
                return Ast.make<ast::PointerType>(Inner, IsConst, PrefixSpan, spanFrom(Start));
            }
            return Ast.make<ast::ReferenceType>(Inner, IsConst, PrefixSpan, spanFrom(Start));
        }
        if (check(TokenKind::Hash))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            return parseFuncType(Attrs, StartLoc);
        }
        if (isFuncTypeKeyword() || check(TokenKind::KwUnsafe))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            return parseFuncType({}, StartLoc);
        }
        if (check(TokenKind::LParen))
        {
            const SourceRange OpenSpan = advance().Span;
            ast::Expr* Inner = parseExpr();
            expectClosing(TokenKind::RParen, OpenSpan);
            const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
            std::vector<ast::TypeSegment> TailSegments;
            while (match(TokenKind::Dot))
            {
                TailSegments.push_back(parseTypeSegment(parseDeclName()));
            }
            return Ast.make<ast::ParenType>(Inner, Suffixes, Ast.copySpan(TailSegments), spanFrom(OpenSpan.getBegin()));
        }
        if (check(TokenKind::Identifier) || isAtSpliceStart())
        {
            return parseNamedType();
        }
        reportExpected("type");
        return Ast.make<ast::ErrorType>(currentSpan());
    }

    std::span<const ast::TypeSegmentSuffix> ParserImpl::parseTypeSegmentSuffixes()
    {
        std::vector<ast::TypeSegmentSuffix> Suffixes;
        while (!atEnd())
        {
            if (check(TokenKind::LBracket))
            {
                const SourceLocation SuffixStart = peek().Span.getBegin();
                const std::span<const ast::GenericArg> Args = parseGenericArgs();
                Suffixes.push_back(ast::TypeSegmentSuffix{ast::TypeSegmentSuffixKind::GenericArgs, Args, nullptr, spanFrom(SuffixStart)});
            }
            else if (check(TokenKind::Ellipsis) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::LBracket))
            {
                const SourceLocation SuffixStart = advance().Span.getBegin();
                const SourceRange OpenSpan = advance().Span;
                ast::Expr* IndexExpr = parseExpr();
                expectClosing(TokenKind::RBracket, OpenSpan);
                Suffixes.push_back(ast::TypeSegmentSuffix{ast::TypeSegmentSuffixKind::PackIndex, {}, IndexExpr, spanFrom(SuffixStart)});
            }
            else
            {
                break;
            }
        }
        return Ast.copySpan(Suffixes);
    }

    ast::TypeSegment ParserImpl::parseTypeSegment(ast::DeclName Name)
    {
        const SourceLocation SegStart = Name.Span.getBegin();
        const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
        return ast::TypeSegment{Name, Suffixes, spanFrom(SegStart)};
    }

    ast::NamedType* ParserImpl::parseNamedType()
    {
        const ast::DeclName FirstName = parseDeclName();
        return parseNamedTypeFromFirstName(FirstName);
    }

    ast::NamedType* ParserImpl::parseNamedTypeFromFirstName(ast::DeclName FirstName)
    {
        const SourceLocation StartLoc = FirstName.Span.getBegin();
        std::vector<ast::TypeSegment> Segments;
        Segments.push_back(parseTypeSegment(FirstName));
        while (match(TokenKind::Dot))
        {
            Segments.push_back(parseTypeSegment(parseDeclName()));
        }
        return Ast.make<ast::NamedType>(Ast.copySpan(Segments), spanFrom(StartLoc));
    }

    ast::TypeNode* ParserImpl::parseTypeFromFirstDeclName(ast::DeclName FirstName)
    {
        return parseNamedTypeFromFirstName(FirstName);
    }

    std::span<const ast::GenericArg> ParserImpl::parseGenericArgs()
    {
        const SourceRange OpenSpan = peek().Span;
        if (!expect(TokenKind::LBracket))
        {
            return {};
        }
        std::vector<ast::GenericArg> Args;
        if (!check(TokenKind::RBracket))
        {
            while (!atEnd())
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ArgStart = peek().Span.getBegin();
                if (check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Assign))
                {
                    const Token LabelToken = advance();
                    advance();
                    ast::Expr* Value = parseExpr();
                    Args.push_back(ast::GenericArg{true, ast::DeclName::makeIdentifier(internToken(LabelToken), LabelToken.Span), Value, false, spanFrom(ArgStart)});
                }
                else if (isAtSpliceStart())
                {
                    ast::SpliceExpr* Splice = parseSpliceExpr();
                    if (match(TokenKind::Assign))
                    {
                        ast::Expr* Value = parseExpr();
                        Args.push_back(ast::GenericArg{true, ast::DeclName::makeSplice(Splice, Splice->getSourceRange()), Value, false, spanFrom(ArgStart)});
                    }
                    else
                    {
                        ast::Expr* Value = parseExprFromPrimary(Splice);
                        const bool IsPack = match(TokenKind::Ellipsis);
                        Args.push_back(ast::GenericArg{false, {}, Value, IsPack, spanFrom(ArgStart)});
                    }
                }
                else
                {
                    ast::Expr* Value = parseExpr();
                    const bool IsPack = match(TokenKind::Ellipsis);
                    Args.push_back(ast::GenericArg{false, {}, Value, IsPack, spanFrom(ArgStart)});
                }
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
        }
        expectClosing(TokenKind::RBracket, OpenSpan);
        return Ast.copySpan(Args);
    }

    ast::FuncType* ParserImpl::parseFuncType(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc)
    {
        const bool IsUnsafe = match(TokenKind::KwUnsafe);
        if (!isFuncTypeKeyword() || (IsUnsafe && check(TokenKind::KwFuncPtr)))
        {
            reportExpected(IsUnsafe ? "'func'" : "'func' or 'func_ptr'");
            return Ast.make<ast::FuncType>(LeadingAttributes, IsUnsafe, ast::FuncTypeSpelling::Func, std::span<const ast::FuncTypeParam>{}, false, SourceRange{}, Ast.make<ast::ErrorType>(currentSpan()), spanFrom(StartLoc));
        }
        const auto Spelling = advance().is(TokenKind::KwFuncPtr) ? ast::FuncTypeSpelling::FuncPtr : ast::FuncTypeSpelling::Func;
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        std::vector<ast::FuncTypeParam> Params;
        bool HasCVariadic = false;
        SourceRange VariadicSpan;
        while (!atEnd() && !check(TokenKind::RParen))
        {
            const std::size_t Before = Cursor.progressStamp();
            if (check(TokenKind::Ellipsis))
            {
                VariadicSpan = advance().Span;
                HasCVariadic = true;
                match(TokenKind::Comma);
                break;
            }
            const SourceLocation ParamStart = peek().Span.getBegin();
            const ast::ParamModifierKind Modifier = parseLegacyRefModifier();
            ast::TypeNode* ParamType = parseType();
            const bool IsPack = match(TokenKind::Ellipsis);
            Params.push_back(ast::FuncTypeParam{Modifier, ParamType, IsPack, spanFrom(ParamStart)});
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
        expectClosing(TokenKind::RParen, OpenSpan);
        expect(TokenKind::Arrow);
        ast::TypeNode* ReturnType = parseType();
        return Ast.make<ast::FuncType>(LeadingAttributes, IsUnsafe, Spelling, Ast.copySpan(Params), HasCVariadic, VariadicSpan, ReturnType, spanFrom(StartLoc));
    }
} // namespace ink::frontend::parser::detail
