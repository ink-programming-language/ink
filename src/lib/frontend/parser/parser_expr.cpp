#include "parser_internal.h"

#include <ranges>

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

    ast::SpliceExpr* ParserImpl::parseSpliceExpr(ast::TokenOrigin* OutIntroducer)
    {
        RecursionScope Guard(*this, "splice expression");
        if (!Guard)
        {
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = ast::TokenOrigin{Source, currentSpan(), Token::InvalidPrePruneOrdinal};
            }
            return Ast.make<ast::SpliceExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), currentSpan());
        }
        if (Cursor.isPreparsedPlaceholder(0))
        {
            const PreparsedPlaceholderInfo Info = Cursor.consumePreparsedPlaceholder();
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = ast::TokenOrigin{Source, Info.DollarSpan, Info.PrePruneOrdinal};
            }
            if (Info.Kind == PreparsedPlaceholderKind::SpliceExpr)
            {
                return makePreparsedSpliceExpr(Info);
            }
            reportExpected("splice expression '$(expr)'");
            return Ast.make<ast::SpliceExpr>(Ast.make<ast::ErrorExpr>(Info.Span), Info.Span, Info.PrePruneOrdinal);
        }
        const Token& DollarToken = advance();
        if (OutIntroducer != nullptr)
        {
            *OutIntroducer = introducerFromToken(DollarToken);
        }
        if (!check(TokenKind::LParen))
        {
            reportExpected(tokenizer::describeTokenKind(TokenKind::LParen));
            return Ast.make<ast::SpliceExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
        }
        checkAdjacent(DollarToken, peek(), "'$' and '(' must be adjacent in splice expression");
        const SourceRange ParenOpen = advance().Span;
        ast::Expr* Inner = parseExpr();
        expectClosing(TokenKind::RParen, ParenOpen);
        return Ast.make<ast::SpliceExpr>(Inner, spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
    }

    ast::DynamicIdentExpr* ParserImpl::parseDynamicIdentExpr(ast::TokenOrigin* OutIntroducer)
    {
        RecursionScope Guard(*this, "dynamic identifier");
        if (!Guard)
        {
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = ast::TokenOrigin{Source, currentSpan(), Token::InvalidPrePruneOrdinal};
            }
            return Ast.make<ast::DynamicIdentExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), currentSpan());
        }
        if (Cursor.isPreparsedPlaceholder(0))
        {
            const PreparsedPlaceholderInfo Info = Cursor.consumePreparsedPlaceholder();
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = ast::TokenOrigin{Source, Info.DollarSpan, Info.PrePruneOrdinal};
            }
            if (Info.Kind == PreparsedPlaceholderKind::DynamicIdent)
            {
                return makePreparsedDynamicIdentExpr(Info);
            }
            reportExpected("dynamic identifier '$#(expr)'");
            return Ast.make<ast::DynamicIdentExpr>(Ast.make<ast::ErrorExpr>(Info.Span), Info.Span, Info.PrePruneOrdinal);
        }
        const Token& DollarToken = advance();
        if (OutIntroducer != nullptr)
        {
            *OutIntroducer = introducerFromToken(DollarToken);
        }
        if (!check(TokenKind::Hash))
        {
            reportExpected(tokenizer::describeTokenKind(TokenKind::Hash));
            return Ast.make<ast::DynamicIdentExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
        }
        checkAdjacent(DollarToken, peek(), "'$' and '#' must be adjacent in dynamic identifier");
        const Token& HashToken = advance();
        if (!check(TokenKind::LParen))
        {
            reportExpected(tokenizer::describeTokenKind(TokenKind::LParen));
            return Ast.make<ast::DynamicIdentExpr>(Ast.make<ast::ErrorExpr>(currentSpan()), spanFrom(DollarToken.Span.getBegin()), DollarToken.PrePruneOrdinal);
        }
        checkAdjacent(HashToken, peek(), "'#' and '(' must be adjacent in dynamic identifier");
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
            ast::DeclModifiers Modifiers;
            parseFuncModifiersInto(Modifiers, "lambda expression");
            if (Modifiers.IsGenerator)
            {
                reportInvalidModifier(Modifiers.GeneratorSpan, "lambda expression", "'generator' modifier is not allowed on lambda expressions");
            }
            return parseLambdaExpr(Attrs, Modifiers.IsComptime, Modifiers.IsAsync, Modifiers.AsyncSpan, StartLoc);
        };
        if (check(TokenKind::Hash))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            if (checkAt(functionModifierCount(), TokenKind::KwLambda))
            {
                return parseLambdaWithModifiers(Attrs, StartLoc);
            }
            if (isFuncTypeKeyword())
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
        if (checkAt(functionModifierCount(), TokenKind::KwLambda))
        {
            return parseLambdaWithModifiers({}, peek().Span.getBegin());
        }
        return parseOrElseExpr();
    }

    ast::Expr* ParserImpl::parseIfExpr(bool IsComptime, SourceLocation StartLoc)
    {
        expect(TokenKind::KwIf);
        ast::Expr* Condition = parseParenthesizedExpr();
        ast::Expr* ThenExpr = parseExpr();
        const auto ElifBranches = parseElifBranches<ast::IfExprElifBranch>([this]()
                                                                           {
                                                                               return parseExpr();
                                                                           });
        ast::Expr* ElseExpr = expect(TokenKind::KwElse) ? parseExpr() : Ast.make<ast::ErrorExpr>(currentSpan());
        return Ast.make<ast::IfExpr>(IsComptime, Condition, ThenExpr, ElifBranches, ElseExpr, spanFrom(StartLoc));
    }

    std::span<const ast::CaptureItem> ParserImpl::parseLambdaCaptureList()
    {
        const SourceRange OpenSpan = advance().Span;
        std::vector<ast::CaptureItem> Captures;
        parseCommaSeparated([this]()
                            {
                                return check(TokenKind::RBracket);
                            },
                            true, [&]()
                            {
                                const SourceLocation CapStart = peek().Span.getBegin();
                                const ast::RefModifierKind Modifier = parseOptionalRefModifier();
                                bool IsSelf = false;
                                ast::DeclName Name;
                                ast::Expr* Init = nullptr;
                                bool IsPack = false;
                                ast::TokenOrigin CapIntro{Source, currentSpan(), Token::InvalidPrePruneOrdinal};
                                std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
                                if (check(TokenKind::KwSelf))
                                {
                                    const Token& SelfTok = advance();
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
                                    IsPack = matchPackEllipsis(PackOrdinal);
                                }
                                Captures.push_back(ast::CaptureItem{Modifier, IsSelf, IsPack, Name, Init, CapIntro, PackOrdinal, spanFrom(CapStart)});
                            });
        expectClosing(TokenKind::RBracket, OpenSpan);
        return Ast.copySpan(Captures);
    }

    std::span<const ast::LambdaParam> ParserImpl::parseLambdaParamList()
    {
        std::vector<ast::LambdaParam> Params;
        const SourceRange ParenOpen = peek().Span;
        if (!expect(TokenKind::LParen))
        {
            return {};
        }
        parseCommaSeparated([this]()
                            {
                                return check(TokenKind::RParen);
                            },
                            true, [&]()
                            {
                                const SourceLocation ParamStart = peek().Span.getBegin();
                                ast::TokenOrigin Intro;
                                if (isAtSpliceExpr())
                                {
                                    ast::SpliceItem Item;
                                    Item.Splice = parseSpliceExpr(&Intro);
                                    Item.IsPackExpansion = matchPackEllipsis(Item.EllipsisTokenOrdinal);
                                    Params.push_back(ast::LambdaParam{Item, Intro, spanFrom(ParamStart)});
                                }
                                else
                                {
                                    ast::NormalLambdaParam Normal;
                                    Normal.Modifier = parseOptionalRefModifier();
                                    Normal.Name = parseBindingName(&Intro);
                                    if (Normal.Modifier != ast::RefModifierKind::None)
                                    {
                                        if (match(TokenKind::Colon))
                                        {
                                            reportInvalidSyntax(previous().Span, "lambda parameter", "reference-modified lambda parameter cannot specify an explicit type annotation; use '&T' in the type annotation instead");
                                            Normal.Type = parseType();
                                        }
                                        if (match(TokenKind::Assign))
                                        {
                                            Normal.DefaultValue = parseExpr();
                                        }
                                    }
                                    else if (match(TokenKind::Colon))
                                    {
                                        Normal.Type = parseType();
                                        if (matchPackEllipsis(Normal.EllipsisTokenOrdinal))
                                        {
                                            Normal.IsPack = true;
                                            if (match(TokenKind::Assign))
                                            {
                                                reportInvalidSyntax(previous().Span, "lambda parameter", "parameter pack cannot have a default value");
                                                Normal.DefaultValue = parseExpr();
                                            }
                                        }
                                        else if (match(TokenKind::Assign))
                                        {
                                            Normal.DefaultValue = parseExpr();
                                        }
                                    }
                                    else if (match(TokenKind::Assign))
                                    {
                                        Normal.DefaultValue = parseExpr();
                                    }
                                    Params.push_back(ast::LambdaParam{Normal, Intro, spanFrom(ParamStart)});
                                }
                            });
        expectClosing(TokenKind::RParen, ParenOpen);
        return Ast.copySpan(Params);
    }

    ast::Expr* ParserImpl::parseLambdaExpr(std::span<const ast::Attribute> LeadingAttributes, bool IsComptime, bool IsAsync, SourceRange AsyncSpan, SourceLocation StartLoc)
    {
        const Token& LambdaToken = advance();
        const ast::TokenOrigin Intro = introducerFromToken(LambdaToken);
        std::optional<std::span<const ast::CaptureItem>> Captures;
        if (check(TokenKind::LBracket))
        {
            Captures = parseLambdaCaptureList();
        }
        const std::span<const ast::LambdaParam> Params = parseLambdaParamList();
        ast::TypeNode* ReturnType = match(TokenKind::Arrow) ? parseType() : nullptr;
        ast::LambdaExpr::BodyType Body = static_cast<ast::Expr*>(nullptr);
        if (check(TokenKind::LBrace))
        {
            Body = parseBlock();
        }
        else if (match(TokenKind::FatArrow))
        {
            Body = parseExpr();
        }
        else
        {
            reportExpected("'{' or '=>' for lambda body");
            Body = Ast.make<ast::ErrorExpr>(currentSpan());
        }
        return Ast.make<ast::LambdaExpr>(LeadingAttributes, IsComptime, IsAsync, AsyncSpan, Captures, Params, ReturnType, Body, Intro, spanFrom(StartLoc));
    }

    ast::Expr* ParserImpl::parseOrElseExprWithLeadingAttrs(std::span<const ast::Attribute> LeadingAttributes, SourceLocation StartLoc)
    {
        ast::FuncType* FuncTypeNode = parseFuncType(LeadingAttributes, StartLoc);
        ast::Expr* Primary = Ast.make<ast::FuncTypeExpr>(FuncTypeNode, FuncTypeNode->getSourceRange());
        return parseOrElseExpr(Primary);
    }

    ast::Expr* ParserImpl::parseOrElseExpr(ast::Expr* Seed)
    {
        ast::Expr* Result = parseLogicalOrExpr(Seed);
        if (!check(TokenKind::KwOrelse))
        {
            return Result;
        }

        // The grammar is right-associative. Charge each pending RHS as nested,
        // but fold the chain iteratively so even a high request limit is safe.
        struct PendingOperator
        {
                ast::Expr* Left;
                SourceRange Span;
        };
        std::vector<PendingOperator> Pending;
        while (match(TokenKind::KwOrelse))
        {
            if (!enterRecursion("orelse expression"))
            {
                Result = Ast.make<ast::ErrorExpr>(currentSpan());
                break;
            }
            Pending.push_back({Result, previous().Span});
            Result = parseLogicalOrExpr(nullptr);
        }
        for (const auto& [Left, OpSpan] : std::views::reverse(Pending))
        {
            leaveRecursion();
            const SourceRange Span(Left->getSourceRange().getBegin(), Result->getSourceRange().getEnd());
            Result = Ast.make<ast::BinaryExpr>(ast::BinaryOpKind::OrElse, OpSpan, Left, Result, Span);
        }
        return Result;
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
        if (check(TokenKind::KwIs) || check(TokenKind::BangIs))
        {
            const Token& OpToken = advance();
            ast::TypeNode* TargetType = parseType();
            const SourceRange Span(Left->getSourceRange().getBegin(), TargetType->getSourceRange().getEnd());
            return Ast.make<ast::TypeTestExpr>(Left, TargetType, OpToken.is(TokenKind::BangIs), OpToken.Span, Span);
        }
        ast::BinaryOpKind Op = ast::BinaryOpKind::Equal;
        if (Cursor.peekItem().isToken() && comparisonOpForToken(peek().Kind, Op))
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
        const CursorItem Item = Cursor.peekItem();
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
        ast::Expr* Left = nullptr;
        if (Seed != nullptr || (!check(TokenKind::DotDot) && !check(TokenKind::DotDotEqual)))
        {
            Left = parseBitOrExprPrecedence(Precedence::BitOr, Seed);
            if (!check(TokenKind::DotDot) && !check(TokenKind::DotDotEqual))
            {
                return Left;
            }
        }
        const Token& OpToken = advance();
        const bool Inclusive = OpToken.is(TokenKind::DotDotEqual);
        ast::Expr* EndExpr = Inclusive || canStartBitOrExpr() ? parseBitOrExprPrecedence(Precedence::BitOr, nullptr) : nullptr;
        const SourceRange Span(Left ? Left->getSourceRange().getBegin() : OpToken.Span.getBegin(), EndExpr ? EndExpr->getSourceRange().getEnd() : OpToken.Span.getEnd());
        return Ast.make<ast::RangeExpr>(Left, EndExpr, Inclusive, OpToken.Span, Span);
    }

    ast::Expr* ParserImpl::parseBitOrExprPrecedence(Precedence MinPrecedence, ast::Expr* Seed)
    {
        ast::Expr* Left = parseUnaryExpr(Seed);
        while (true)
        {
            ast::BinaryOpKind Op = ast::BinaryOpKind::Add;
            Precedence OpPrec = Precedence::BitOr;
            if (!Cursor.peekItem().isToken() || !binaryOpForToken(peek().Kind, Op, OpPrec))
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
            const Token& AwaitToken = advance();
            ast::Expr* Operand = parseUnaryExpr(nullptr);
            return Ast.make<ast::AwaitExpr>(Operand, introducerFromToken(AwaitToken), spanFrom(AwaitToken.Span.getBegin()));
        }
        if (check(TokenKind::Plus) || check(TokenKind::Minus) || check(TokenKind::Bang) || check(TokenKind::Tilde) || check(TokenKind::KwDelete))
        {
            const Token& OpToken = advance();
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
            const Token& OpToken = advance();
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
        if (isFuncTypeKeyword())
        {
            ast::FuncType* FuncTypeNode = parseFuncType({}, peek().Span.getBegin());
            return Ast.make<ast::FuncTypeExpr>(FuncTypeNode, FuncTypeNode->getSourceRange());
        }
        if (check(TokenKind::Hash))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            if (isFuncTypeKeyword())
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
            const bool IsOptional = check(TokenKind::QuestionDot) && (checkAt(1, TokenKind::LParen) || checkAt(1, TokenKind::LBracket));
            if (IsOptional)
            {
                advance();
            }
            if (check(TokenKind::LParen))
            {
                const std::span<const ast::Argument> Args = parseArgumentList();
                Result = Ast.make<ast::CallExpr>(Result, Args, IsOptional, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
                continue;
            }
            if (check(TokenKind::LBracket))
            {
                const std::span<const ast::GenericArg> Args = parseArgumentList(TokenKind::LBracket);
                Result = Ast.make<ast::SubscriptOrGenericExpr>(Result, Args, IsOptional, SourceRange(Result->getSourceRange().getBegin(), previous().Span.getEnd()));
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
                const Token& OpToken = advance();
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
        const CursorItem Item = Cursor.peekItem();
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
                const Token& Tok = advance();
                core::NumericBase Base = core::NumericBase::Decimal;
                if (std::holds_alternative<tokenizer::NumericInfo>(Tok.Payload))
                {
                    Base = std::get<tokenizer::NumericInfo>(Tok.Payload).Base;
                }
                return Ast.make<ast::IntegerLiteralExpr>(Ast.copyString(Cursor.previousRaw()), Base, Tok.Span);
            }
        case TokenKind::FloatLiteral:
            {
                const Token& Tok = advance();
                return Ast.make<ast::FloatLiteralExpr>(Ast.copyString(Cursor.previousRaw()), Tok.Span);
            }
        case TokenKind::CharLiteral:
            {
                const Token& Tok = advance();
                const auto& Info = std::get<tokenizer::CharInfo>(Tok.Payload);
                return Ast.make<ast::CharLiteralExpr>(Info.Value, Info.Raw, Tok.Span);
            }
        case TokenKind::StringLiteral:
            {
                const Token& Tok = advance();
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
                const Token& Tok = advance();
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
        ast::Expr* Inner = parseParenthesizedExpr();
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

    ast::ExpandableExpr ParserImpl::parseExpandableExpr()
    {
        const SourceLocation ElemStart = peek().Span.getBegin();
        ast::Expr* ElemExpr = parseExpr();
        std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
        const bool IsPack = matchPackEllipsis(PackOrdinal);
        return ast::ExpandableExpr{ElemExpr, IsPack, PackOrdinal, spanFrom(ElemStart)};
    }

    ast::Expr* ParserImpl::parseTupleExprTail(ast::Expr* FirstExpr, SourceLocation FirstStart, SourceRange OpenSpan)
    {
        std::vector<ast::TupleElement> Elements;
        std::uint32_t FirstOrdinal = Token::InvalidPrePruneOrdinal;
        if (matchPackEllipsis(FirstOrdinal))
        {
            Elements.push_back(ast::TupleElement{FirstExpr, true, FirstOrdinal, spanFrom(FirstStart)});
        }
        else
        {
            Elements.push_back(ast::TupleElement{FirstExpr, false, Token::InvalidPrePruneOrdinal, FirstExpr->getSourceRange()});
        }
        if (match(TokenKind::Comma))
        {
            parseCommaSeparated([this]()
                                {
                                    return check(TokenKind::RParen);
                                },
                                true, [&]()
                                {
                                    Elements.push_back(parseExpandableExpr());
                                });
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
                    Entries.push_back(ast::MapEntry{true, Spread.Value, nullptr, Spread.EllipsisTokenOrdinal, Spread.Span});
                }
                ast::Expr* FirstVal = parseExpr();
                Entries.push_back(ast::MapEntry{false, ItemExpr, FirstVal, Token::InvalidPrePruneOrdinal, spanFrom(ItemStart)});
                if (match(TokenKind::Comma))
                {
                    parseCommaSeparated([this]()
                                        {
                                            return check(TokenKind::RBracket);
                                        },
                                        true, [&]() -> bool
                                        {
                                            const SourceLocation EntryStart = peek().Span.getBegin();
                                            ast::Expr* KeyOrSpread = parseExpr();
                                            if (match(TokenKind::Colon))
                                            {
                                                ast::Expr* Val = parseExpr();
                                                Entries.push_back(ast::MapEntry{false, KeyOrSpread, Val, Token::InvalidPrePruneOrdinal, spanFrom(EntryStart)});
                                                return true;
                                            }
                                            std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
                                            if (matchPackEllipsis(PackOrdinal))
                                            {
                                                Entries.push_back(ast::MapEntry{true, KeyOrSpread, nullptr, PackOrdinal, spanFrom(EntryStart)});
                                                return true;
                                            }
                                            reportExpected("':' or '...' in map literal");
                                            Entries.push_back(ast::MapEntry{false, KeyOrSpread, Ast.make<ast::ErrorExpr>(currentSpan()), Token::InvalidPrePruneOrdinal, spanFrom(EntryStart)});
                                            return false;
                                        });
                }
                expectClosing(TokenKind::RBracket, OpenSpan);
                return Ast.make<ast::MapLiteralExpr>(Ast.copySpan(Entries), spanFrom(OpenSpan.getBegin()));
            }
            std::uint32_t SpreadOrdinal = Token::InvalidPrePruneOrdinal;
            if (matchPackEllipsis(SpreadOrdinal))
            {
                PendingSpreads.push_back(ast::SpreadItem{ItemExpr, SpreadOrdinal, spanFrom(ItemStart)});
                if (!match(TokenKind::Comma) || check(TokenKind::RBracket))
                {
                    break;
                }
                continue;
            }
            // Non-spread, non-map element commits to an ArrayLiteralExpr.
            std::vector<ast::ArrayElement> Elements;
            Elements.reserve(PendingSpreads.size() + 1);
            for (const ast::SpreadItem& Spread : PendingSpreads)
            {
                Elements.push_back(ast::ArrayElement{Spread.Value, true, Spread.EllipsisTokenOrdinal, Spread.Span});
            }
            Elements.push_back(ast::ArrayElement{ItemExpr, false, Token::InvalidPrePruneOrdinal, spanFrom(ItemStart)});
            if (match(TokenKind::Comma))
            {
                parseCommaSeparated([this]()
                                    {
                                        return check(TokenKind::RBracket);
                                    },
                                    true, [&]()
                                    {
                                        Elements.push_back(parseExpandableExpr());
                                    });
            }
            expectClosing(TokenKind::RBracket, OpenSpan);
            return Ast.make<ast::ArrayLiteralExpr>(Ast.copySpan(Elements), spanFrom(OpenSpan.getBegin()));
        }
        expectClosing(TokenKind::RBracket, OpenSpan);
        return Ast.make<ast::UnresolvedSpreadCollectionExpr>(Ast.copySpan(PendingSpreads), spanFrom(OpenSpan.getBegin()));
    }
} // namespace ink::frontend::parser::detail
