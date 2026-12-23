#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    namespace
    {
        bool binaryOpForToken(TokenKind Kind, ast::BinaryOpKind& OutOp, Precedence& OutPrec) noexcept
        {
            switch (Kind)
            {
            case TokenKind::Pipe:
                OutOp = ast::BinaryOpKind::BitOr;
                OutPrec = Precedence::BitOr;
                return true;
            case TokenKind::Caret:
                OutOp = ast::BinaryOpKind::BitXor;
                OutPrec = Precedence::BitXor;
                return true;
            case TokenKind::Amp:
                OutOp = ast::BinaryOpKind::BitAnd;
                OutPrec = Precedence::BitAnd;
                return true;
            case TokenKind::ShiftLeft:
                OutOp = ast::BinaryOpKind::ShiftLeft;
                OutPrec = Precedence::Shift;
                return true;
            case TokenKind::ShiftRight:
                OutOp = ast::BinaryOpKind::ShiftRight;
                OutPrec = Precedence::Shift;
                return true;
            case TokenKind::Plus:
                OutOp = ast::BinaryOpKind::Add;
                OutPrec = Precedence::Additive;
                return true;
            case TokenKind::Minus:
                OutOp = ast::BinaryOpKind::Sub;
                OutPrec = Precedence::Additive;
                return true;
            case TokenKind::Star:
                OutOp = ast::BinaryOpKind::Mul;
                OutPrec = Precedence::Multiplicative;
                return true;
            case TokenKind::Slash:
                OutOp = ast::BinaryOpKind::Div;
                OutPrec = Precedence::Multiplicative;
                return true;
            case TokenKind::Percent:
                OutOp = ast::BinaryOpKind::Mod;
                OutPrec = Precedence::Multiplicative;
                return true;
            default:
                return false;
            }
        }

        bool comparisonOpForToken(TokenKind Kind, ast::BinaryOpKind& OutOp) noexcept
        {
            switch (Kind)
            {
            case TokenKind::EqualEqual:
                OutOp = ast::BinaryOpKind::Equal;
                return true;
            case TokenKind::BangEqual:
                OutOp = ast::BinaryOpKind::NotEqual;
                return true;
            case TokenKind::Less:
                OutOp = ast::BinaryOpKind::Less;
                return true;
            case TokenKind::LessEqual:
                OutOp = ast::BinaryOpKind::LessEqual;
                return true;
            case TokenKind::Greater:
                OutOp = ast::BinaryOpKind::Greater;
                return true;
            case TokenKind::GreaterEqual:
                OutOp = ast::BinaryOpKind::GreaterEqual;
                return true;
            case TokenKind::KwIn:
                OutOp = ast::BinaryOpKind::In;
                return true;
            case TokenKind::BangIn:
                OutOp = ast::BinaryOpKind::NotIn;
                return true;
            default:
                return false;
            }
        }
    } // namespace

    ast::SpliceExpr* ParserImpl::parseSpliceExpr(TokenIntroducer* OutIntroducer)
    {
        RecursionScope Guard(*this, "splice expression");
        if (!Guard)
        {
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = TokenIntroducer{Source, currentSpan(), Token::InvalidPrePruneOrdinal};
            }
            return Ast.make<ast::SpliceExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), currentSpan());
        }
        if (Cursor.isPreparsedPlaceholder(0))
        {
            const PreparsedPlaceholderInfo Info = Cursor.consumePreparsedPlaceholder();
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = TokenIntroducer{Source, Info.DollarSpan, Info.PrePruneOrdinal};
            }
            if (Info.Kind == PreparsedPlaceholderKind::SpliceExpr)
            {
                return makePreparsedSpliceExpr(Info);
            }
            reportExpected("splice expression '$(expr)'");
            return Ast.make<ast::SpliceExpr>(Ast.make<ast::ErrorExpr>(Info.Span), Info.Span, Info.PrePruneOrdinal);
        }
        const Token DollarToken = advance();
        if (OutIntroducer != nullptr)
        {
            *OutIntroducer = introducerFromToken(DollarToken);
        }
        if (!check(TokenKind::LParen))
        {
            reportExpected(describeTokenKind(TokenKind::LParen));
            return Ast.make<ast::SpliceExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
        }
        if (!TokenCursor::areAdjacent(DollarToken, peek()))
        {
            reportAdjacency(SourceRange(DollarToken.Span.getBegin(), peek().Span.getEnd()), "'$' and '(' must be adjacent in splice expression");
        }
        const SourceRange ParenOpen = advance().Span;
        ast::Expr* Inner = parseExpr();
        expectClosing(TokenKind::RParen, ParenOpen);
        return Ast.make<ast::SpliceExpr>(Inner, spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
    }

    ast::DynamicIdentExpr* ParserImpl::parseDynamicIdentExpr(TokenIntroducer* OutIntroducer)
    {
        RecursionScope Guard(*this, "dynamic identifier");
        if (!Guard)
        {
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = TokenIntroducer{Source, currentSpan(), Token::InvalidPrePruneOrdinal};
            }
            return Ast.make<ast::DynamicIdentExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), currentSpan());
        }
        if (Cursor.isPreparsedPlaceholder(0))
        {
            const PreparsedPlaceholderInfo Info = Cursor.consumePreparsedPlaceholder();
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = TokenIntroducer{Source, Info.DollarSpan, Info.PrePruneOrdinal};
            }
            if (Info.Kind == PreparsedPlaceholderKind::DynamicIdent)
            {
                return makePreparsedDynamicIdentExpr(Info);
            }
            reportExpected("dynamic identifier '$#(expr)'");
            return Ast.make<ast::DynamicIdentExpr>(Ast.make<ast::ErrorExpr>(Info.Span), Info.Span, Info.PrePruneOrdinal);
        }
        const Token DollarToken = advance();
        if (OutIntroducer != nullptr)
        {
            *OutIntroducer = introducerFromToken(DollarToken);
        }
        if (!check(TokenKind::Hash))
        {
            reportExpected(describeTokenKind(TokenKind::Hash));
            return Ast.make<ast::DynamicIdentExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
        }
        if (!TokenCursor::areAdjacent(DollarToken, peek()))
        {
            reportAdjacency(SourceRange(DollarToken.Span.getBegin(), peek().Span.getEnd()), "'$' and '#' must be adjacent in dynamic identifier");
        }
        const Token HashToken = advance();
        if (!check(TokenKind::LParen))
        {
            reportExpected(describeTokenKind(TokenKind::LParen));
            return Ast.make<ast::DynamicIdentExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
        }
        if (!TokenCursor::areAdjacent(HashToken, peek()))
        {
            reportAdjacency(SourceRange(HashToken.Span.getBegin(), peek().Span.getEnd()), "'#' and '(' must be adjacent in dynamic identifier");
        }
        const SourceRange ParenOpen = advance().Span;
        ast::Expr* NameExpr = parseExpr();
        expectClosing(TokenKind::RParen, ParenOpen);
        return Ast.make<ast::DynamicIdentExpr>(NameExpr, spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
    }

    ast::Expr* ParserImpl::parseExpr()
    {
        RecursionScope Guard(*this, "expression");
        if (!Guard)
        {
            return Ast.make<ast::ErrorExpr>(currentSpan());
        }
        auto parseLambdaWithModifiers = [this](std::span<const ast::Attribute> Attrs, SourceLocation StartLoc) -> ast::Expr*
        {
            bool IsComptime = false;
            bool IsAsync = false;
            SourceRange AsyncSpan;
            while (check(TokenKind::KwComptime) || check(TokenKind::KwAsync) || check(TokenKind::KwGenerator))
            {
                const Token Mod = advance();
                if (Mod.is(TokenKind::KwComptime))
                {
                    if (IsComptime)
                    {
                        reportInvalidModifier(Mod.Span, "lambda expression", "duplicate 'comptime' modifier");
                    }
                    IsComptime = true;
                }
                else if (Mod.is(TokenKind::KwAsync))
                {
                    if (IsAsync)
                    {
                        reportInvalidModifier(Mod.Span, "lambda expression", "duplicate 'async' modifier");
                    }
                    IsAsync = true;
                    AsyncSpan = Mod.Span;
                }
                else
                {
                    reportInvalidModifier(Mod.Span, "lambda expression", "'generator' modifier is not allowed on lambda expressions");
                }
            }
            return parseLambdaExpr(Attrs, IsComptime, IsAsync, AsyncSpan, StartLoc);
        };
        if (check(TokenKind::Hash))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            if (check(TokenKind::KwLambda) || isAtLambdaModifierSequence(0) || isAtInvalidGeneratorLambdaSequence(0))
            {
                return parseLambdaWithModifiers(Attrs, StartLoc);
            }
            if (isFuncTypeKeyword(0))
            {
                return parseOrElseExprWithLeadingAttrs(Attrs, StartLoc);
            }
            reportInvalidSyntax(spanFrom(StartLoc), "expression", "attributes in expression position must precede a lambda or function type");
            return parseOrElseExpr();
        }
        if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwIf))
        {
            const SourceLocation StartLoc = advance().Span.getBegin();
            return parseIfExpr(true, StartLoc);
        }
        if (check(TokenKind::KwIf))
        {
            return parseIfExpr(false, peek().Span.getBegin());
        }
        if (check(TokenKind::KwLambda) || isAtLambdaModifierSequence(0) || isAtInvalidGeneratorLambdaSequence(0))
        {
            return parseLambdaWithModifiers({}, peek().Span.getBegin());
        }
        return parseOrElseExpr();
    }

    ast::Expr* ParserImpl::parseIfExpr(bool IsComptime, SourceLocation StartLoc)
    {
        expect(TokenKind::KwIf);
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        ast::Expr* ThenExpr = parseExpr();
        std::vector<ast::IfExprElifBranch> ElifBranches;
        while (check(TokenKind::KwElif))
        {
            const SourceLocation ElifStart = advance().Span.getBegin();
            const SourceRange ElifOpen = peek().Span;
            expect(TokenKind::LParen);
            ast::Expr* ElifCond = parseExpr();
            expectClosing(TokenKind::RParen, ElifOpen);
            ast::Expr* ElifThen = parseExpr();
            ElifBranches.push_back(ast::IfExprElifBranch{ElifCond, ElifThen, spanFrom(ElifStart)});
        }
        ast::Expr* ElseExpr = nullptr;
        if (expect(TokenKind::KwElse))
        {
            ElseExpr = parseExpr();
        }
        else
        {
            ElseExpr = Ast.make<ast::ErrorExpr>(currentSpan());
        }
        return Ast.make<ast::IfExpr>(IsComptime, Condition, ThenExpr, Ast.copySpan(ElifBranches), ElseExpr, spanFrom(StartLoc));
    }

    ast::Expr* ParserImpl::parseLambdaExpr(std::span<const ast::Attribute> LeadingAttributes, bool IsComptime, bool IsAsync, SourceRange AsyncSpan, SourceLocation StartLoc)
    {
        const Token LambdaToken = advance();
        const TokenIntroducer Intro = introducerFromToken(LambdaToken);
        bool HasCaptures = false;
        std::vector<ast::CaptureItem> Captures;
        if (check(TokenKind::LBracket))
        {
            HasCaptures = true;
            const SourceRange OpenSpan = advance().Span;
            while (!atEnd() && !check(TokenKind::RBracket))
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation CapStart = peek().Span.getBegin();
                const ast::RefModifierKind Modifier = parseOptionalRefModifier();
                bool IsSelf = false;
                ast::DeclName Name;
                ast::Expr* Init = nullptr;
                bool IsPack = false;
                TokenIntroducer CapIntro{Source, currentSpan(), Token::InvalidPrePruneOrdinal};
                std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
                if (check(TokenKind::KwSelf))
                {
                    const Token SelfTok = advance();
                    IsSelf = true;
                    CapIntro = introducerFromToken(SelfTok);
                }
                else
                {
                    Name = parseDeclName(&CapIntro);
                    if (match(TokenKind::Assign))
                    {
                        Init = parseExpr();
                    }
                    if (check(TokenKind::Ellipsis))
                    {
                        const Token EllipsisTok = advance();
                        IsPack = true;
                        PackOrdinal = EllipsisTok.PrePruneOrdinal;
                    }
                }
                Captures.push_back(ast::CaptureItem{Modifier, IsSelf, Name, Init, IsPack, CapIntro.Source, CapIntro.Span, CapIntro.Ordinal, PackOrdinal, spanFrom(CapStart)});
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
        }

        std::vector<ast::LambdaParam> Params;
        const SourceRange ParenOpen = peek().Span;
        if (expect(TokenKind::LParen))
        {
            while (!atEnd() && !check(TokenKind::RParen))
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ParamStart = peek().Span.getBegin();
                ast::LambdaParam Entry;
                if (isAtSpliceExpr(0) || (check(TokenKind::Dollar) && checkAt(1, TokenKind::LParen)))
                {
                    TokenIntroducer SpliceIntro;
                    ast::SpliceExpr* Splice = parseSpliceExpr(&SpliceIntro);
                    Entry.IsSplice = true;
                    Entry.Splice = Splice;
                    Entry.IntroducerSource = SpliceIntro.Source;
                    Entry.IntroducerSpan = SpliceIntro.Span;
                    Entry.DeclarationTokenOrdinal = SpliceIntro.Ordinal;
                    if (check(TokenKind::Ellipsis))
                    {
                        const Token EllipsisTok = advance();
                        Entry.IsSplicePackExpansion = true;
                        Entry.KeywordTokenOrdinal = EllipsisTok.PrePruneOrdinal;
                    }
                }
                else
                {
                    Entry.Modifier = parseOptionalRefModifier();
                    TokenIntroducer ParamIntro;
                    Entry.Name = parseBindingName(&ParamIntro);
                    Entry.IntroducerSource = ParamIntro.Source;
                    Entry.IntroducerSpan = ParamIntro.Span;
                    Entry.DeclarationTokenOrdinal = ParamIntro.Ordinal;
                    if (Entry.Modifier != ast::RefModifierKind::None)
                    {
                        if (match(TokenKind::Colon))
                        {
                            reportInvalidSyntax(previous().Span, "lambda parameter", "reference-modified lambda parameter cannot specify an explicit type annotation; use '&T' in the type annotation instead");
                            Entry.Type = parseType();
                        }
                        if (match(TokenKind::Assign))
                        {
                            Entry.DefaultValue = parseExpr();
                        }
                    }
                    else if (match(TokenKind::Colon))
                    {
                        Entry.Type = parseType();
                        if (check(TokenKind::Ellipsis))
                        {
                            const Token EllipsisTok = advance();
                            Entry.IsPack = true;
                            Entry.KeywordTokenOrdinal = EllipsisTok.PrePruneOrdinal;
                            if (match(TokenKind::Assign))
                            {
                                reportInvalidSyntax(previous().Span, "lambda parameter", "parameter pack cannot have a default value");
                                Entry.DefaultValue = parseExpr();
                            }
                        }
                        else if (match(TokenKind::Assign))
                        {
                            Entry.DefaultValue = parseExpr();
                        }
                    }
                    else if (match(TokenKind::Assign))
                    {
                        Entry.DefaultValue = parseExpr();
                    }
                }
                Entry.Span = spanFrom(ParamStart);
                Params.push_back(Entry);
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

        ast::TypeNode* ReturnType = nullptr;
        if (match(TokenKind::Arrow))
        {
            ReturnType = parseType();
        }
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
            reportExpected("'{' or '=>' for lambda body");
            ExprBody = Ast.make<ast::ErrorExpr>(currentSpan());
        }
        return Ast.make<ast::LambdaExpr>(LeadingAttributes, IsComptime, IsAsync, AsyncSpan, HasCaptures, Ast.copySpan(Captures), Ast.copySpan(Params), ReturnType, BlockBody, ExprBody, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(StartLoc));
    }

    ast::Expr* ParserImpl::parseOrElseExpr()
    {
        return parseOrElseExprImpl(nullptr);
    }

    ast::Expr* ParserImpl::parseOrElseExprWithLeadingAttrs(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc)
    {
        ast::FuncType* FuncTypeNode = parseFuncType(LeadingAttributes, StartLoc);
        ast::Expr* Primary = Ast.make<ast::FuncTypeExpr>(FuncTypeNode, FuncTypeNode->getSourceRange());
        return parseOrElseExprImpl(Primary);
    }

    ast::Expr* ParserImpl::parseExprFromPrimary(ast::Expr* Primary)
    {
        return parseOrElseExprImpl(Primary);
    }

    ast::Expr* ParserImpl::parseOrElseExprImpl(ast::Expr* Seed)
    {
        ast::Expr* First = parseLogicalOrExpr(Seed);
        return parseOrElseTail(First);
    }

    ast::Expr* ParserImpl::parseOrElseTail(ast::Expr* First)
    {
        if (check(TokenKind::KwOrelse))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Right = parseOrElseExpr();
            const SourceRange Span(First->getSourceRange().getBegin(), Right->getSourceRange().getEnd());
            return Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::OrElse, OpSpan, First, Right, Span);
        }
        return First;
    }

    ast::Expr* ParserImpl::parseLogicalOrExpr(ast::Expr* Seed)
    {
        ast::Expr* Left = parseLogicalAndExpr(Seed);
        while (check(TokenKind::PipePipe))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Right = parseLogicalAndExpr(nullptr);
            const SourceRange Span(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd());
            Left = Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::LogicalOr, OpSpan, Left, Right, Span);
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseLogicalAndExpr(ast::Expr* Seed)
    {
        ast::Expr* Left = parseComparisonTail(parseRangeExpr(Seed));
        while (check(TokenKind::AmpAmp))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Right = parseComparisonTail(parseRangeExpr(nullptr));
            const SourceRange Span(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd());
            Left = Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::LogicalAnd, OpSpan, Left, Right, Span);
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseComparisonTail(ast::Expr* Left)
    {
        if (check(TokenKind::KwIs))
        {
            const SourceRange OpSpan = advance().Span;
            ast::TypeNode* TargetType = parseType();
            const SourceRange Span(Left->getSourceRange().getBegin(), TargetType->getSourceRange().getEnd());
            return Ast.make<ast::TypeTestExpr>(Left, TargetType, false, OpSpan, Span);
        }
        if (check(TokenKind::BangIs))
        {
            const SourceRange OpSpan = advance().Span;
            ast::TypeNode* TargetType = parseType();
            const SourceRange Span(Left->getSourceRange().getBegin(), TargetType->getSourceRange().getEnd());
            return Ast.make<ast::TypeTestExpr>(Left, TargetType, true, OpSpan, Span);
        }
        ast::BinaryOpKind Op = ast::BinaryOpKind::Equal;
        if (peekItem(0).isToken() && comparisonOpForToken(peek().Kind, Op))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Right = parseRangeExpr(nullptr);
            const SourceRange Span(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd());
            return Ast.make<ast::BinaryExpr>(Op, OpSpan, Left, Right, Span);
        }
        return Left;
    }

    bool ParserImpl::canStartBitOrExpr() const noexcept
    {
        const CursorItem Item = peekItem(0);
        if (Item.isSpliceExpr() || Item.isDynamicIdent())
        {
            return true;
        }
        switch (Item.TokenKindValue)
        {
        case TokenKind::Plus:
        case TokenKind::Minus:
        case TokenKind::Bang:
        case TokenKind::Tilde:
        case TokenKind::KwDelete:
        case TokenKind::KwAwait:
        case TokenKind::Star:
        case TokenKind::Amp:
        case TokenKind::IntegerLiteral:
        case TokenKind::FloatLiteral:
        case TokenKind::CharLiteral:
        case TokenKind::StringLiteral:
        case TokenKind::KwTrue:
        case TokenKind::KwFalse:
        case TokenKind::KwNullptr:
        case TokenKind::Identifier:
        case TokenKind::Underscore:
        case TokenKind::KwSelf:
        case TokenKind::KwSuper:
        case TokenKind::KwNew:
        case TokenKind::LParen:
        case TokenKind::LBracket:
        case TokenKind::KwQuote:
        case TokenKind::KwForward:
        case TokenKind::KwFunc:
        case TokenKind::KwFuncPtr:
        case TokenKind::Hash:
            return true;
        case TokenKind::KwComptime:
            return checkAt(1, TokenKind::LParen);
        case TokenKind::Dollar:
            return checkAt(1, TokenKind::LParen) || checkAt(1, TokenKind::Hash);
        default:
            return false;
        }
    }

    ast::Expr* ParserImpl::parseRangeExpr(ast::Expr* Seed)
    {
        if (Seed == nullptr && (check(TokenKind::DotDot) || check(TokenKind::DotDotEqual)))
        {
            const Token OpToken = advance();
            const bool Inclusive = OpToken.is(TokenKind::DotDotEqual);
            ast::Expr* EndExpr = nullptr;
            if (Inclusive)
            {
                EndExpr = parseBitOrExprPrecedence(Precedence::BitOr, nullptr);
            }
            else if (canStartBitOrExpr())
            {
                EndExpr = parseBitOrExprPrecedence(Precedence::BitOr, nullptr);
            }
            return Ast.make<ast::RangeExpr>(nullptr, EndExpr, Inclusive, OpToken.Span, spanFrom(OpToken.Span.getBegin()));
        }
        ast::Expr* Left = parseBitOrExprPrecedence(Precedence::BitOr, Seed);
        return parseRangeTail(Left);
    }

    ast::Expr* ParserImpl::parseRangeTail(ast::Expr* Left)
    {
        if (check(TokenKind::DotDot) || check(TokenKind::DotDotEqual))
        {
            const Token OpToken = advance();
            const bool Inclusive = OpToken.is(TokenKind::DotDotEqual);
            ast::Expr* EndExpr = nullptr;
            if (Inclusive)
            {
                EndExpr = parseBitOrExprPrecedence(Precedence::BitOr, nullptr);
            }
            else if (canStartBitOrExpr())
            {
                EndExpr = parseBitOrExprPrecedence(Precedence::BitOr, nullptr);
            }
            const SourceRange Span(Left->getSourceRange().getBegin(), EndExpr != nullptr ? EndExpr->getSourceRange().getEnd() : OpToken.Span.getEnd());
            return Ast.make<ast::RangeExpr>(Left, EndExpr, Inclusive, OpToken.Span, Span);
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseBitOrExprPrecedence(Precedence MinPrecedence, ast::Expr* Seed)
    {
        ast::Expr* Left = parseUnaryExpr(Seed);
        while (true)
        {
            ast::BinaryOpKind Op = ast::BinaryOpKind::Add;
            Precedence OpPrec = Precedence::BitOr;
            if (!peekItem(0).isToken() || !binaryOpForToken(peek().Kind, Op, OpPrec))
            {
                break;
            }
            if (static_cast<std::uint8_t>(OpPrec) < static_cast<std::uint8_t>(MinPrecedence))
            {
                break;
            }
            const SourceRange OpSpan = advance().Span;
            const auto NextMin = static_cast<Precedence>(static_cast<std::uint8_t>(OpPrec) + 1);
            ast::Expr* Right = parseBitOrExprPrecedence(NextMin, nullptr);
            const SourceRange Span(Left->getSourceRange().getBegin(), Right->getSourceRange().getEnd());
            Left = Ast.make<ast::BinaryExpr>(Op, OpSpan, Left, Right, Span);
        }
        return Left;
    }

    ast::Expr* ParserImpl::parseUnaryExpr(ast::Expr* Seed)
    {
        if (Seed != nullptr)
        {
            // FuncType absorbs trailing type syntax and cannot take postfix expression suffixes unless parenthesized.
            if (ast::isa<ast::FuncTypeExpr>(Seed))
            {
                return Seed;
            }
            return parsePostfixTail(Seed);
        }
        RecursionScope Guard(*this, "unary expression");
        if (!Guard)
        {
            return Ast.make<ast::ErrorExpr>(currentSpan());
        }
        if (check(TokenKind::KwAwait))
        {
            const Token AwaitToken = advance();
            ast::Expr* Operand = parseUnaryExpr(nullptr);
            return Ast.make<ast::AwaitExpr>(Operand, AwaitToken.Span, AwaitToken.PrePruneOrdinal, spanFrom(AwaitToken.Span.getBegin()));
        }
        if (check(TokenKind::Plus) || check(TokenKind::Minus) || check(TokenKind::Bang) || check(TokenKind::Tilde) || check(TokenKind::KwDelete))
        {
            const Token OpToken = advance();
            ast::UnaryOpKind Op = ast::UnaryOpKind::Plus;
            switch (OpToken.Kind)
            {
            case TokenKind::Plus:
                Op = ast::UnaryOpKind::Plus;
                break;
            case TokenKind::Minus:
                Op = ast::UnaryOpKind::Minus;
                break;
            case TokenKind::Bang:
                Op = ast::UnaryOpKind::LogicalNot;
                break;
            case TokenKind::Tilde:
                Op = ast::UnaryOpKind::BitNot;
                break;
            case TokenKind::KwDelete:
                Op = ast::UnaryOpKind::Delete;
                break;
            default:
                break;
            }
            ast::Expr* Operand = parseUnaryExpr(nullptr);
            return Ast.make<ast::UnaryExpr>(Op, OpToken.Span, Operand, spanFrom(OpToken.Span.getBegin()));
        }
        if (check(TokenKind::Star) || check(TokenKind::Amp))
        {
            const Token OpToken = advance();
            const bool IsConst = match(TokenKind::KwConst);
            const SourceRange OpSpan = spanFrom(OpToken.Span.getBegin());
            ast::UnaryOpKind Op = ast::UnaryOpKind::Deref;
            if (OpToken.is(TokenKind::Star))
            {
                Op = IsConst ? ast::UnaryOpKind::ConstPointer : ast::UnaryOpKind::Deref;
            }
            else
            {
                Op = IsConst ? ast::UnaryOpKind::ConstReference : ast::UnaryOpKind::AddressOf;
            }
            ast::Expr* Operand = parseUnaryExpr(nullptr);
            return Ast.make<ast::UnaryExpr>(Op, OpSpan, Operand, spanFrom(OpToken.Span.getBegin()));
        }
        if (isFuncTypeKeyword(0))
        {
            ast::FuncType* FuncTypeNode = parseFuncType({}, peek().Span.getBegin());
            return Ast.make<ast::FuncTypeExpr>(FuncTypeNode, FuncTypeNode->getSourceRange());
        }
        if (check(TokenKind::Hash))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            if (isFuncTypeKeyword(0))
            {
                ast::FuncType* FuncTypeNode = parseFuncType(Attrs, StartLoc);
                return Ast.make<ast::FuncTypeExpr>(FuncTypeNode, FuncTypeNode->getSourceRange());
            }
            reportExpected("'func' or 'func_ptr' after attributes in unary expression");
            return Ast.make<ast::ErrorExpr>(spanFrom(StartLoc));
        }
        return parsePostfixTail(parsePrimaryExpr());
    }

    ast::Expr* ParserImpl::parsePostfixTail(ast::Expr* Result)
    {
        while (!atEnd())
        {
            if (check(TokenKind::LParen))
            {
                const std::span<const ast::Argument> Args = parseArgumentList();
                Result = Ast.make<ast::CallExpr>(Result, Args, false, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                continue;
            }
            if (check(TokenKind::LBracket))
            {
                const std::span<const ast::GenericArg> Args = parseGenericArgs();
                Result = Ast.make<ast::SubscriptOrGenericExpr>(Result, Args, false, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                continue;
            }
            if (check(TokenKind::Ellipsis) && checkAt(1, TokenKind::LBracket))
            {
                advance();
                const SourceRange BracketOpen = advance().Span;
                ast::Expr* Index = parseExpr();
                expectClosing(TokenKind::RBracket, BracketOpen);
                Result = Ast.make<ast::PackIndexExpr>(Result, Index, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                continue;
            }
            if (check(TokenKind::Dot) || check(TokenKind::Arrow) || check(TokenKind::QuestionDot))
            {
                const Token OpToken = advance();
                if (OpToken.is(TokenKind::QuestionDot))
                {
                    if (check(TokenKind::LBracket))
                    {
                        const std::span<const ast::GenericArg> Args = parseGenericArgs();
                        Result = Ast.make<ast::SubscriptOrGenericExpr>(Result, Args, true, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                        continue;
                    }
                    if (check(TokenKind::LParen))
                    {
                        const std::span<const ast::Argument> Args = parseArgumentList();
                        Result = Ast.make<ast::CallExpr>(Result, Args, true, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                        continue;
                    }
                }
                const ast::MemberAccessKind AccessKind = OpToken.is(TokenKind::Arrow) ? ast::MemberAccessKind::Arrow : (OpToken.is(TokenKind::QuestionDot) ? ast::MemberAccessKind::QuestionDot : ast::MemberAccessKind::Dot);
                const ast::DeclName Member = parseDeclName();
                Result = Ast.make<ast::MemberAccessExpr>(Result, Member, AccessKind, OpToken.Span, SourceRange(Result->getSourceRange().getBegin(), Member.Span.getEnd()));
                continue;
            }
            break;
        }
        return Result;
    }

    ast::Expr* ParserImpl::parsePrimaryExpr()
    {
        const CursorItem Item = peekItem(0);
        if (Item.isSpliceExpr())
        {
            return parseSpliceExpr();
        }
        if (Item.isDynamicIdent())
        {
            return parseDynamicIdentExpr();
        }
        if (check(TokenKind::Dollar))
        {
            if (checkAt(1, TokenKind::Hash))
            {
                return parseDynamicIdentExpr();
            }
            return parseSpliceExpr();
        }
        const Token& Current = peek();
        switch (Current.Kind)
        {
        case TokenKind::IntegerLiteral:
            {
                const Token Tok = advance();
                core::NumericBase Base = core::NumericBase::Decimal;
                if (std::holds_alternative<tokenizer::NumericInfo>(Tok.Payload))
                {
                    Base = std::get<tokenizer::NumericInfo>(Tok.Payload).Base;
                }
                return Ast.make<ast::IntegerLiteralExpr>(Ast.copyString(tokenRaw(Tok)), Base, Tok.Span);
            }
        case TokenKind::FloatLiteral:
            {
                const Token Tok = advance();
                return Ast.make<ast::FloatLiteralExpr>(Ast.copyString(tokenRaw(Tok)), Tok.Span);
            }
        case TokenKind::CharLiteral:
            {
                const Token Tok = advance();
                const auto& Info = std::get<tokenizer::CharInfo>(Tok.Payload);
                return Ast.make<ast::CharLiteralExpr>(Info.Value, Info.Raw, Tok.Span);
            }
        case TokenKind::StringLiteral:
            {
                const Token Tok = advance();
                const auto& Info = std::get<tokenizer::StringInfo>(Tok.Payload);
                return Ast.make<ast::StringLiteralExpr>(Ast.copyString(Info.Decoded), Info.Mode, Tok.Span);
            }
        case TokenKind::KwTrue:
            return Ast.make<ast::BoolLiteralExpr>(true, advance().Span);
        case TokenKind::KwFalse:
            return Ast.make<ast::BoolLiteralExpr>(false, advance().Span);
        case TokenKind::KwNullptr:
            return Ast.make<ast::NullptrLiteralExpr>(advance().Span);
        case TokenKind::Identifier:
            {
                const Token Tok = advance();
                return Ast.make<ast::IdentifierExpr>(internToken(Tok), Tok.Span);
            }
        case TokenKind::Underscore:
            return Ast.make<ast::DiscardExpr>(advance().Span);
        case TokenKind::KwSelf:
            return Ast.make<ast::SelfExpr>(advance().Span);
        case TokenKind::KwSuper:
            return parseSuperExpr();
        case TokenKind::KwNew:
            return parseNewExpr();
        case TokenKind::LParen:
            return parseParenOrTupleExpr();
        case TokenKind::LBracket:
            return parseCollectionLiteral();
        case TokenKind::KwQuote:
            return parseQuoteExpr();
        case TokenKind::KwComptime:
            return parseKeywordExpr<ast::ComptimeExpr>();
        case TokenKind::KwForward:
            return parseKeywordExpr<ast::ForwardExpr>();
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
            const std::span<const ast::Argument> Args = parseArgumentList();
            return Ast.make<ast::SuperCallExpr>(Args, spanFrom(StartLoc));
        }
        reportExpected("'.' or '(' after 'super'");
        return Ast.make<ast::ErrorExpr>(spanFrom(StartLoc));
    }

    ast::Expr* ParserImpl::parseNewExpr()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Expr* Placement = nullptr;
        if (check(TokenKind::LBracket))
        {
            const SourceRange OpenSpan = advance().Span;
            Placement = parseExpr();
            expectClosing(TokenKind::RBracket, OpenSpan);
        }
        ast::TypeNode* TargetType = parseType();
        const std::span<const ast::Argument> Args = parseArgumentList();
        return Ast.make<ast::NewExpr>(Placement, TargetType, Args, spanFrom(StartLoc));
    }

    template <typename ExprT>
    ast::Expr* ParserImpl::parseKeywordExpr()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Inner = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ExprT>(Inner, spanFrom(StartLoc));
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
        if (check(TokenKind::Ellipsis))
        {
            const Token EllipsisTok = advance();
            Elements.push_back(ast::TupleElement{FirstExpr, true, EllipsisTok.PrePruneOrdinal, spanFrom(FirstStart)});
            while (match(TokenKind::Comma))
            {
                if (check(TokenKind::RParen))
                {
                    break;
                }
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ElemStart = peek().Span.getBegin();
                ast::Expr* ElemExpr = parseExpr();
                bool IsPack = false;
                std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
                if (check(TokenKind::Ellipsis))
                {
                    const Token ElemEllipsis = advance();
                    IsPack = true;
                    PackOrdinal = ElemEllipsis.PrePruneOrdinal;
                }
                Elements.push_back(ast::TupleElement{ElemExpr, IsPack, PackOrdinal, spanFrom(ElemStart)});
                if (Cursor.progressStamp() == Before)
                {
                    advance();
                }
            }
        }
        else
        {
            advance();
            Elements.push_back(ast::TupleElement{FirstExpr, false, Token::InvalidPrePruneOrdinal, FirstExpr->getSourceRange()});
            if (!check(TokenKind::RParen))
            {
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    const SourceLocation ElemStart = peek().Span.getBegin();
                    ast::Expr* ElemExpr = parseExpr();
                    bool IsPack = false;
                    std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
                    if (check(TokenKind::Ellipsis))
                    {
                        const Token ElemEllipsis = advance();
                        IsPack = true;
                        PackOrdinal = ElemEllipsis.PrePruneOrdinal;
                    }
                    Elements.push_back(ast::TupleElement{ElemExpr, IsPack, PackOrdinal, spanFrom(ElemStart)});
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
        std::vector<ast::SpreadItem> PendingSpreads;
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
                for (const ast::SpreadItem& Spread : PendingSpreads)
                {
                    Entries.push_back(ast::MapEntry{true, Spread.Value, nullptr, Spread.KeywordTokenOrdinal, Spread.Span});
                }
                ast::Expr* FirstVal = parseExpr();
                Entries.push_back(ast::MapEntry{false, ItemExpr, FirstVal, Token::InvalidPrePruneOrdinal, spanFrom(ItemStart)});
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
                        Entries.push_back(ast::MapEntry{false, KeyOrSpread, Val, Token::InvalidPrePruneOrdinal, spanFrom(EntryStart)});
                    }
                    else if (check(TokenKind::Ellipsis))
                    {
                        const Token EllipsisTok = advance();
                        Entries.push_back(ast::MapEntry{true, KeyOrSpread, nullptr, EllipsisTok.PrePruneOrdinal, spanFrom(EntryStart)});
                    }
                    else
                    {
                        reportExpected("':' or '...' in map literal");
                        Entries.push_back(ast::MapEntry{false, KeyOrSpread, Ast.make<ast::ErrorExpr>(currentSpan()), Token::InvalidPrePruneOrdinal, spanFrom(EntryStart)});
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
            if (check(TokenKind::Ellipsis))
            {
                const Token EllipsisTok = advance();
                PendingSpreads.push_back(ast::SpreadItem{ItemExpr, EllipsisTok.PrePruneOrdinal, spanFrom(ItemStart)});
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
            for (const ast::SpreadItem& Spread : PendingSpreads)
            {
                Elements.push_back(ast::ArrayElement{Spread.Value, true, Spread.KeywordTokenOrdinal, Spread.Span});
            }
            Elements.push_back(ast::ArrayElement{ItemExpr, false, Token::InvalidPrePruneOrdinal, spanFrom(ItemStart)});
            while (match(TokenKind::Comma))
            {
                if (check(TokenKind::RBracket))
                {
                    break;
                }
                const std::size_t ElemBefore = Cursor.progressStamp();
                const SourceLocation ElemStart = peek().Span.getBegin();
                ast::Expr* Elem = parseExpr();
                bool IsPack = false;
                std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
                if (check(TokenKind::Ellipsis))
                {
                    const Token ElemEllipsis = advance();
                    IsPack = true;
                    PackOrdinal = ElemEllipsis.PrePruneOrdinal;
                }
                Elements.push_back(ast::ArrayElement{Elem, IsPack, PackOrdinal, spanFrom(ElemStart)});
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
