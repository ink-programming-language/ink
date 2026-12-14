#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    namespace
    {
        std::optional<ast::AssignOpKind> lookupAssignOp(TokenKind Kind) noexcept
        {
            switch (Kind)
            {
            case TokenKind::Assign:
                return ast::AssignOpKind::Assign;
            case TokenKind::PlusAssign:
                return ast::AssignOpKind::PlusAssign;
            case TokenKind::MinusAssign:
                return ast::AssignOpKind::MinusAssign;
            case TokenKind::StarAssign:
                return ast::AssignOpKind::StarAssign;
            case TokenKind::SlashAssign:
                return ast::AssignOpKind::SlashAssign;
            case TokenKind::PercentAssign:
                return ast::AssignOpKind::PercentAssign;
            case TokenKind::AmpAssign:
                return ast::AssignOpKind::AmpAssign;
            case TokenKind::PipeAssign:
                return ast::AssignOpKind::PipeAssign;
            case TokenKind::CaretAssign:
                return ast::AssignOpKind::CaretAssign;
            case TokenKind::ShiftLeftAssign:
                return ast::AssignOpKind::ShiftLeftAssign;
            case TokenKind::ShiftRightAssign:
                return ast::AssignOpKind::ShiftRightAssign;
            default:
                return std::nullopt;
            }
        }
    } // namespace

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
            return Ast.make<ast::BlockStmt>(std::span<ast::Stmt* const>{}, OpenSpan);
        }
        std::vector<ast::Stmt*> Statements;
        while (!atEnd() && !check(TokenKind::RBrace))
        {
            const std::size_t Before = Cursor.progressStamp();
            Statements.push_back(parseStmt());
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        expectClosing(TokenKind::RBrace, OpenSpan);
        return Ast.make<ast::BlockStmt>(Ast.copySpan(Statements), spanFrom(OpenSpan.getBegin()));
    }

    ast::SpliceBlockStmt* ParserImpl::parseSpliceBlock()
    {
        RecursionScope Guard(*this, "splice block");
        if (!Guard)
        {
            return Ast.make<ast::SpliceBlockStmt>(std::span<ast::Stmt* const>{}, currentSpan());
        }
        const Token DollarToken = advance();
        if (!check(TokenKind::LBrace))
        {
            reportExpected("'{' after '$'");
            return Ast.make<ast::SpliceBlockStmt>(std::span<ast::Stmt* const>{}, spanFrom(DollarToken.Span.getBegin()));
        }
        if (!TokenCursor::areAdjacent(DollarToken, peek()))
        {
            reportAdjacency(SourceRange(DollarToken.Span.getBegin(), peek().Span.getEnd()), "'$' and '{' must be adjacent in splice block");
        }
        const SourceRange BraceOpen = advance().Span;
        const SourceRange GroupOpen(DollarToken.Span.getBegin(), BraceOpen.getEnd());
        std::vector<ast::Stmt*> Statements;
        while (!atEnd() && !check(TokenKind::RBrace))
        {
            const std::size_t Before = Cursor.progressStamp();
            Statements.push_back(parseStmt());
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        expectClosing(TokenKind::RBrace, GroupOpen);
        return Ast.make<ast::SpliceBlockStmt>(Ast.copySpan(Statements), spanFrom(DollarToken.Span.getBegin()));
    }

    ast::Stmt* ParserImpl::parseStmt()
    {
        if (check(TokenKind::Hash))
        {
            const SourceRange PrefixStart = peek().Span;
            const std::span<const ast::Attribute> Attrs = parseAttributes();
            if ((check(TokenKind::KwFunc) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::LParen)) || (check(TokenKind::KwUnsafe) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwFunc) && !Cursor.isPreparsedSplice(2) && peek(2).is(TokenKind::LParen)))
            {
                ast::Expr* LeftExpr = parseLogicalOrExprWithLeadingAttrs(Attrs, PrefixStart.getBegin());
                return parseSimpleStmtFromExpr(LeftExpr, true);
            }
            ast::Decl* Declaration = parseLocalDeclWithLeadingAttributes(Attrs, PrefixStart);
            return Ast.make<ast::DeclStmt>(Declaration, Declaration->getSourceRange());
        }
        if (check(TokenKind::At) || check(TokenKind::KwTemplate) || check(TokenKind::KwPublic) || check(TokenKind::KwPrivate) || check(TokenKind::KwStatic) || check(TokenKind::KwVar) || check(TokenKind::KwConst) || check(TokenKind::KwStruct) || check(TokenKind::KwClass) || check(TokenKind::KwUnion) || check(TokenKind::KwEnum) || check(TokenKind::KwInterface) || check(TokenKind::KwUsing))
        {
            ast::Decl* Declaration = parseLocalDecl();
            return Ast.make<ast::DeclStmt>(Declaration, Declaration->getSourceRange());
        }
        if (check(TokenKind::KwFunc))
        {
            if (!Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::LParen))
            {
                return parseSimpleStmt(true);
            }
            ast::Decl* Declaration = parseLocalDecl();
            return Ast.make<ast::DeclStmt>(Declaration, Declaration->getSourceRange());
        }
        if (check(TokenKind::KwUnsafe) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwFunc) && !(!Cursor.isPreparsedSplice(2) && peek(2).is(TokenKind::LParen)))
        {
            ast::Decl* Declaration = parseLocalDecl();
            return Ast.make<ast::DeclStmt>(Declaration, Declaration->getSourceRange());
        }
        if (check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1) && (peek(1).isOneOf(TokenKind::KwVar, TokenKind::KwConst, TokenKind::KwFunc) || (peek(1).is(TokenKind::KwUnsafe) && !Cursor.isPreparsedSplice(2) && peek(2).is(TokenKind::KwFunc))))
        {
            ast::Decl* Declaration = parseLocalDecl();
            return Ast.make<ast::DeclStmt>(Declaration, Declaration->getSourceRange());
        }
        return parseNonDeclStmt(true);
    }

    ast::Stmt* ParserImpl::parseNonDeclStmt(bool AllowBlockScopedStmts)
    {
        if (check(TokenKind::LBrace))
        {
            return parseBlock();
        }
        if (check(TokenKind::KwIf))
        {
            return parseIfStmt();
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
        if (check(TokenKind::KwMatch))
        {
            return parseMatchStmt();
        }
        if (check(TokenKind::KwReturn))
        {
            return parseReturnStmt();
        }
        if (check(TokenKind::KwBreak))
        {
            return parseBreakStmt();
        }
        if (check(TokenKind::KwContinue))
        {
            return parseContinueStmt();
        }
        if (check(TokenKind::KwDefer))
        {
            ast::Stmt* StmtNode = parseDeferStmt();
            if (!AllowBlockScopedStmts)
            {
                reportInvalidSyntax(StmtNode->getSourceRange(), "match arm", "'defer' statement is only allowed inside a block or splice block; wrap it in '{ ... }'");
                return Ast.make<ast::ErrorStmt>(StmtNode->getSourceRange());
            }
            return StmtNode;
        }
        if (check(TokenKind::KwYield))
        {
            return parseYieldStmt();
        }
        if (check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1))
        {
            const TokenKind Next = peek(1).Kind;
            if (Next == TokenKind::KwIf)
            {
                ast::Stmt* StmtNode = parseComptimeIfStmt();
                if (!AllowBlockScopedStmts)
                {
                    reportInvalidSyntax(StmtNode->getSourceRange(), "match arm", "'comptime if' statement is only allowed inside a block or splice block; wrap it in '{ ... }'");
                    return Ast.make<ast::ErrorStmt>(StmtNode->getSourceRange());
                }
                return StmtNode;
            }
            if (Next == TokenKind::KwMatch)
            {
                ast::Stmt* StmtNode = parseComptimeMatchStmt();
                if (!AllowBlockScopedStmts)
                {
                    reportInvalidSyntax(StmtNode->getSourceRange(), "match arm", "'comptime match' statement is only allowed inside a block or splice block; wrap it in '{ ... }'");
                    return Ast.make<ast::ErrorStmt>(StmtNode->getSourceRange());
                }
                return StmtNode;
            }
            if (Next == TokenKind::KwFor)
            {
                ast::Stmt* StmtNode = parseComptimeForStmt();
                if (!AllowBlockScopedStmts)
                {
                    reportInvalidSyntax(StmtNode->getSourceRange(), "match arm", "'comptime for' statement is only allowed inside a block or splice block; wrap it in '{ ... }'");
                    return Ast.make<ast::ErrorStmt>(StmtNode->getSourceRange());
                }
                return StmtNode;
            }
            if (Next == TokenKind::KwBreak)
            {
                return parseComptimeBreakStmt();
            }
            if (Next == TokenKind::KwContinue)
            {
                return parseComptimeContinueStmt();
            }
            if (Next == TokenKind::LBrace)
            {
                const SourceLocation StartLoc = advance().Span.getBegin();
                ast::BlockStmt* Body = parseBlock();
                return Ast.make<ast::ComptimeBlockStmt>(Body, spanFrom(StartLoc));
            }
            if (Next == TokenKind::LParen)
            {
                return parseSimpleStmt(true);
            }
            reportUnexpected("statement after 'comptime'");
            synchronizeToStmtBoundary();
            return Ast.make<ast::ErrorStmt>(currentSpan());
        }
        if (check(TokenKind::KwUnsafe) && !Cursor.isPreparsedSplice(1))
        {
            const TokenKind Next = peek(1).Kind;
            if (Next == TokenKind::LBrace)
            {
                const SourceLocation StartLoc = advance().Span.getBegin();
                ast::BlockStmt* Body = parseBlock();
                return Ast.make<ast::UnsafeBlockStmt>(Body, spanFrom(StartLoc));
            }
            if (Next == TokenKind::LParen || (Next == TokenKind::KwFunc && !Cursor.isPreparsedSplice(2) && peek(2).is(TokenKind::LParen)))
            {
                return parseSimpleStmt(true);
            }
            reportUnexpected("statement after 'unsafe'");
            synchronizeToStmtBoundary();
            return Ast.make<ast::ErrorStmt>(currentSpan());
        }
        if (check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Colon))
        {
            const Token LabelToken = advance();
            advance();
            ast::Stmt* Loop = nullptr;
            if (check(TokenKind::KwWhile))
            {
                Loop = parseWhileStmt();
            }
            else if (check(TokenKind::KwDo))
            {
                Loop = parseDoWhileStmt();
            }
            else if (check(TokenKind::KwFor))
            {
                Loop = parseForStmt();
            }
            else if (check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwFor))
            {
                ast::Stmt* ComptimeLoop = parseComptimeForStmt();
                if (!AllowBlockScopedStmts)
                {
                    const SourceRange FullSpan = spanFrom(LabelToken.Span.getBegin());
                    reportInvalidSyntax(FullSpan, "match arm", "labeled 'comptime for' statement is only allowed inside a block or splice block; wrap it in '{ ... }'");
                    return Ast.make<ast::ErrorStmt>(FullSpan);
                }
                Loop = ComptimeLoop;
            }
            else
            {
                reportExpected(AllowBlockScopedStmts ? "'while', 'do', 'for', or 'comptime for' after loop label" : "'while', 'do', or 'for' after loop label");
                Loop = Ast.make<ast::ErrorStmt>(currentSpan());
            }
            return Ast.make<ast::LabeledLoopStmt>(internToken(LabelToken), LabelToken.Span, Loop, spanFrom(LabelToken.Span.getBegin()));
        }
        return parseSimpleStmt(true);
    }

    ast::Stmt* ParserImpl::parseSimpleStmt(bool ConsumeSemicolon)
    {
        const std::size_t Before = Cursor.progressStamp();
        ast::Expr* Left = parseLogicalOrExpr();
        if (Cursor.progressStamp() == Before)
        {
            const SourceRange Span = currentSpan();
            synchronizeToStmtBoundary();
            return Ast.make<ast::ErrorStmt>(Span);
        }
        return parseSimpleStmtFromExpr(Left, ConsumeSemicolon);
    }

    ast::Stmt* ParserImpl::parseSimpleStmtFromExpr(ast::Expr* LeftExpr, bool ConsumeSemicolon)
    {
        const SourceLocation StartLoc = LeftExpr->getSourceRange().getBegin();
        if (!Cursor.isPreparsedSplice(0))
        {
            if (const std::optional<ast::AssignOpKind> Op = lookupAssignOp(peek().Kind))
            {
                const SourceRange OpSpan = advance().Span;
                ast::Expr* RightExpr = parseExpr();
                if (ConsumeSemicolon)
                {
                    if (!expect(TokenKind::Semicolon))
                    {
                        synchronizeToStmtBoundary();
                    }
                }
                return Ast.make<ast::AssignStmt>(LeftExpr, *Op, OpSpan, RightExpr, spanFrom(StartLoc));
            }
        }
        if (ConsumeSemicolon)
        {
            if (!expect(TokenKind::Semicolon))
            {
                synchronizeToStmtBoundary();
            }
        }
        return Ast.make<ast::ExprStmt>(LeftExpr, spanFrom(StartLoc));
    }

    std::span<ast::Stmt* const> ParserImpl::parseSimpleStmtList()
    {
        std::vector<ast::Stmt*> Items;
        while (!atEnd())
        {
            const std::size_t Before = Cursor.progressStamp();
            Items.push_back(parseSimpleStmt(false));
            if (!match(TokenKind::Comma))
            {
                break;
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return Ast.copySpan(Items);
    }

    ast::IfStmt* ParserImpl::parseIfStmt()
    {
        RecursionScope Guard(*this, "if statement");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::IfStmt>(Ast.make<ast::ErrorExpr>(Span), Ast.make<ast::BlockStmt>(std::span<ast::Stmt* const>{}, Span), nullptr, Span);
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        ast::BlockStmt* ThenBlock = parseBlock();
        ast::Stmt* ElseBranch = nullptr;
        if (match(TokenKind::KwElse))
        {
            if (check(TokenKind::KwIf))
            {
                ElseBranch = parseIfStmt();
            }
            else
            {
                ElseBranch = parseBlock();
            }
        }
        return Ast.make<ast::IfStmt>(Condition, ThenBlock, ElseBranch, spanFrom(StartLoc));
    }

    ast::ComptimeStmtBranch ParserImpl::parseComptimeStmtBranch()
    {
        if (check(TokenKind::LBrace))
        {
            ast::BlockStmt* Block = parseBlock();
            return ast::ComptimeStmtBranch{ast::ComptimeStmtBranchKind::Block, Block, nullptr, nullptr, Block->getSourceRange()};
        }
        if (check(TokenKind::Dollar) && !Cursor.isPreparsedSplice(0) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::LBrace))
        {
            ast::SpliceBlockStmt* SpliceBlock = parseSpliceBlock();
            return ast::ComptimeStmtBranch{ast::ComptimeStmtBranchKind::SpliceBlock, nullptr, SpliceBlock, nullptr, SpliceBlock->getSourceRange()};
        }
        if (isAtSpliceStart())
        {
            auto* Splice = static_cast<ast::SpliceDecl*>(parseSpliceDecl(ast::DeclSlotKind::Local));
            return ast::ComptimeStmtBranch{ast::ComptimeStmtBranchKind::SpliceDecl, nullptr, nullptr, Splice, Splice->getSourceRange()};
        }
        reportExpected("'{', '${ ... }', or '$(...);'");
        auto* EmptyBlock = Ast.make<ast::BlockStmt>(std::span<ast::Stmt* const>{}, currentSpan());
        return ast::ComptimeStmtBranch{ast::ComptimeStmtBranchKind::Block, EmptyBlock, nullptr, nullptr, currentSpan()};
    }

    ast::ComptimeIfStmt* ParserImpl::parseComptimeIfStmt()
    {
        RecursionScope Guard(*this, "comptime if statement");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            auto* EmptyBlock = Ast.make<ast::BlockStmt>(std::span<ast::Stmt* const>{}, Span);
            return Ast.make<ast::ComptimeIfStmt>(Ast.make<ast::ErrorExpr>(Span), ast::ComptimeStmtBranch{ast::ComptimeStmtBranchKind::Block, EmptyBlock, nullptr, nullptr, Span}, ast::ComptimeStmtElse{}, Span);
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        expect(TokenKind::KwIf);
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        const ast::ComptimeStmtBranch ThenBranch = parseComptimeStmtBranch();
        ast::ComptimeStmtElse ElseBranch;
        if (match(TokenKind::KwElse))
        {
            if (check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwIf))
            {
                ElseBranch.Kind = ast::ComptimeStmtElseKind::ComptimeIf;
                ElseBranch.ComptimeIf = parseComptimeIfStmt();
            }
            else if (check(TokenKind::KwIf))
            {
                ElseBranch.Kind = ast::ComptimeStmtElseKind::RuntimeIf;
                ElseBranch.RuntimeIf = parseIfStmt();
            }
            else
            {
                ElseBranch.Kind = ast::ComptimeStmtElseKind::Branch;
                ElseBranch.Branch = parseComptimeStmtBranch();
            }
        }
        return Ast.make<ast::ComptimeIfStmt>(Condition, ThenBranch, ElseBranch, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseWhileStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        ast::BlockStmt* Body = parseBlock();
        return Ast.make<ast::WhileStmt>(Condition, Body, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseDoWhileStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::BlockStmt* Body = parseBlock();
        expect(TokenKind::KwWhile);
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        expect(TokenKind::Semicolon);
        return Ast.make<ast::DoWhileStmt>(Body, Condition, spanFrom(StartLoc));
    }

    ast::ForHeader ParserImpl::parseForHeader(bool AllowRefBinding)
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (Cursor.hasTopLevelSemicolonBeforeRParen())
        {
            ast::ForClassicHeader Classic;
            if (check(TokenKind::KwVar) || check(TokenKind::KwConst))
            {
                Classic.InitDecl = parseVarDeclCore(ast::DeclSlotKind::Local, ast::DeclModifiers{}, false);
            }
            else if (!match(TokenKind::Semicolon))
            {
                Classic.InitStmts = parseSimpleStmtList();
                expect(TokenKind::Semicolon);
            }
            if (!check(TokenKind::Semicolon) && !check(TokenKind::RParen))
            {
                Classic.Condition = parseExpr();
            }
            expect(TokenKind::Semicolon);
            if (!check(TokenKind::RParen))
            {
                Classic.StepStmts = parseSimpleStmtList();
            }
            Classic.Span = spanFrom(StartLoc);
            return ast::ForHeader{false, ast::ForInHeader{}, Classic, Classic.Span};
        }
        ast::ForInHeader ForIn;
        const bool IsConstRef = check(TokenKind::KwConst) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwRef);
        const bool IsRef = check(TokenKind::KwRef);
        if (IsConstRef || IsRef)
        {
            const SourceLocation ModStart = peek().Span.getBegin();
            if (IsConstRef)
            {
                advance();
                advance();
                ForIn.RefModifier = ast::ParamModifierKind::ConstRef;
                ForIn.Mutability = ast::MutabilityKind::Const;
            }
            else
            {
                advance();
                ForIn.RefModifier = ast::ParamModifierKind::Ref;
                ForIn.Mutability = ast::MutabilityKind::Var;
            }
            if (!AllowRefBinding)
            {
                reportInvalidSyntax(spanFrom(ModStart), "for-in header", "'ref' and 'const ref' bindings are only allowed in statement-level 'comptime for'");
            }
            if (check(TokenKind::LParen))
            {
                const SourceLocation TupleStart = peek().Span.getBegin();
                ForIn.Target = parseTupleBinding();
                reportInvalidSyntax(spanFrom(TupleStart), "for-in header", "'ref' and 'const ref' for-in bindings require a single binding name and do not allow tuple destructuring");
            }
            else
            {
                const ast::BindingName Name = parseBindingName();
                ForIn.Target = Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, Name, {}, Name.Span});
            }
        }
        else
        {
            if (check(TokenKind::KwVar))
            {
                advance();
                ForIn.HasMutability = true;
                ForIn.Mutability = ast::MutabilityKind::Var;
            }
            else if (check(TokenKind::KwConst))
            {
                advance();
                ForIn.HasMutability = true;
                ForIn.Mutability = ast::MutabilityKind::Const;
            }
            ForIn.Target = parseBindingTarget();
        }
        if (match(TokenKind::Colon))
        {
            ForIn.Type = parseType();
        }
        expect(TokenKind::KwIn);
        ForIn.Iterable = parseExpr();
        ForIn.Span = spanFrom(StartLoc);
        return ast::ForHeader{true, ForIn, ast::ForClassicHeader{}, ForIn.Span};
    }

    ast::Stmt* ParserImpl::parseForStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        const ast::ForHeader Header = parseForHeader(false);
        expectClosing(TokenKind::RParen, OpenSpan);
        ast::BlockStmt* Body = parseBlock();
        return Ast.make<ast::ForStmt>(Header, Body, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseComptimeForStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        expect(TokenKind::KwFor);
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        const ast::ForHeader Header = parseForHeader(true);
        expectClosing(TokenKind::RParen, OpenSpan);
        const ast::ComptimeStmtBranch Body = parseComptimeStmtBranch();
        return Ast.make<ast::ComptimeForStmt>(Header, Body, spanFrom(StartLoc));
    }

    ast::MatchStmtArm ParserImpl::parseMatchStmtArm()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (isAtSpliceStart())
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            if (check(TokenKind::Semicolon))
            {
                auto* SpliceDeclNode = static_cast<ast::SpliceDecl*>(parseSpliceDeclFromSeed(ast::DeclSlotKind::Local, Splice));
                return ast::MatchStmtArm{true, SpliceDeclNode, nullptr, nullptr, nullptr, spanFrom(StartLoc)};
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
            ast::Stmt* Body = parseNonDeclStmt();
            return ast::MatchStmtArm{false, nullptr, Pat, Guard, Body, spanFrom(StartLoc)};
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
        ast::Stmt* Body = parseNonDeclStmt();
        return ast::MatchStmtArm{false, nullptr, Pat, Guard, Body, spanFrom(StartLoc)};
    }

    ast::Stmt* ParserImpl::parseMatchStmt()
    {
        RecursionScope Guard(*this, "match statement");
        if (!Guard)
        {
            return Ast.make<ast::ErrorStmt>(currentSpan());
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange ParenOpen = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Scrutinee = parseExpr();
        expectClosing(TokenKind::RParen, ParenOpen);
        const SourceRange BraceOpen = peek().Span;
        expect(TokenKind::LBrace);
        std::vector<ast::MatchStmtArm> Arms;
        while (!atEnd() && !check(TokenKind::RBrace))
        {
            const std::size_t Before = Cursor.progressStamp();
            Arms.push_back(parseMatchStmtArm());
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        expectClosing(TokenKind::RBrace, BraceOpen);
        return Ast.make<ast::MatchStmt>(Scrutinee, Ast.copySpan(Arms), spanFrom(StartLoc));
    }

    ast::ComptimeMatchStmtArm ParserImpl::parseComptimeMatchStmtArm()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        auto ParseArmBody = [&](ast::ComptimeMatchStmtBodyKind& OutBodyKind, ast::Stmt*& OutBody, ast::SpliceDecl*& OutBodySplice)
        {
            if (check(TokenKind::Dollar) && !Cursor.isPreparsedSplice(0) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::LBrace))
            {
                OutBodyKind = ast::ComptimeMatchStmtBodyKind::SpliceBlock;
                OutBody = parseSpliceBlock();
                OutBodySplice = nullptr;
                return;
            }
            if (isAtSpliceStart())
            {
                ast::SpliceExpr* Splice = parseSpliceExpr();
                if (check(TokenKind::Semicolon))
                {
                    OutBodyKind = ast::ComptimeMatchStmtBodyKind::SpliceDecl;
                    OutBody = nullptr;
                    OutBodySplice = static_cast<ast::SpliceDecl*>(parseSpliceDeclFromSeed(ast::DeclSlotKind::Local, Splice));
                    return;
                }
                ast::Expr* LeftExpr = parseLogicalOrExprFromPrimary(Splice);
                OutBodyKind = ast::ComptimeMatchStmtBodyKind::Stmt;
                OutBody = parseSimpleStmtFromExpr(LeftExpr, true);
                OutBodySplice = nullptr;
                return;
            }
            OutBodyKind = ast::ComptimeMatchStmtBodyKind::Stmt;
            OutBody = parseNonDeclStmt();
            OutBodySplice = nullptr;
        };
        if (isAtSpliceStart())
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            if (check(TokenKind::Semicolon))
            {
                auto* SpliceDeclNode = static_cast<ast::SpliceDecl*>(parseSpliceDeclFromSeed(ast::DeclSlotKind::Local, Splice));
                return ast::ComptimeMatchStmtArm{true, SpliceDeclNode, nullptr, nullptr, ast::ComptimeMatchStmtBodyKind::Stmt, nullptr, nullptr, spanFrom(StartLoc)};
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
            ast::ComptimeMatchStmtBodyKind BodyKind = ast::ComptimeMatchStmtBodyKind::Stmt;
            ast::Stmt* Body = nullptr;
            ast::SpliceDecl* BodySplice = nullptr;
            ParseArmBody(BodyKind, Body, BodySplice);
            return ast::ComptimeMatchStmtArm{false, nullptr, Pat, Guard, BodyKind, Body, BodySplice, spanFrom(StartLoc)};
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
        ast::ComptimeMatchStmtBodyKind BodyKind = ast::ComptimeMatchStmtBodyKind::Stmt;
        ast::Stmt* Body = nullptr;
        ast::SpliceDecl* BodySplice = nullptr;
        ParseArmBody(BodyKind, Body, BodySplice);
        return ast::ComptimeMatchStmtArm{false, nullptr, Pat, Guard, BodyKind, Body, BodySplice, spanFrom(StartLoc)};
    }

    ast::Stmt* ParserImpl::parseComptimeMatchStmt()
    {
        RecursionScope Guard(*this, "comptime match statement");
        if (!Guard)
        {
            return Ast.make<ast::ErrorStmt>(currentSpan());
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        expect(TokenKind::KwMatch);
        const SourceRange ParenOpen = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Scrutinee = parseExpr();
        expectClosing(TokenKind::RParen, ParenOpen);
        const SourceRange BraceOpen = peek().Span;
        expect(TokenKind::LBrace);
        std::vector<ast::ComptimeMatchStmtArm> Arms;
        while (!atEnd() && !check(TokenKind::RBrace))
        {
            const std::size_t Before = Cursor.progressStamp();
            Arms.push_back(parseComptimeMatchStmtArm());
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        expectClosing(TokenKind::RBrace, BraceOpen);
        return Ast.make<ast::ComptimeMatchStmt>(Scrutinee, Ast.copySpan(Arms), spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseReturnStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Expr* Value = nullptr;
        if (!check(TokenKind::Semicolon))
        {
            Value = parseExpr();
        }
        expect(TokenKind::Semicolon);
        return Ast.make<ast::ReturnStmt>(Value, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseBreakStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        core::Name Label = core::NAME_None;
        SourceRange LabelSpan;
        if (check(TokenKind::Identifier))
        {
            const Token LabelToken = advance();
            Label = internToken(LabelToken);
            LabelSpan = LabelToken.Span;
        }
        expect(TokenKind::Semicolon);
        return Ast.make<ast::BreakStmt>(Label, LabelSpan, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseContinueStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        core::Name Label = core::NAME_None;
        SourceRange LabelSpan;
        if (check(TokenKind::Identifier))
        {
            const Token LabelToken = advance();
            Label = internToken(LabelToken);
            LabelSpan = LabelToken.Span;
        }
        expect(TokenKind::Semicolon);
        return Ast.make<ast::ContinueStmt>(Label, LabelSpan, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseComptimeBreakStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        advance();
        core::Name Label = core::NAME_None;
        SourceRange LabelSpan;
        if (check(TokenKind::Identifier))
        {
            const Token LabelToken = advance();
            Label = internToken(LabelToken);
            LabelSpan = LabelToken.Span;
        }
        expect(TokenKind::Semicolon);
        return Ast.make<ast::ComptimeBreakStmt>(Label, LabelSpan, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseComptimeContinueStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        advance();
        core::Name Label = core::NAME_None;
        SourceRange LabelSpan;
        if (check(TokenKind::Identifier))
        {
            const Token LabelToken = advance();
            Label = internToken(LabelToken);
            LabelSpan = LabelToken.Span;
        }
        expect(TokenKind::Semicolon);
        return Ast.make<ast::ComptimeContinueStmt>(Label, LabelSpan, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseDeferStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Stmt* Body = check(TokenKind::LBrace) ? static_cast<ast::Stmt*>(parseBlock()) : parseSimpleStmt(true);
        return Ast.make<ast::DeferStmt>(Body, spanFrom(StartLoc));
    }

    ast::Stmt* ParserImpl::parseYieldStmt()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        ast::Expr* Value = nullptr;
        if (!check(TokenKind::Semicolon))
        {
            Value = parseExpr();
        }
        expect(TokenKind::Semicolon);
        return Ast.make<ast::YieldStmt>(Value, spanFrom(StartLoc));
    }
} // namespace ink::frontend::parser::detail
