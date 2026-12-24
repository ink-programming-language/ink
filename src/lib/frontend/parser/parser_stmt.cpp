#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    namespace
    {
        bool assignOpForToken(TokenKind Kind, ast::AssignOpKind& OutOp) noexcept
        {
            switch (Kind)
            {
            case TokenKind::Assign:
                OutOp = ast::AssignOpKind::Assign;
                return true;
            case TokenKind::PlusAssign:
                OutOp = ast::AssignOpKind::PlusAssign;
                return true;
            case TokenKind::MinusAssign:
                OutOp = ast::AssignOpKind::MinusAssign;
                return true;
            case TokenKind::StarAssign:
                OutOp = ast::AssignOpKind::StarAssign;
                return true;
            case TokenKind::SlashAssign:
                OutOp = ast::AssignOpKind::SlashAssign;
                return true;
            case TokenKind::PercentAssign:
                OutOp = ast::AssignOpKind::PercentAssign;
                return true;
            case TokenKind::AmpAssign:
                OutOp = ast::AssignOpKind::AmpAssign;
                return true;
            case TokenKind::PipeAssign:
                OutOp = ast::AssignOpKind::PipeAssign;
                return true;
            case TokenKind::CaretAssign:
                OutOp = ast::AssignOpKind::CaretAssign;
                return true;
            case TokenKind::ShiftLeftAssign:
                OutOp = ast::AssignOpKind::ShiftLeftAssign;
                return true;
            case TokenKind::ShiftRightAssign:
                OutOp = ast::AssignOpKind::ShiftRightAssign;
                return true;
            default:
                return false;
            }
        }
    } // namespace

    std::span<ast::Stmt* const> ParserImpl::parseStmtList(TokenKind StopKind)
    {
        std::vector<ast::Stmt*> Statements;
        while (!atEnd() && !check(StopKind))
        {
            const std::size_t Before = Cursor.progressStamp();
            Statements.push_back(parseStmt());
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return Ast.copySpan(Statements);
    }

    ast::BlockStmt* ParserImpl::parseBlock()
    {
        RecursionScope Guard(*this, "block");
        if (!Guard)
        {
            return Ast.make<ast::BlockStmt>(std::span<ast::Stmt* const>{}, currentSpan());
        }
        const SourceRange OpenSpan = peek().Span;
        if (!expect(TokenKind::LBrace))
        {
            return Ast.make<ast::BlockStmt>(std::span<ast::Stmt* const>{}, currentSpan());
        }
        const auto Statements = parseStmtList();
        expectClosing(TokenKind::RBrace, OpenSpan);
        return Ast.make<ast::BlockStmt>(Statements, spanFrom(OpenSpan.getBegin()));
    }

    ast::SpliceBlockStmt* ParserImpl::parseSpliceBlock()
    {
        RecursionScope Guard(*this, "splice block");
        if (!Guard)
        {
            return Ast.make<ast::SpliceBlockStmt>(std::span<ast::Stmt* const>{}, currentSpan());
        }
        if (!checkAt(1, TokenKind::LBrace))
        {
            const Token& DollarToken = advance();
            reportExpected(tokenizer::describeTokenKind(TokenKind::LBrace));
            return Ast.make<ast::SpliceBlockStmt>(std::span<ast::Stmt* const>{}, spanFrom(DollarToken.Span.getBegin()));
        }
        auto [Statements, Span] = parseSpliceBraceBody("'$' and '{' must be adjacent in splice block", [this]()
                                                       {
                                                           return parseStmtList();
                                                       });
        return Ast.make<ast::SpliceBlockStmt>(Statements, Span);
    }

    ast::Stmt* ParserImpl::parseStmt()
    {
        RecursionScope Guard(*this, "statement");
        if (!Guard)
        {
            return Ast.make<ast::ErrorStmt>(currentSpan());
        }
        // LabeledStmt ::= DeclName ':' (WhileStmt | DoWhileStmt | ForStmt | SwitchStmt | ComptimeForStmt)
        const std::optional<CursorItem> AfterName = peekAfterDeclName();
        if (AfterName.has_value() && AfterName->isToken(TokenKind::Colon))
        {
            const SourceLocation LabelStart = peek().Span.getBegin();
            const ast::DeclName Label = parseDeclName();
            expect(TokenKind::Colon);
            ast::Stmt* Body = nullptr;
            if (check(TokenKind::KwWhile))
            {
                Body = parseWhileStmt();
            }
            else if (check(TokenKind::KwDo))
            {
                Body = parseDoWhileStmt();
            }
            else if (check(TokenKind::KwFor))
            {
                Body = parseForStmt();
            }
            else if (check(TokenKind::KwSwitch))
            {
                Body = parseSwitchStmt();
            }
            else if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwFor))
            {
                Body = parseComptimeForStmt();
            }
            else
            {
                reportExpected("'while', 'do', 'for', 'switch', or 'comptime for' after label");
                Body = Ast.make<ast::ErrorStmt>(currentSpan());
            }
            return Ast.make<ast::LabeledStmt>(Label, Body, spanFrom(LabelStart));
        }

        // SpliceExpr '...' ';' vs SimpleStmt starting with SpliceExpr (e.g. '$(xs)...[0] = 1;' or '$(x);')
        if (isAtSpliceExpr())
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            ast::SpliceExpr* Splice = parseSpliceExpr();
            if (check(TokenKind::Ellipsis) && !checkAt(1, TokenKind::LBracket))
            {
                const Token& EllipsisToken = advance();
                if (!expect(TokenKind::Semicolon))
                {
                    synchronizeToStmtBoundary();
                }
                return Ast.make<ast::SplicePackStmt>(Splice, EllipsisToken.PrePruneOrdinal, spanFrom(StartLoc));
            }
            ast::Expr* LeftExpr = parseOrElseExpr(Splice);
            return parseSimpleStmtFromExpr(LeftExpr, true);
        }

        if (check(TokenKind::Hash))
        {
            const SourceLocation StartLoc = peek().Span.getBegin();
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            if ((check(TokenKind::KwFunc) && checkAt(1, TokenKind::LParen)) || check(TokenKind::KwFuncPtr))
            {
                ast::Expr* LeftExpr = parseOrElseExprWithLeadingAttrs(Attrs, StartLoc);
                return parseSimpleStmtFromExpr(LeftExpr, true);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::LBrace))
            {
                advance();
                ast::BlockStmt* Body = parseBlock();
                return Ast.make<ast::ComptimeBlockStmt>(Attrs, Body, spanFrom(StartLoc));
            }
            ast::Decl* Local = parseDeclWithPrefix(ast::DeclSlotKind::Local, Attrs, StartLoc);
            return Ast.make<ast::DeclStmt>(Local, Local->getSourceRange());
        }

        if (check(TokenKind::KwTemplate) || check(TokenKind::At) || check(TokenKind::KwPublic) || check(TokenKind::KwPrivate) || check(TokenKind::KwStatic) || check(TokenKind::KwVar) || check(TokenKind::KwConst) || check(TokenKind::KwStruct) || check(TokenKind::KwClass) || check(TokenKind::KwUnion) || check(TokenKind::KwEnum) || check(TokenKind::KwInterface) || check(TokenKind::KwUsing))
        {
            ast::Decl* Local = parseDeclWithPrefix(ast::DeclSlotKind::Local);
            return Ast.make<ast::DeclStmt>(Local, Local->getSourceRange());
        }

        if (check(TokenKind::KwFunc))
        {
            if (checkAt(1, TokenKind::LParen))
            {
                return parseSimpleStmt(true);
            }
            ast::Decl* Local = parseDeclWithPrefix(ast::DeclSlotKind::Local);
            return Ast.make<ast::DeclStmt>(Local, Local->getSourceRange());
        }

        const std::size_t ModifierCount = functionModifierCount();
        if (ModifierCount != 0 && checkAt(ModifierCount, TokenKind::KwFunc))
        {
            ast::Decl* Local = parseDeclWithPrefix(ast::DeclSlotKind::Local);
            return Ast.make<ast::DeclStmt>(Local, Local->getSourceRange());
        }

        // Consume a malformed run once. Treating each modifier as a new
        // synchronization point would rescan the same suffix quadratically.
        if (ModifierCount > 1 || check(TokenKind::KwAsync) || check(TokenKind::KwGenerator))
        {
            const SourceLocation Start = currentSpan().getBegin();
            for (std::size_t Index = 0; Index < ModifierCount; ++Index)
            {
                advance();
            }
            reportInvalidModifier(spanFrom(Start), "statement", "expected 'func' after function modifiers");
            match(TokenKind::Semicolon);
            return Ast.make<ast::ErrorStmt>(spanFrom(Start));
        }

        if (check(TokenKind::KwComptime))
        {
            if (checkAt(1, TokenKind::KwIf))
            {
                return parseComptimeIfStmt();
            }
            if (checkAt(1, TokenKind::KwFor))
            {
                return parseComptimeForStmt();
            }
            if (checkAt(1, TokenKind::KwBreak))
            {
                return parseLabeledJumpStmt<ast::ComptimeBreakStmt>(true);
            }
            if (checkAt(1, TokenKind::KwContinue))
            {
                return parseLabeledJumpStmt<ast::ComptimeContinueStmt>(true);
            }
            if (checkAt(1, TokenKind::LBrace))
            {
                const SourceLocation StartLoc = advance().Span.getBegin();
                ast::BlockStmt* Body = parseBlock();
                return Ast.make<ast::ComptimeBlockStmt>(std::span<const ast::Attribute>{}, Body, spanFrom(StartLoc));
            }
            if (checkAt(1, TokenKind::KwVar) || checkAt(1, TokenKind::KwConst))
            {
                ast::Decl* Local = parseDeclWithPrefix(ast::DeclSlotKind::Local);
                return Ast.make<ast::DeclStmt>(Local, Local->getSourceRange());
            }
            return parseSimpleStmt(true);
        }

        if (check(TokenKind::LBrace))
        {
            return parseBlock();
        }
        if (check(TokenKind::KwIf))
        {
            return parseIfStmt();
        }
        if (check(TokenKind::KwSwitch))
        {
            return parseSwitchStmt();
        }
        if (check(TokenKind::KwWhile))
        {
            return parseWhileStmt();
        }
        if (check(TokenKind::KwDo))
        {
            return parseDoWhileStmt();
        }
        if (check(TokenKind::KwFor))
        {
            return parseForStmt();
        }
        if (check(TokenKind::KwReturn))
        {
            return parseReturnStmt();
        }
        if (check(TokenKind::KwBreak))
        {
            return parseLabeledJumpStmt<ast::BreakStmt>(false);
        }
        if (check(TokenKind::KwContinue))
        {
            return parseLabeledJumpStmt<ast::ContinueStmt>(false);
        }
        if (check(TokenKind::KwDefer))
        {
            return parseDeferStmt();
        }
        if (check(TokenKind::KwYield))
        {
            return parseYieldStmt();
        }
        return parseSimpleStmt(true);
    }

    ast::Stmt* ParserImpl::parseSimpleStmt(bool ConsumeSemicolon)
    {
        ast::Expr* Left = parseOrElseExpr();
        return parseSimpleStmtFromExpr(Left, ConsumeSemicolon);
    }

    ast::Stmt* ParserImpl::parseSimpleStmtFromExpr(ast::Expr* LeftExpr, bool ConsumeSemicolon)
    {
        const SourceLocation StartLoc = LeftExpr->getSourceRange().getBegin();
        ast::AssignOpKind Op = ast::AssignOpKind::Assign;
        if (Cursor.peekItem().isToken() && assignOpForToken(peek().Kind, Op))
        {
            const SourceRange OpSpan = advance().Span;
            ast::Expr* Value = parseExpr();
            if (ConsumeSemicolon && !expect(TokenKind::Semicolon))
            {
                synchronizeToStmtBoundary();
            }
            return Ast.make<ast::AssignStmt>(LeftExpr, Op, OpSpan, Value, spanFrom(StartLoc));
        }
        if (ConsumeSemicolon && !expect(TokenKind::Semicolon))
        {
            synchronizeToStmtBoundary();
        }
        return Ast.make<ast::ExprStmt>(LeftExpr, spanFrom(StartLoc));
    }

    std::span<ast::Stmt* const> ParserImpl::parseSimpleStmtList()
    {
        std::vector<ast::Stmt*> Items;
        parseCommaSeparated([]() noexcept
                            {
                                return false;
                            },
                            false, [&]()
                            {
                                Items.push_back(parseSimpleStmt(false));
                            });
        return Ast.copySpan(Items);
    }

    bool ParserImpl::hasTopLevelSemicolonBeforeRParen() const noexcept
    {
        TokenCursor::LookaheadScanner Scan = Cursor.lookahead();
        while (!Scan.atEnd())
        {
            if (Scan.isPreparsedPlaceholder())
            {
                Scan.advanceRaw();
                continue;
            }
            if (Scan.isRawToken(TokenKind::RParen))
            {
                return false;
            }
            if (Scan.isRawToken(TokenKind::Semicolon))
            {
                return true;
            }
            if (Scan.isRawToken(TokenKind::LParen) || Scan.isRawToken(TokenKind::LBracket) || Scan.isRawToken(TokenKind::LBrace))
            {
                if (!Scan.skipBalancedDelimiter())
                {
                    return false;
                }
                continue;
            }
            Scan.advanceRaw();
        }
        return false;
    }

    ast::InitExprHeader ParserImpl::parseInitExprHeader()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        ast::StmtInit Init;
        if (hasTopLevelSemicolonBeforeRParen())
        {
            if (check(TokenKind::Semicolon))
            {
                reportInvalidSyntax(peek().Span, "condition header", "empty initializer is not allowed before ';'");
                advance();
            }
            else if (check(TokenKind::KwVar) || check(TokenKind::KwConst))
            {
                Init = ast::StmtInit::makeDecl(parseVarDeclCore(ast::DeclSlotKind::Local, {}));
            }
            else
            {
                Init = ast::StmtInit::makeStmts(parseSimpleStmtList());
                expect(TokenKind::Semicolon);
            }
        }
        ast::Expr* Condition = parseExpr();
        return ast::InitExprHeader{Init, Condition, spanFrom(StartLoc)};
    }

    ast::IfStmt* ParserImpl::parseIfStmt()
    {
        RecursionScope Guard(*this, "if statement");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::IfStmt>(ast::InitExprHeader{{}, Ast.make<ast::ErrorExpr>(Span), Span}, Ast.make<ast::BlockStmt>(std::span<ast::Stmt* const>{}, Span), std::span<const ast::IfStmtElifBranch>{}, nullptr, Span);
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        const ast::InitExprHeader Header = parseParenthesizedInitExprHeader();
        ast::BlockStmt* ThenBlock = parseBlock();
        std::vector<ast::IfStmtElifBranch> ElifBranches;
        while (check(TokenKind::KwElif))
        {
            const SourceLocation ElifStart = advance().Span.getBegin();
            const ast::InitExprHeader ElifHeader = parseParenthesizedInitExprHeader();
            ast::BlockStmt* ElifBlock = parseBlock();
            ElifBranches.push_back(ast::IfStmtElifBranch{ElifHeader, ElifBlock, spanFrom(ElifStart)});
        }
        ast::BlockStmt* ElseBlock = nullptr;
        if (match(TokenKind::KwElse))
        {
            if (check(TokenKind::KwIf))
            {
                reportInvalidSyntax(peek().Span, "if statement", "use 'elif' instead of 'else if'");
                parseIfStmt();
            }
            else
            {
                ElseBlock = parseBlock();
            }
        }
        return Ast.make<ast::IfStmt>(Header, ThenBlock, Ast.copySpan(ElifBranches), ElseBlock, spanFrom(StartLoc));
    }

    ast::ComptimeStmtBranch ParserImpl::parseComptimeStmtBranch()
    {
        if (check(TokenKind::LBrace))
        {
            ast::BlockStmt* Block = parseBlock();
            return ast::ComptimeStmtBranch{Block, Block->getSourceRange()};
        }
        if (isAtSpliceBlockStart())
        {
            ast::SpliceBlockStmt* SpliceBlock = parseSpliceBlock();
            return ast::ComptimeStmtBranch{SpliceBlock, SpliceBlock->getSourceRange()};
        }
        if (isAtSpliceExpr())
        {
            auto* Splice = parseSpliceDecl(ast::DeclSlotKind::Local);
            return ast::ComptimeStmtBranch{Splice, Splice->getSourceRange()};
        }
        reportExpected("'{ ... }', '${ ... }', or '$(...);'");
        return ast::ComptimeStmtBranch{Ast.make<ast::BlockStmt>(std::span<ast::Stmt* const>{}, currentSpan()), currentSpan()};
    }

    ast::ComptimeIfStmt* ParserImpl::parseComptimeIfStmt()
    {
        RecursionScope Guard(*this, "comptime if statement");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::ComptimeIfStmt>(Ast.make<ast::ErrorExpr>(Span), ast::ComptimeStmtBranch{}, std::span<const ast::ComptimeStmtElifBranch>{}, std::nullopt, Span);
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        expect(TokenKind::KwIf);
        ast::Expr* Condition = parseParenthesizedExpr();
        const ast::ComptimeStmtBranch ThenBranch = parseComptimeStmtBranch();
        const auto ElifBranches = parseElifBranches<ast::ComptimeStmtElifBranch>([this]()
                                                                                 {
                                                                                     return parseComptimeStmtBranch();
                                                                                 });
        const auto ElseBranch = parseComptimeElseBranch<ast::ComptimeStmtBranch>(
            "comptime if statement",
            [this]()
            {
                return parseComptimeStmtBranch();
            },
            [this]()
            {
                (void)parseComptimeIfStmt();
            });
        return Ast.make<ast::ComptimeIfStmt>(Condition, ThenBranch, ElifBranches, ElseBranch, spanFrom(StartLoc));
    }

    ast::SwitchStmt* ParserImpl::parseSwitchStmt()
    {
        RecursionScope Guard(*this, "switch statement");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::SwitchStmt>(ast::InitExprHeader{{}, Ast.make<ast::ErrorExpr>(Span), Span}, std::span<const ast::SwitchArm>{}, Span);
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        const ast::InitExprHeader Header = parseParenthesizedInitExprHeader();
        const SourceRange BraceOpen = peek().Span;
        std::vector<ast::SwitchArm> Arms;
        if (expect(TokenKind::LBrace))
        {
            while (!atEnd() && !check(TokenKind::RBrace))
            {
                const SourceLocation ArmStart = peek().Span.getBegin();
                if (match(TokenKind::KwCase))
                {
                    std::vector<ast::Expr*> Items;
                    parseCommaSeparated([this]()
                                        {
                                            return check(TokenKind::Colon);
                                        },
                                        true, [&]()
                                        {
                                            Items.push_back(parseExpr());
                                        });
                    if (Items.empty())
                    {
                        reportInvalidSyntax(spanFrom(ArmStart), "switch arm", "'case' requires at least one expression before ':'");
                    }
                    expect(TokenKind::Colon);
                    ast::BlockStmt* Body = parseBlock();
                    Arms.push_back(ast::SwitchArm{false, Ast.copySpan(Items), Body, spanFrom(ArmStart)});
                }
                else if (match(TokenKind::KwDefault))
                {
                    expect(TokenKind::Colon);
                    ast::BlockStmt* Body = parseBlock();
                    Arms.push_back(ast::SwitchArm{true, {}, Body, spanFrom(ArmStart)});
                }
                else
                {
                    reportExpected("'case' or 'default' in switch statement");
                    std::size_t Depth = 0;
                    while (!atEnd())
                    {
                        if (Depth == 0 && (check(TokenKind::KwCase) || check(TokenKind::KwDefault) || check(TokenKind::RBrace)))
                        {
                            break;
                        }
                        if (check(TokenKind::LBrace))
                        {
                            ++Depth;
                        }
                        else if (check(TokenKind::RBrace))
                        {
                            --Depth;
                        }
                        advance();
                    }
                }
            }
            expectClosing(TokenKind::RBrace, BraceOpen);
        }
        return Ast.make<ast::SwitchStmt>(Header, Ast.copySpan(Arms), spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseWhileStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Expr* Condition = parseParenthesizedExpr();
        ast::BlockStmt* Body = parseBlock();
        return Ast.make<ast::WhileStmt>(Condition, Body, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseDoWhileStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::BlockStmt* Body = parseBlock();
        expect(TokenKind::KwWhile);
        ast::Expr* Condition = parseParenthesizedExpr();
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToStmtBoundary();
        }
        return Ast.make<ast::DoWhileStmt>(Body, Condition, spanFrom(StartLoc));
    }

    ast::ForInHeader ParserImpl::parseForInHeader()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        ast::ForInHeader ForIn;
        if (check(TokenKind::Amp))
        {
            const ast::RefModifierKind RefMod = parseOptionalRefModifier();
            ForIn.BindingMode = RefMod == ast::RefModifierKind::ConstRef ? ast::ForInBindingMode::ConstRef : ast::ForInBindingMode::Ref;
            ast::TokenOrigin Intro;
            const ast::BindingName Name = parseBindingName(&Intro);
            ForIn.Target = Ast.make<ast::BindingTarget>(ast::BindingTarget{Name, Intro, Name.Span});
        }
        else
        {
            if (match(TokenKind::KwVar))
            {
                ForIn.BindingMode = ast::ForInBindingMode::Var;
            }
            else if (match(TokenKind::KwConst))
            {
                ForIn.BindingMode = ast::ForInBindingMode::Const;
            }
            ForIn.Target = parseBindingTarget();
            if (match(TokenKind::Colon))
            {
                ForIn.Type = parseType();
            }
        }
        expect(TokenKind::KwIn);
        ForIn.Iterable = parseExpr();
        ForIn.Span = spanFrom(StartLoc);
        return ForIn;
    }

    ast::ForHeader ParserImpl::parseForHeader()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (hasTopLevelSemicolonBeforeRParen())
        {
            ast::ForClassicHeader Classic;
            if (check(TokenKind::KwVar) || check(TokenKind::KwConst))
            {
                Classic.Init = ast::StmtInit::makeDecl(parseVarDeclCore(ast::DeclSlotKind::Local, {}));
            }
            else if (match(TokenKind::Semicolon))
            {
                // Empty init clause.
            }
            else
            {
                Classic.Init = ast::StmtInit::makeStmts(parseSimpleStmtList());
                expect(TokenKind::Semicolon);
            }
            if (!check(TokenKind::Semicolon))
            {
                Classic.Condition = parseExpr();
            }
            expect(TokenKind::Semicolon);
            if (!check(TokenKind::RParen))
            {
                Classic.StepStmts = parseSimpleStmtList();
            }
            Classic.Span = spanFrom(StartLoc);
            return ast::ForHeader{Classic, Classic.Span};
        }
        const ast::ForInHeader ForIn = parseForInHeader();
        return ast::ForHeader{ForIn, ForIn.Span};
    }

    ast::Stmt* ParserImpl::parseForStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        std::optional<ast::TokenOrigin> Await;
        if (check(TokenKind::KwAwait))
        {
            Await = introducerFromToken(advance());
        }
        const ast::ForHeader Header = parseParenthesized(
            [this, IsAwait = Await.has_value()]()
            {
                if (IsAwait)
                {
                    const ast::ForInHeader ForIn = parseForInHeader();
                    return ast::ForHeader{ForIn, ForIn.Span};
                }
                return parseForHeader();
            },
            []()
            {
                return ast::ForHeader{};
            });
        ast::BlockStmt* Body = parseBlock();
        return Ast.make<ast::ForStmt>(Await, Header, Body, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseComptimeForStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const Token& ForToken = peek();
        const std::uint32_t ForOrdinal = expect(TokenKind::KwFor) ? ForToken.PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
        const ast::ForHeader Header = parseParenthesized(
            [this]()
            {
                return parseForHeader();
            },
            []()
            {
                return ast::ForHeader{};
            });
        const ast::ComptimeStmtBranch Body = parseComptimeStmtBranch();
        return Ast.make<ast::ComptimeForStmt>(Header, Body, ForOrdinal, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseReturnStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Expr* Value = nullptr;
        if (!check(TokenKind::Semicolon))
        {
            Value = parseExpr();
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToStmtBoundary();
        }
        return Ast.make<ast::ReturnStmt>(Value, spanFrom(StartLoc));
    }

    template <typename StmtT>
    ast::Stmt* ParserImpl::parseLabeledJumpStmt(bool IsComptime)
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        if (IsComptime)
        {
            advance();
        }
        const ast::DeclName Label = isAtDeclNameStart() ? parseDeclName() : ast::DeclName{};
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToStmtBoundary();
        }
        return Ast.make<StmtT>(Label, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseDeferStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Stmt* Body = check(TokenKind::LBrace) ? static_cast<ast::Stmt*>(parseBlock()) : parseSimpleStmt(true);
        return Ast.make<ast::DeferStmt>(Body, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseYieldStmt()
    {
        const Token& YieldToken = advance();
        ast::Expr* Value = nullptr;
        if (!check(TokenKind::Semicolon))
        {
            Value = parseExpr();
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToStmtBoundary();
        }
        return Ast.make<ast::YieldStmt>(Value, introducerFromToken(YieldToken), spanFrom(YieldToken.Span.getBegin()));
    }
} // namespace ink::frontend::parser::detail
