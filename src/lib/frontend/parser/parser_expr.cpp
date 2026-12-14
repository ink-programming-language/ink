#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    namespace
    {
        struct InfixOpSpec
        {
                ast::BinaryOpKind Op;
                Precedence Level;
        };

        constexpr Precedence nextPrecedence(Precedence Level) noexcept
        {
            return static_cast<Precedence>(static_cast<std::uint8_t>(Level) + 1U);
        }

        bool hasLeadingZeroTupleIndex(std::string_view Digits) noexcept
        {
            return Digits.size() > 1 && Digits[0] == '0';
        }

        std::optional<ast::BinaryOpKind> lookupComparisonOp(TokenKind Kind) noexcept
        {
            switch (Kind)
            {
            case TokenKind::EqualEqual:
                return ast::BinaryOpKind::Equal;
            case TokenKind::BangEqual:
                return ast::BinaryOpKind::NotEqual;
            case TokenKind::Less:
                return ast::BinaryOpKind::Less;
            case TokenKind::LessEqual:
                return ast::BinaryOpKind::LessEqual;
            case TokenKind::Greater:
                return ast::BinaryOpKind::Greater;
            case TokenKind::GreaterEqual:
                return ast::BinaryOpKind::GreaterEqual;
            case TokenKind::KwIn:
                return ast::BinaryOpKind::In;
            default:
                return std::nullopt;
            }
        }

        std::optional<InfixOpSpec> lookupBitOrOrHigherOp(TokenKind Kind) noexcept
        {
            switch (Kind)
            {
            case TokenKind::Pipe:
                return InfixOpSpec{ast::BinaryOpKind::BitOr, Precedence::BitOr};
            case TokenKind::Caret:
                return InfixOpSpec{ast::BinaryOpKind::BitXor, Precedence::BitXor};
            case TokenKind::Amp:
                return InfixOpSpec{ast::BinaryOpKind::BitAnd, Precedence::BitAnd};
            case TokenKind::ShiftLeft:
                return InfixOpSpec{ast::BinaryOpKind::ShiftLeft, Precedence::Shift};
            case TokenKind::ShiftRight:
                return InfixOpSpec{ast::BinaryOpKind::ShiftRight, Precedence::Shift};
            case TokenKind::Plus:
                return InfixOpSpec{ast::BinaryOpKind::Add, Precedence::Additive};
            case TokenKind::Minus:
                return InfixOpSpec{ast::BinaryOpKind::Sub, Precedence::Additive};
            case TokenKind::Star:
                return InfixOpSpec{ast::BinaryOpKind::Mul, Precedence::Multiplicative};
            case TokenKind::Slash:
                return InfixOpSpec{ast::BinaryOpKind::Div, Precedence::Multiplicative};
            case TokenKind::Percent:
                return InfixOpSpec{ast::BinaryOpKind::Mod, Precedence::Multiplicative};
            default:
                return std::nullopt;
            }
        }
    } // namespace

    ast::Expr* ParserImpl::parseExpr()
    {
        RecursionScope Guard(*this, "expression");
        if (!Guard)
        {
            return Ast.make<ast::ErrorExpr>(currentSpan());
        }
        if (check(TokenKind::KwIf))
        {
            return parseIfExpr(false, peek().Span.getBegin());
        }
        if (check(TokenKind::KwMatch))
        {
            return parseMatchExpr(false, peek().Span.getBegin());
        }
        if (check(TokenKind::KwLambda))
        {
            return parseLambdaExpr({}, false, false, peek().Span.getBegin());
        }
        if (check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1))
        {
            const TokenKind Next = peek(1).Kind;
            if (Next == TokenKind::KwIf)
            {
                const SourceLocation StartLoc = advance().Span.getBegin();
                return parseIfExpr(true, StartLoc);
            }
            if (Next == TokenKind::KwMatch)
            {
                const SourceLocation StartLoc = advance().Span.getBegin();
                return parseMatchExpr(true, StartLoc);
            }
            if (Next == TokenKind::KwLambda)
            {
                const SourceLocation StartLoc = advance().Span.getBegin();
                return parseLambdaExpr({}, true, false, StartLoc);
            }
        }
        if (check(TokenKind::KwUnsafe) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwLambda))
        {
            const SourceLocation StartLoc = advance().Span.getBegin();
            return parseLambdaExpr({}, false, true, StartLoc);
        }
        if (check(TokenKind::Hash))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            if (check(TokenKind::KwLambda))
            {
                return parseLambdaExpr(Attrs, false, false, StartLoc);
            }
            if (check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwLambda))
            {
                advance();
                return parseLambdaExpr(Attrs, true, false, StartLoc);
            }
            if (check(TokenKind::KwUnsafe) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwLambda))
            {
                advance();
                return parseLambdaExpr(Attrs, false, true, StartLoc);
            }
            return parseLogicalOrExprWithLeadingAttrs(Attrs, StartLoc);
        }
        return parseLogicalOrExprImpl(nullptr);
    }

    ast::Expr* ParserImpl::parseIfExpr(bool IsComptime, SourceLocation StartLoc)
    {
        advance();
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        ast::Expr* ThenExpr = parseExpr();
        expect(TokenKind::KwElse);
        ast::Expr* ElseExpr = parseExpr();
        return Ast.make<ast::IfExpr>(IsComptime, Condition, ThenExpr, ElseExpr, spanFrom(StartLoc));
    }

    ast::Expr* ParserImpl::parseMatchExpr(bool IsComptime, SourceLocation StartLoc)
    {
        advance();
        const SourceRange ParenOpen = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Scrutinee = parseExpr();
        expectClosing(TokenKind::RParen, ParenOpen);
        const SourceRange BraceOpen = peek().Span;
        expect(TokenKind::LBrace);
        const std::span<const ast::MatchExprArm> Arms = parseMatchExprArmList(false);
        expectClosing(TokenKind::RBrace, BraceOpen);
        return Ast.make<ast::MatchExpr>(IsComptime, Scrutinee, Arms, spanFrom(StartLoc));
    }

    ast::MatchExprArm ParserImpl::parseMatchExprArm()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (isAtSpliceStart())
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            if (check(TokenKind::Comma) || check(TokenKind::RBrace) || atEnd())
            {
                return ast::MatchExprArm{true, Splice, nullptr, nullptr, nullptr, spanFrom(StartLoc)};
            }
            const ast::DeclName FirstName = ast::DeclName::makeSplice(Splice, Splice->getSourceRange());
            ast::Pattern* Pat = parsePatternFromFirstDeclName(FirstName);
            ast::Expr* Guard = nullptr;
            if (match(TokenKind::KwIf))
            {
                const SourceRange GuardOpen = peek().Span;
                expect(TokenKind::LParen);
                Guard = parseExpr();
                expectClosing(TokenKind::RParen, GuardOpen);
            }
            expect(TokenKind::FatArrow);
            ast::Expr* Body = parseExpr();
            return ast::MatchExprArm{false, nullptr, Pat, Guard, Body, spanFrom(StartLoc)};
        }
        ast::Pattern* Pat = parsePattern();
        ast::Expr* Guard = nullptr;
        if (match(TokenKind::KwIf))
        {
            const SourceRange GuardOpen = peek().Span;
            expect(TokenKind::LParen);
            Guard = parseExpr();
            expectClosing(TokenKind::RParen, GuardOpen);
        }
        expect(TokenKind::FatArrow);
        ast::Expr* Body = parseExpr();
        return ast::MatchExprArm{false, nullptr, Pat, Guard, Body, spanFrom(StartLoc)};
    }

    std::span<const ast::MatchExprArm> ParserImpl::parseMatchExprArmList(bool AllowEmpty)
    {
        std::vector<ast::MatchExprArm> Arms;
        if (check(TokenKind::RBrace) || atEnd())
        {
            if (!AllowEmpty)
            {
                reportExpected("match arm");
            }
            return {};
        }
        while (!atEnd() && !check(TokenKind::RBrace))
        {
            const std::size_t Before = Cursor.progressStamp();
            Arms.push_back(parseMatchExprArm());
            if (!match(TokenKind::Comma))
            {
                break;
            }
            if (check(TokenKind::RBrace) || atEnd())
            {
                break;
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return Ast.copySpan(Arms);
    }

    ast::Expr* ParserImpl::parseLambdaExpr(std::span<const ast::Attribute> LeadingAttributes, bool IsComptime, bool IsUnsafe, SourceLocation StartLoc)
    {
        expect(TokenKind::KwLambda);
        bool HasCaptures = false;
        std::vector<ast::CaptureItem> Captures;
        if (check(TokenKind::LBracket))
        {
            HasCaptures = true;
            const SourceRange CapOpen = advance().Span;
            if (!check(TokenKind::RBracket))
            {
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    const SourceLocation CapStart = peek().Span.getBegin();
                    const ast::ParamModifierKind Modifier = parseOptionalParamModifier();
                    if (match(TokenKind::KwSelf))
                    {
                        Captures.push_back(ast::CaptureItem{Modifier, true, core::NAME_None, nullptr, spanFrom(CapStart)});
                    }
                    else if (check(TokenKind::Identifier))
                    {
                        const Token IdentToken = advance();
                        ast::Expr* Init = match(TokenKind::Assign) ? parseExpr() : nullptr;
                        Captures.push_back(ast::CaptureItem{Modifier, false, internToken(IdentToken), Init, spanFrom(CapStart)});
                    }
                    else
                    {
                        reportExpected("'self' or capture identifier");
                        break;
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
            expectClosing(TokenKind::RBracket, CapOpen);
        }
        const SourceRange ParamOpen = peek().Span;
        expect(TokenKind::LParen);
        std::vector<ast::LambdaParam> Params;
        if (!check(TokenKind::RParen))
        {
            while (!atEnd())
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ParamStart = peek().Span.getBegin();
                const ast::ParamModifierKind Modifier = parseOptionalParamModifier();
                ast::BindingName Name;
                bool ParsedParamSplice = false;
                if (Modifier == ast::ParamModifierKind::None && isAtSpliceStart())
                {
                    ast::SpliceExpr* Splice = parseSpliceExpr();
                    if (match(TokenKind::Ellipsis))
                    {
                        Params.push_back(ast::LambdaParam{true, Splice, ast::ParamModifierKind::None, {}, nullptr, false, nullptr, spanFrom(ParamStart)});
                        ParsedParamSplice = true;
                    }
                    else
                    {
                        Name = ast::BindingName::fromDeclName(ast::DeclName::makeSplice(Splice, Splice->getSourceRange()));
                    }
                }
                else
                {
                    Name = parseBindingName();
                }
                if (!ParsedParamSplice)
                {
                    ast::TypeNode* ParamType = nullptr;
                    bool IsPack = false;
                    ast::Expr* DefaultValue = nullptr;
                    if (match(TokenKind::Colon))
                    {
                        ParamType = parseType();
                        if (match(TokenKind::Ellipsis))
                        {
                            IsPack = true;
                        }
                        else if (match(TokenKind::Assign))
                        {
                            DefaultValue = parseExpr();
                        }
                    }
                    else if (match(TokenKind::Assign))
                    {
                        DefaultValue = parseExpr();
                    }
                    Params.push_back(ast::LambdaParam{false, nullptr, Modifier, Name, ParamType, IsPack, DefaultValue, spanFrom(ParamStart)});
                }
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
        }
        expectClosing(TokenKind::RParen, ParamOpen);
        ast::TypeNode* ReturnType = match(TokenKind::Arrow) ? parseType() : nullptr;
        ast::BlockStmt* BlockBody = nullptr;
        ast::Expr* ExprBody = nullptr;
        if (check(TokenKind::LBrace))
        {
            BlockBody = parseBlock();
        }
        else if (match(TokenKind::FatArrow))
        {
            ExprBody = parseExpr();
        }
        else
        {
            reportExpected("'{' or '=>'");
            ExprBody = Ast.make<ast::ErrorExpr>(currentSpan());
        }
        return Ast.make<ast::LambdaExpr>(LeadingAttributes, IsComptime, IsUnsafe, HasCaptures, Ast.copySpan(Captures), Ast.copySpan(Params), ReturnType, BlockBody, ExprBody, spanFrom(StartLoc));
    }

    ast::Expr* ParserImpl::parseLogicalOrExpr()
    {
        RecursionScope Guard(*this, "expression");
        if (!Guard)
        {
            return Ast.make<ast::ErrorExpr>(currentSpan());
        }
        return parseLogicalOrExprImpl(nullptr);
    }

    ast::Expr* ParserImpl::parseLogicalOrExprWithLeadingAttrs(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc)
    {
        ast::FuncType* FunctionType = parseFuncType(LeadingAttributes, StartLoc);
        auto* Seed = Ast.make<ast::FuncTypeExpr>(FunctionType, FunctionType->getSourceRange());
        return parseLogicalOrExprImpl(Seed);
    }

    ast::Expr* ParserImpl::parseExprFromPrimary(ast::Expr* Primary)
    {
        return parseLogicalOrExprImpl(Primary);
    }

    ast::Expr* ParserImpl::parseLogicalOrExprFromPrimary(ast::Expr* Primary)
    {
        return parseLogicalOrExprImpl(Primary);
    }

    bool ParserImpl::canStartBitOrExpr() const noexcept
    {
        if (isAtSpliceStart())
        {
            return true;
        }
        const Token& Current = peek();
        // '..' immediately followed by '??' must stay a half-open range followed by null-coalescing.
        if (Current.is(TokenKind::NullCoalesce))
        {
            return false;
        }
        // '..' followed by '!is' or '!in' ends the range so ComparisonExpr consumes '!is'/'!in'.
        if (Current.is(TokenKind::Bang) && !Cursor.isPreparsedSplice(1) && peek(1).isOneOf(TokenKind::KwIs, TokenKind::KwIn))
        {
            return false;
        }
        return Current.isOneOf(TokenKind::Plus, TokenKind::Minus, TokenKind::Bang, TokenKind::Tilde, TokenKind::Amp, TokenKind::Star, TokenKind::KwTry, TokenKind::Question, TokenKind::KwFunc, TokenKind::KwUnsafe, TokenKind::Hash, TokenKind::IntegerLiteral, TokenKind::FloatLiteral, TokenKind::CharLiteral, TokenKind::StringLiteral, TokenKind::KwTrue, TokenKind::KwFalse, TokenKind::KwNull, TokenKind::Identifier, TokenKind::Underscore, TokenKind::KwSelf, TokenKind::KwSuper, TokenKind::LParen, TokenKind::LBracket, TokenKind::KwQuote, TokenKind::KwComptime);
    }

    ast::Expr* ParserImpl::parseLogicalOrExprImpl(ast::Expr* Seed)
    {
        ast::Expr* Left = nullptr;
        if (Seed == nullptr && (check(TokenKind::DotDot) || check(TokenKind::DotDotEqual)))
        {
            Left = parseRangeExpr(nullptr);
        }
        else
        {
            Left = parseBitOrExprPrecedence(Precedence::BitOr, Seed);
            if (check(TokenKind::DotDot) || check(TokenKind::DotDotEqual))
            {
                Left = parseRangeTail(Left);
            }
        }
        if (check(TokenKind::NullCoalesce))
        {
            Left = parseNullCoalesceTail(Left);
        }
        Left = parseComparisonTail(Left);
        while (check(TokenKind::AmpAmp))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Right = parseComparisonExpr(nullptr);
            Left = Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::LogicalAnd, OpSpan, Left, Right, SourceRange(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd()));
        }
        while (check(TokenKind::PipePipe))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Right = parseLogicalAndExpr(nullptr);
            Left = Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::LogicalOr, OpSpan, Left, Right, SourceRange(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd()));
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseLogicalAndExpr(ast::Expr* Seed)
    {
        ast::Expr* Left = parseComparisonExpr(Seed);
        while (check(TokenKind::AmpAmp))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Right = parseComparisonExpr(nullptr);
            Left = Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::LogicalAnd, OpSpan, Left, Right, SourceRange(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd()));
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseComparisonExpr(ast::Expr* Seed)
    {
        return parseComparisonTail(parseNullCoalesceExpr(Seed));
    }

    ast::Expr* ParserImpl::parseComparisonTail(ast::Expr* Left)
    {
        if (check(TokenKind::KwIs))
        {
            const SourceRange OpSpan = advance().Span;
            ast::TypeNode* TargetType = parseType();
            return Ast.make<ast::TypeTestExpr>(Left, TargetType, false, OpSpan, SourceRange(Left->getSourceRange().getBegin(), TargetType->getSourceRange().getEnd()));
        }
        if (check(TokenKind::Bang) && !Cursor.isPreparsedSplice(1) && peek(1).isOneOf(TokenKind::KwIs, TokenKind::KwIn))
        {
            const SourceRange BangSpan = advance().Span;
            const Token& Keyword = advance();
            const bool IsTypeTest = Keyword.is(TokenKind::KwIs);
            const SourceRange KwSpan = Keyword.Span;
            const SourceRange OpSpan(BangSpan.getBegin(), KwSpan.getEnd());
            if (IsTypeTest)
            {
                if (!TokenCursor::areAdjacent(BangSpan, KwSpan))
                {
                    reportAdjacency(OpSpan, "'!' and 'is' must be adjacent with no intervening whitespace or comments");
                }
                ast::TypeNode* TargetType = parseType();
                return Ast.make<ast::TypeTestExpr>(Left, TargetType, true, OpSpan, SourceRange(Left->getSourceRange().getBegin(), TargetType->getSourceRange().getEnd()));
            }
            if (!TokenCursor::areAdjacent(BangSpan, KwSpan))
            {
                reportAdjacency(OpSpan, "'!' and 'in' must be adjacent with no intervening whitespace or comments");
            }
            ast::Expr* Right = parseNullCoalesceExpr(nullptr);
            return Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::NotIn, OpSpan, Left, Right, SourceRange(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd()));
        }
        if (!Cursor.isPreparsedSplice(0))
        {
            if (const std::optional<ast::BinaryOpKind> Op = lookupComparisonOp(peek().Kind))
            {
                const SourceRange OpSpan = advance().Span;
                ast::Expr* Right = parseNullCoalesceExpr(nullptr);
                return Ast.make<ast::BinaryExpr>(*Op, OpSpan, Left, Right, SourceRange(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd()));
            }
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseNullCoalesceExpr(ast::Expr* Seed)
    {
        ast::Expr* First = parseRangeExpr(Seed);
        if (!check(TokenKind::NullCoalesce))
        {
            return First;
        }
        return parseNullCoalesceTail(First);
    }

    ast::Expr* ParserImpl::parseNullCoalesceTail(ast::Expr* First)
    {
        std::vector<ast::Expr*> Operands;
        std::vector<SourceRange> OpSpans;
        Operands.push_back(First);
        while (check(TokenKind::NullCoalesce))
        {
            OpSpans.push_back(advance().Span);
            Operands.push_back(parseRangeExpr(nullptr));
        }
        ast::Expr* Result = Operands.back();
        for (std::size_t Index = OpSpans.size(); Index > 0; --Index)
        {
            ast::Expr* Left = Operands[Index - 1];
            const SourceRange OpSpan = OpSpans[Index - 1];
            Result = Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::NullCoalesce, OpSpan, Left, Result, SourceRange(Left->getSourceRange().getBegin(), Result->getSourceRange().getEnd()));
        }
        return Result;
    }

    ast::Expr* ParserImpl::parseRangeExpr(ast::Expr* Seed)
    {
        if (Seed == nullptr && check(TokenKind::DotDot))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* End = canStartBitOrExpr() ? parseBitOrExprPrecedence(Precedence::BitOr, nullptr) : nullptr;
            const SourceLocation RangeEnd = End != nullptr ? End->getSourceRange().getEnd() : OpSpan.getEnd();
            return Ast.make<ast::RangeExpr>(nullptr, End, false, OpSpan, SourceRange(OpSpan.getBegin(), RangeEnd));
        }
        if (Seed == nullptr && check(TokenKind::DotDotEqual))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* End = parseBitOrExprPrecedence(Precedence::BitOr, nullptr);
            return Ast.make<ast::RangeExpr>(nullptr, End, true, OpSpan, SourceRange(OpSpan.getBegin(), End->getSourceRange().getEnd()));
        }
        ast::Expr* Left = parseBitOrExprPrecedence(Precedence::BitOr, Seed);
        if (check(TokenKind::DotDot) || check(TokenKind::DotDotEqual))
        {
            return parseRangeTail(Left);
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseRangeTail(ast::Expr* Left)
    {
        const bool Inclusive = check(TokenKind::DotDotEqual);
        const SourceRange OpSpan = advance().Span;
        ast::Expr* End = (Inclusive || canStartBitOrExpr()) ? parseBitOrExprPrecedence(Precedence::BitOr, nullptr) : nullptr;
        const SourceLocation RangeEnd = End != nullptr ? End->getSourceRange().getEnd() : OpSpan.getEnd();
        return Ast.make<ast::RangeExpr>(Left, End, Inclusive, OpSpan, SourceRange(Left->getSourceRange().getBegin(), RangeEnd));
    }

    ast::Expr* ParserImpl::parseBitOrExprPrecedence(Precedence MinPrecedence, ast::Expr* Seed)
    {
        ast::Expr* Left = parseUnaryExpr(Seed);
        while (!Cursor.isPreparsedSplice(0))
        {
            const std::optional<InfixOpSpec> Spec = lookupBitOrOrHigherOp(peek().Kind);
            if (!Spec.has_value() || Spec->Level < MinPrecedence)
            {
                break;
            }
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Right = parseBitOrExprPrecedence(nextPrecedence(Spec->Level), nullptr);
            Left = Ast.make<ast::BinaryExpr>(Spec->Op, OpSpan, Left, Right, SourceRange(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd()));
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseUnaryExpr(ast::Expr* Seed)
    {
        if (Seed != nullptr)
        {
            // FuncTypeExpr seeds do not accept postfix operators directly.
            if (Seed->getKind() == ast::ExprKind::FuncType)
            {
                return Seed;
            }
            return parsePostfixExpr(Seed);
        }
        if (check(TokenKind::Hash))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            ast::FuncType* FunctionType = parseFuncType(Attrs, StartLoc);
            return Ast.make<ast::FuncTypeExpr>(FunctionType, FunctionType->getSourceRange());
        }
        if (check(TokenKind::KwFunc) || (check(TokenKind::KwUnsafe) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwFunc)))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            ast::FuncType* FunctionType = parseFuncType({}, StartLoc);
            return Ast.make<ast::FuncTypeExpr>(FunctionType, FunctionType->getSourceRange());
        }
        std::optional<ast::UnaryOpKind> UnaryOp;
        SourceRange OpSpan;
        if (check(TokenKind::Plus))
        {
            UnaryOp = ast::UnaryOpKind::Plus;
            OpSpan = advance().Span;
        }
        else if (check(TokenKind::Minus))
        {
            UnaryOp = ast::UnaryOpKind::Minus;
            OpSpan = advance().Span;
        }
        else if (check(TokenKind::Bang))
        {
            UnaryOp = ast::UnaryOpKind::LogicalNot;
            OpSpan = advance().Span;
        }
        else if (check(TokenKind::Tilde))
        {
            UnaryOp = ast::UnaryOpKind::BitNot;
            OpSpan = advance().Span;
        }
        else if (check(TokenKind::Amp))
        {
            UnaryOp = ast::UnaryOpKind::AddressOf;
            OpSpan = advance().Span;
        }
        else if (check(TokenKind::Star))
        {
            UnaryOp = ast::UnaryOpKind::Deref;
            OpSpan = advance().Span;
        }
        else if (check(TokenKind::KwTry))
        {
            UnaryOp = ast::UnaryOpKind::Try;
            OpSpan = advance().Span;
        }
        else if (Cursor.consumeNullableQuestion(OpSpan))
        {
            UnaryOp = ast::UnaryOpKind::Nullable;
        }
        if (UnaryOp.has_value())
        {
            RecursionScope Guard(*this, "unary expression");
            if (!Guard)
            {
                return Ast.make<ast::ErrorExpr>(OpSpan);
            }
            ast::Expr* Operand = parseUnaryExpr(nullptr);
            return Ast.make<ast::UnaryExpr>(*UnaryOp, OpSpan, Operand, SourceRange(OpSpan.getBegin(), Operand->getSourceRange().getEnd()));
        }
        return parsePostfixExpr(nullptr);
    }

    ast::Expr* ParserImpl::parsePostfixExpr(ast::Expr* Seed)
    {
        ast::Expr* Result = Seed != nullptr ? Seed : parsePrimaryExpr();
        while (!atEnd())
        {
            if (check(TokenKind::LParen))
            {
                const SourceRange OpenSpan = advance().Span;
                std::span<const ast::Argument> Args;
                if (!check(TokenKind::RParen))
                {
                    Args = parseArgumentList();
                }
                expectClosing(TokenKind::RParen, OpenSpan);
                Result = Ast.make<ast::CallExpr>(Result, Args, false, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                continue;
            }
            if (check(TokenKind::LBracket))
            {
                const std::span<const ast::GenericArg> Args = parseGenericArgs();
                Result = Ast.make<ast::SubscriptOrGenericExpr>(Result, Args, false, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                continue;
            }
            if (check(TokenKind::Ellipsis) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::LBracket))
            {
                advance();
                const SourceRange OpenSpan = advance().Span;
                ast::Expr* IndexExpr = parseExpr();
                expectClosing(TokenKind::RBracket, OpenSpan);
                Result = Ast.make<ast::PackIndexExpr>(Result, IndexExpr, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                continue;
            }
            if (check(TokenKind::Dot) || check(TokenKind::QuestionDot))
            {
                const bool IsOptional = check(TokenKind::QuestionDot);
                advance();
                if (IsOptional && check(TokenKind::LBracket))
                {
                    const std::span<const ast::GenericArg> Args = parseGenericArgs();
                    Result = Ast.make<ast::SubscriptOrGenericExpr>(Result, Args, true, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                    continue;
                }
                if (IsOptional && check(TokenKind::LParen))
                {
                    const SourceRange OpenSpan = advance().Span;
                    std::span<const ast::Argument> Args;
                    if (!check(TokenKind::RParen))
                    {
                        Args = parseArgumentList();
                    }
                    expectClosing(TokenKind::RParen, OpenSpan);
                    Result = Ast.make<ast::CallExpr>(Result, Args, true, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                    continue;
                }
                if (check(TokenKind::Identifier))
                {
                    const Token& MemberToken = advance();
                    const ast::DeclName Name = ast::DeclName::makeIdentifier(internToken(MemberToken), MemberToken.Span);
                    Result = Ast.make<ast::MemberAccessExpr>(Result, Name, IsOptional, SourceRange(Result->getSourceRange().getBegin(), MemberToken.Span.getEnd()));
                    continue;
                }
                if (check(TokenKind::IntegerLiteral))
                {
                    const Token& IndexToken = advance();
                    const core::NumericBase Base = std::holds_alternative<tokenizer::NumericInfo>(IndexToken.Payload) ? std::get<tokenizer::NumericInfo>(IndexToken.Payload).Base : core::NumericBase::Decimal;
                    const std::string_view RawIndex = tokenRaw(IndexToken);
                    if (Base != core::NumericBase::Decimal)
                    {
                        reportInvalidSyntax(IndexToken.Span, "tuple index access", "tuple index must be a base-10 integer literal");
                        Result = Ast.make<ast::ErrorExpr>(SourceRange(Result->getSourceRange().getBegin(), IndexToken.Span.getEnd()));
                        continue;
                    }
                    if (hasLeadingZeroTupleIndex(RawIndex))
                    {
                        reportInvalidSyntax(IndexToken.Span, "tuple index access", "tuple index cannot have leading zeros");
                        Result = Ast.make<ast::ErrorExpr>(SourceRange(Result->getSourceRange().getBegin(), IndexToken.Span.getEnd()));
                        continue;
                    }
                    const std::string_view IndexText = Ast.copyString(RawIndex);
                    Result = Ast.make<ast::TupleIndexAccessExpr>(Result, IndexText, IndexToken.Span, IsOptional, SourceRange(Result->getSourceRange().getBegin(), IndexToken.Span.getEnd()));
                    continue;
                }
                if (check(TokenKind::FloatLiteral))
                {
                    const Token& FloatToken = advance();
                    std::string_view FirstDigits;
                    SourceRange FirstSpan;
                    std::string_view SecondDigits;
                    SourceRange SecondSpan;
                    if (!Cursor.trySplitDecimalTupleIndex(FloatToken, FirstDigits, FirstSpan, SecondDigits, SecondSpan))
                    {
                        reportInvalidSyntax(FloatToken.Span, "tuple index access", "floating-point literal with exponent cannot be split into tuple indices");
                        Result = Ast.make<ast::ErrorExpr>(SourceRange(Result->getSourceRange().getBegin(), FloatToken.Span.getEnd()));
                        continue;
                    }
                    if (hasLeadingZeroTupleIndex(FirstDigits) || hasLeadingZeroTupleIndex(SecondDigits))
                    {
                        const SourceRange BadSpan = hasLeadingZeroTupleIndex(FirstDigits) ? FirstSpan : SecondSpan;
                        reportInvalidSyntax(BadSpan, "tuple index access", "tuple index cannot have leading zeros");
                        Result = Ast.make<ast::ErrorExpr>(SourceRange(Result->getSourceRange().getBegin(), FloatToken.Span.getEnd()));
                        continue;
                    }
                    const std::string_view FirstCopy = Ast.copyString(FirstDigits);
                    const std::string_view SecondCopy = Ast.copyString(SecondDigits);
                    Result = Ast.make<ast::TupleIndexAccessExpr>(Result, FirstCopy, FirstSpan, IsOptional, SourceRange(Result->getSourceRange().getBegin(), FirstSpan.getEnd()));
                    Result = Ast.make<ast::TupleIndexAccessExpr>(Result, SecondCopy, SecondSpan, false, SourceRange(Result->getSourceRange().getBegin(), SecondSpan.getEnd()));
                    continue;
                }
                if (isAtSpliceStart())
                {
                    ast::SpliceExpr* Splice = parseSpliceExpr();
                    const ast::DeclName Name = ast::DeclName::makeSplice(Splice, Splice->getSourceRange());
                    Result = Ast.make<ast::MemberAccessExpr>(Result, Name, IsOptional, SourceRange(Result->getSourceRange().getBegin(), Splice->getSourceRange().getEnd()));
                    continue;
                }
                reportExpected(IsOptional ? "member name, tuple index, '$(...)', '[', or '('" : "member name, tuple index, or '$(...)'");
                break;
            }
            break;
        }
        return Result;
    }

    ast::Expr* ParserImpl::parsePrimaryExpr()
    {
        if (isAtSpliceStart())
        {
            return parseSpliceExpr();
        }
        const Token& Current = peek();
        switch (Current.Kind)
        {
        case TokenKind::IntegerLiteral:
            {
                const Token& IntToken = advance();
                const auto& Info = std::get<tokenizer::NumericInfo>(IntToken.Payload);
                return Ast.make<ast::IntegerLiteralExpr>(Ast.copyString(tokenRaw(IntToken)), Info.Base, IntToken.Span);
            }
        case TokenKind::FloatLiteral:
            {
                const Token& FloatToken = advance();
                return Ast.make<ast::FloatLiteralExpr>(Ast.copyString(tokenRaw(FloatToken)), FloatToken.Span);
            }
        case TokenKind::CharLiteral:
            {
                const Token& CharToken = advance();
                const auto& Info = std::get<tokenizer::CharInfo>(CharToken.Payload);
                return Ast.make<ast::CharLiteralExpr>(Info.Value, Info.Raw, CharToken.Span);
            }
        case TokenKind::StringLiteral:
            {
                const Token& StrToken = advance();
                const auto& Info = std::get<tokenizer::StringInfo>(StrToken.Payload);
                return Ast.make<ast::StringLiteralExpr>(Ast.copyString(Info.Decoded), Info.Mode, StrToken.Span);
            }
        case TokenKind::KwTrue:
            return Ast.make<ast::BoolLiteralExpr>(true, advance().Span);
        case TokenKind::KwFalse:
            return Ast.make<ast::BoolLiteralExpr>(false, advance().Span);
        case TokenKind::KwNull:
            return Ast.make<ast::NullLiteralExpr>(advance().Span);
        case TokenKind::Identifier:
            {
                const Token& IdentToken = advance();
                return Ast.make<ast::IdentifierExpr>(internToken(IdentToken), IdentToken.Span);
            }
        case TokenKind::Underscore:
            return Ast.make<ast::DiscardExpr>(advance().Span);
        case TokenKind::KwSelf:
            return Ast.make<ast::SelfExpr>(advance().Span);
        case TokenKind::KwSuper:
            return parseSuperExpr();
        case TokenKind::LParen:
            return parseParenOrTupleExpr();
        case TokenKind::LBracket:
            return parseCollectionLiteral();
        case TokenKind::KwQuote:
            return parseQuoteExpr();
        case TokenKind::KwComptime:
            return parseComptimeExpr();
        case TokenKind::KwUnsafe:
            return parseUnsafeExpr();
        default:
            reportExpected("expression");
            return Ast.make<ast::ErrorExpr>(currentSpan());
        }
    }

    ast::Expr* ParserImpl::parseSuperExpr()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        if (match(TokenKind::Dot))
        {
            const ast::DeclName Member = parseDeclName();
            return Ast.make<ast::SuperMemberExpr>(Member, spanFrom(StartLoc));
        }
        if (check(TokenKind::LParen))
        {
            const SourceRange OpenSpan = advance().Span;
            std::span<const ast::Argument> Args;
            if (!check(TokenKind::RParen))
            {
                Args = parseArgumentList();
            }
            expectClosing(TokenKind::RParen, OpenSpan);
            return Ast.make<ast::SuperCallExpr>(Args, spanFrom(StartLoc));
        }
        reportExpected("'.' or '(' after 'super'");
        return Ast.make<ast::ErrorExpr>(spanFrom(StartLoc));
    }

    ast::SpliceExpr* ParserImpl::parseSpliceExpr()
    {
        if (Cursor.isPreparsedSplice(0))
        {
            return makePreparsedSpliceExpr(Cursor.consumePreparsedSplice());
        }
        const Token DollarToken = advance();
        if (!check(TokenKind::LParen))
        {
            reportExpected("'(' after '$'");
            return Ast.make<ast::SpliceExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), spanFrom(DollarToken.Span.getBegin()));
        }
        if (!TokenCursor::areAdjacent(DollarToken, peek()))
        {
            reportAdjacency(SourceRange(DollarToken.Span.getBegin(), peek().Span.getEnd()), "'$' and '(' must be adjacent with no intervening whitespace or comments");
        }
        const SourceRange OpenSpan = advance().Span;
        ast::Expr* Inner = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::SpliceExpr>(Inner, spanFrom(DollarToken.Span.getBegin()));
    }

    ast::Expr* ParserImpl::parseComptimeExpr()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Inner = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::ComptimeExpr>(Inner, spanFrom(StartLoc));
    }

    ast::Expr* ParserImpl::parseUnsafeExpr()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Inner = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::UnsafeExpr>(Inner, spanFrom(StartLoc));
    }

    ast::Expr* ParserImpl::parseParenOrTupleExpr()
    {
        const SourceRange OpenSpan = advance().Span;
        if (match(TokenKind::RParen))
        {
            return Ast.make<ast::TupleExpr>(std::span<const ast::TupleElement>{}, spanFrom(OpenSpan.getBegin()));
        }
        const SourceLocation FirstStart = peek().Span.getBegin();
        ast::Expr* FirstExpr = parseExpr();
        if (check(TokenKind::Ellipsis) || check(TokenKind::Comma))
        {
            return parseTupleExprTail(FirstExpr, FirstStart, OpenSpan);
        }
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::ParenExpr>(FirstExpr, spanFrom(OpenSpan.getBegin()));
    }

    ast::Expr* ParserImpl::parseTupleExprTail(ast::Expr* FirstExpr, SourceLocation FirstStart, SourceRange OpenSpan)
    {
        std::vector<ast::TupleElement> Elements;
        if (match(TokenKind::Ellipsis))
        {
            Elements.push_back(ast::TupleElement{FirstExpr, true, spanFrom(FirstStart)});
            while (match(TokenKind::Comma))
            {
                if (check(TokenKind::RParen))
                {
                    break;
                }
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ElemStart = peek().Span.getBegin();
                ast::Expr* ElemExpr = parseExpr();
                const bool IsPack = match(TokenKind::Ellipsis);
                Elements.push_back(ast::TupleElement{ElemExpr, IsPack, spanFrom(ElemStart)});
                if (Cursor.progressStamp() == Before)
                {
                    advance();
                }
            }
        }
        else
        {
            advance();
            Elements.push_back(ast::TupleElement{FirstExpr, false, FirstExpr->getSourceRange()});
            if (!check(TokenKind::RParen))
            {
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    const SourceLocation ElemStart = peek().Span.getBegin();
                    ast::Expr* ElemExpr = parseExpr();
                    const bool IsPack = match(TokenKind::Ellipsis);
                    Elements.push_back(ast::TupleElement{ElemExpr, IsPack, spanFrom(ElemStart)});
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
            }
        }
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::TupleExpr>(Ast.copySpan(Elements), spanFrom(OpenSpan.getBegin()));
    }

    ast::Expr* ParserImpl::parseCollectionLiteral()
    {
        const SourceRange OpenSpan = advance().Span;
        if (match(TokenKind::RBracket))
        {
            return Ast.make<ast::ArrayLiteralExpr>(std::span<const ast::ArrayElement>{}, spanFrom(OpenSpan.getBegin()));
        }
        if (match(TokenKind::Colon))
        {
            expectClosing(TokenKind::RBracket, OpenSpan);
            return Ast.make<ast::MapLiteralExpr>(std::span<const ast::MapEntry>{}, spanFrom(OpenSpan.getBegin()));
        }
        std::vector<ast::Expr*> PendingSpreads;
        std::vector<SourceRange> PendingSpreadSpans;
        while (!atEnd())
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation ItemStart = peek().Span.getBegin();
            ast::Expr* ItemExpr = parseExpr();
            if (PendingSpreads.empty() && match(TokenKind::Semicolon))
            {
                ast::Expr* Count = parseExpr();
                expectClosing(TokenKind::RBracket, OpenSpan);
                return Ast.make<ast::ArrayRepeatExpr>(ItemExpr, Count, spanFrom(OpenSpan.getBegin()));
            }
            if (match(TokenKind::Colon))
            {
                std::vector<ast::MapEntry> Entries;
                Entries.reserve(PendingSpreads.size() + 1);
                for (std::size_t Index = 0; Index < PendingSpreads.size(); ++Index)
                {
                    Entries.push_back(ast::MapEntry{true, PendingSpreads[Index], nullptr, PendingSpreadSpans[Index]});
                }
                ast::Expr* FirstVal = parseExpr();
                Entries.push_back(ast::MapEntry{false, ItemExpr, FirstVal, spanFrom(ItemStart)});
                while (match(TokenKind::Comma))
                {
                    if (check(TokenKind::RBracket))
                    {
                        break;
                    }
                    const std::size_t EntryBefore = Cursor.progressStamp();
                    const SourceLocation EntryStart = peek().Span.getBegin();
                    ast::Expr* KeyOrSpread = parseExpr();
                    if (match(TokenKind::Colon))
                    {
                        ast::Expr* Val = parseExpr();
                        Entries.push_back(ast::MapEntry{false, KeyOrSpread, Val, spanFrom(EntryStart)});
                    }
                    else if (match(TokenKind::Ellipsis))
                    {
                        Entries.push_back(ast::MapEntry{true, KeyOrSpread, nullptr, spanFrom(EntryStart)});
                    }
                    else
                    {
                        reportExpected("':' or '...' in map literal");
                        Entries.push_back(ast::MapEntry{false, KeyOrSpread, Ast.make<ast::ErrorExpr>(currentSpan()), spanFrom(EntryStart)});
                        break;
                    }
                    if (Cursor.progressStamp() == EntryBefore)
                    {
                        advance();
                    }
                }
                expectClosing(TokenKind::RBracket, OpenSpan);
                return Ast.make<ast::MapLiteralExpr>(Ast.copySpan(Entries), spanFrom(OpenSpan.getBegin()));
            }
            if (match(TokenKind::Ellipsis))
            {
                PendingSpreads.push_back(ItemExpr);
                PendingSpreadSpans.push_back(spanFrom(ItemStart));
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
                continue;
            }
            // Non-spread, non-map element commits to an ArrayLiteralExpr.
            std::vector<ast::ArrayElement> Elements;
            Elements.reserve(PendingSpreads.size() + 1);
            for (std::size_t Index = 0; Index < PendingSpreads.size(); ++Index)
            {
                Elements.push_back(ast::ArrayElement{PendingSpreads[Index], true, PendingSpreadSpans[Index]});
            }
            Elements.push_back(ast::ArrayElement{ItemExpr, false, spanFrom(ItemStart)});
            while (match(TokenKind::Comma))
            {
                if (check(TokenKind::RBracket))
                {
                    break;
                }
                const std::size_t ElemBefore = Cursor.progressStamp();
                const SourceLocation ElemStart = peek().Span.getBegin();
                ast::Expr* Elem = parseExpr();
                const bool IsPack = match(TokenKind::Ellipsis);
                Elements.push_back(ast::ArrayElement{Elem, IsPack, spanFrom(ElemStart)});
                if (Cursor.progressStamp() == ElemBefore)
                {
                    advance();
                }
            }
            expectClosing(TokenKind::RBracket, OpenSpan);
            return Ast.make<ast::ArrayLiteralExpr>(Ast.copySpan(Elements), spanFrom(OpenSpan.getBegin()));
        }
        expectClosing(TokenKind::RBracket, OpenSpan);
        return Ast.make<ast::UnresolvedSpreadCollectionExpr>(Ast.copySpan(PendingSpreads), spanFrom(OpenSpan.getBegin()));
    }
} // namespace ink::frontend::parser::detail
