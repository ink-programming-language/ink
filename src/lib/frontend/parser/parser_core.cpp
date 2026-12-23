#include "parser_internal.h"

#include <utility>

namespace ink::frontend::parser::detail
{
    ParserImpl::ParserImpl(FrontendContext& Context, ast::ASTContext& Ast, TokenCursor Cursor, core::SourceId Source)
        : Context(Context),
          Ast(Ast),
          Cursor(std::move(Cursor)),
          Source(Source),
          MaxRecursionDepth(Context.limits().ParserMaxRecursionDepth)
    {
    }

    ParsedCodeSlot ParserImpl::parseCodeSlot(ast::CodeSlotKind Slot)
    {
        ParsedCodeSlot Result;
        Result.Kind = Slot;
        switch (Slot)
        {
        case ast::CodeSlotKind::Expr:
            Result.Expression = parseExpr();
            break;
        case ast::CodeSlotKind::Stmt:
            {
                std::vector<ast::Stmt*> Items;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Items.push_back(parseStmt());
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.Statements = Ast.copySpan(Items);
                break;
            }
        case ast::CodeSlotKind::Decl:
            {
                std::vector<ast::Decl*> Items;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Items.push_back(parseTopLevelDecl());
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.Decls = Ast.copySpan(Items);
                break;
            }
        case ast::CodeSlotKind::TypeMember:
            {
                std::vector<ast::Decl*> Items;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Items.push_back(parseTypeMember());
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.Decls = Ast.copySpan(Items);
                break;
            }
        case ast::CodeSlotKind::InterfaceMember:
            {
                std::vector<ast::Decl*> Items;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Items.push_back(parseInterfaceMember());
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.Decls = Ast.copySpan(Items);
                break;
            }
        case ast::CodeSlotKind::Param:
            if (!atEnd())
            {
                Result.Params = parseParamList(true);
            }
            break;
        case ast::CodeSlotKind::TemplateParam:
            Result.TemplateParams = parseTemplateParamList(true);
            break;
        case ast::CodeSlotKind::Type:
            Result.Type = parseType();
            break;
        case ast::CodeSlotKind::Base:
            Result.BaseItems = parseBaseItemList(true, false);
            break;
        }
        if (!atEnd())
        {
            reportUnexpected(std::string(ast::codeSlotKindName(Slot)));
        }
        Result.Succeeded = !HasError;
        return Result;
    }

    bool ParserImpl::isAtFuncModifierSequence(std::size_t Offset) const noexcept
    {
        std::size_t Scan = Offset;
        bool SawModifier = false;
        while (checkAt(Scan, TokenKind::KwComptime) || checkAt(Scan, TokenKind::KwAsync) || checkAt(Scan, TokenKind::KwGenerator))
        {
            SawModifier = true;
            ++Scan;
        }
        return SawModifier && checkAt(Scan, TokenKind::KwFunc);
    }

    bool ParserImpl::isAtLambdaModifierSequence(std::size_t Offset) const noexcept
    {
        std::size_t Scan = Offset;
        bool SawModifier = false;
        while (checkAt(Scan, TokenKind::KwComptime) || checkAt(Scan, TokenKind::KwAsync))
        {
            SawModifier = true;
            ++Scan;
        }
        return SawModifier && checkAt(Scan, TokenKind::KwLambda);
    }

    bool ParserImpl::isAtInvalidGeneratorLambdaSequence(std::size_t Offset) const noexcept
    {
        std::size_t Scan = Offset;
        bool SawGenerator = false;
        while (checkAt(Scan, TokenKind::KwComptime) || checkAt(Scan, TokenKind::KwAsync) || checkAt(Scan, TokenKind::KwGenerator))
        {
            if (checkAt(Scan, TokenKind::KwGenerator))
            {
                SawGenerator = true;
            }
            ++Scan;
        }
        return SawGenerator && checkAt(Scan, TokenKind::KwLambda);
    }

    bool ParserImpl::expect(TokenKind Kind)
    {
        if (check(Kind))
        {
            advance();
            return true;
        }
        reportExpected(describeTokenKind(Kind));
        return false;
    }

    bool ParserImpl::expectClosing(TokenKind ClosingKind, SourceRange OpeningSpan)
    {
        if (check(ClosingKind))
        {
            advance();
            return true;
        }
        reportUnclosed(OpeningSpan, describeTokenKind(ClosingKind));
        return false;
    }

    core::Name ParserImpl::internToken(const Token& IdentifierToken)
    {
        if (std::holds_alternative<tokenizer::IdentifierInfo>(IdentifierToken.Payload))
        {
            return Ast.internName(std::get<tokenizer::IdentifierInfo>(IdentifierToken.Payload).Name);
        }
        return core::NAME_None;
    }

    std::string ParserImpl::describeTokenKind(TokenKind Kind)
    {
        if (Kind == TokenKind::EndOfFile)
        {
            return "end of file";
        }
        const std::string_view Spelling = tokenizer::tokenSpelling(Kind);
        if (!Spelling.empty())
        {
            return "'" + std::string(Spelling) + "'";
        }
        return tokenizer::tokenKindName(Kind);
    }

    std::string ParserImpl::describeToken(const Token& Entry) const
    {
        return describeTokenKind(Entry.Kind);
    }

    SourceRange ParserImpl::spanFrom(SourceLocation Start) const noexcept
    {
        const SourceLocation End = previous().Span.isValid() ? previous().Span.getEnd() : Start;
        if (Start.isValid() && End.isValid() && Start <= End)
        {
            return SourceRange(Start, End);
        }
        return SourceRange(Start);
    }

    void ParserImpl::reportExpected(std::string Expected)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserExpectedToken>(Source, peek().Span, std::move(Expected), describeToken(peek()));
    }

    void ParserImpl::reportUnexpected(std::string ContextName)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserUnexpectedToken>(Source, peek().Span, describeToken(peek()), std::move(ContextName));
    }

    void ParserImpl::reportInvalidSyntax(SourceRange Span, std::string ContextName, std::string Description)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserInvalidSyntax>(Source, Span, std::move(ContextName), std::move(Description));
    }

    void ParserImpl::reportInvalidModifier(SourceRange Span, std::string ContextName, std::string Description)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserInvalidModifier>(Source, Span, std::move(ContextName), std::move(Description));
    }

    void ParserImpl::reportAdjacency(SourceRange Span, std::string Description)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserAdjacencyRequired>(Source, Span, std::move(Description));
    }

    void ParserImpl::reportNestingLimit(std::string ContextName)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserNestingLimitExceeded>(Source, peek().Span, std::move(ContextName));
    }

    void ParserImpl::reportUnclosed(SourceRange OpeningSpan, std::string Expected)
    {
        HasError = true;
        auto Builder = core::makeDiagnosticBuilder<DiagnosticKind::ParserUnclosedDelimiter>(peek().Span, std::move(Expected));
        if (OpeningSpan.isValid())
        {
            Builder.related(DiagnosticRelatedKind::UnmatchedOpeningDelimiter, OpeningSpan);
        }
        core::Diagnostic Entry = std::move(Builder).build();
        Entry.Source = Source;
        Context.diagnosticEngine().report(Entry);
    }

    void ParserImpl::synchronizeToSlotBoundary(ast::DeclSlotKind Slot)
    {
        if (Slot == ast::DeclSlotKind::Local)
        {
            synchronizeToStmtBoundary();
            return;
        }
        synchronizeToDeclBoundary();
    }

    void ParserImpl::synchronizeToDeclBoundary()
    {
        while (!atEnd())
        {
            if (check(TokenKind::Semicolon))
            {
                advance();
                return;
            }
            const CursorItem Item = peekItem(0);
            if (!Item.isToken())
            {
                advance();
                continue;
            }
            switch (Item.TokenKindValue)
            {
            case TokenKind::RBrace:
            case TokenKind::KwImport:
            case TokenKind::KwFrom:
            case TokenKind::KwTemplate:
            case TokenKind::KwPublic:
            case TokenKind::KwPrivate:
            case TokenKind::KwStatic:
            case TokenKind::KwComptime:
            case TokenKind::KwAsync:
            case TokenKind::KwGenerator:
            case TokenKind::KwVar:
            case TokenKind::KwConst:
            case TokenKind::KwFunc:
            case TokenKind::KwStruct:
            case TokenKind::KwClass:
            case TokenKind::KwUnion:
            case TokenKind::KwEnum:
            case TokenKind::KwInterface:
            case TokenKind::KwUsing:
            case TokenKind::KwExtend:
            case TokenKind::KwAttribute:
            case TokenKind::KwDecorator:
            case TokenKind::KwCase:
            case TokenKind::At:
            case TokenKind::Hash:
                return;
            default:
                advance();
                break;
            }
        }
    }

    void ParserImpl::synchronizeToStmtBoundary()
    {
        while (!atEnd())
        {
            if (check(TokenKind::Semicolon))
            {
                advance();
                return;
            }
            const CursorItem Item = peekItem(0);
            if (!Item.isToken())
            {
                advance();
                continue;
            }
            switch (Item.TokenKindValue)
            {
            case TokenKind::LBrace:
            case TokenKind::RBrace:
            case TokenKind::KwVar:
            case TokenKind::KwConst:
            case TokenKind::KwFunc:
            case TokenKind::KwStruct:
            case TokenKind::KwClass:
            case TokenKind::KwUnion:
            case TokenKind::KwEnum:
            case TokenKind::KwInterface:
            case TokenKind::KwUsing:
            case TokenKind::KwTemplate:
            case TokenKind::KwComptime:
            case TokenKind::KwAsync:
            case TokenKind::KwGenerator:
            case TokenKind::KwAwait:
            case TokenKind::KwIf:
            case TokenKind::KwSwitch:
            case TokenKind::KwWhile:
            case TokenKind::KwDo:
            case TokenKind::KwFor:
            case TokenKind::KwReturn:
            case TokenKind::KwBreak:
            case TokenKind::KwContinue:
            case TokenKind::KwDefer:
            case TokenKind::KwYield:
            case TokenKind::At:
            case TokenKind::Hash:
                return;
            default:
                advance();
                break;
            }
        }
    }

    bool ParserImpl::enterRecursion(std::string_view ContextName)
    {
        if (RecursionDepth >= MaxRecursionDepth)
        {
            reportNestingLimit(std::string(ContextName));
            return false;
        }
        ++RecursionDepth;
        return true;
    }

    void ParserImpl::leaveRecursion() noexcept
    {
        if (RecursionDepth > 0)
        {
            --RecursionDepth;
        }
    }

    ast::DeclName ParserImpl::parseDeclName(TokenIntroducer* OutIntroducer)
    {
        if (check(TokenKind::Identifier))
        {
            const Token Ident = advance();
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = introducerFromToken(Ident);
            }
            return ast::DeclName::makeIdentifier(internToken(Ident), Ident.Span);
        }
        if (isAtDynamicIdent(0) || (check(TokenKind::Dollar) && checkAt(1, TokenKind::Hash)))
        {
            ast::DynamicIdentExpr* Dyn = parseDynamicIdentExpr(OutIntroducer);
            return ast::DeclName::makeDynamicIdent(Dyn, Dyn->getSourceRange());
        }
        reportExpected("identifier or dynamic identifier '$#(expr)'");
        if (OutIntroducer != nullptr)
        {
            *OutIntroducer = TokenIntroducer{Source, currentSpan(), Token::InvalidPrePruneOrdinal};
        }
        return ast::DeclName::makeIdentifier(core::NAME_None, currentSpan());
    }

    ast::BindingName ParserImpl::parseBindingName(TokenIntroducer* OutIntroducer)
    {
        if (check(TokenKind::Underscore))
        {
            const Token Tok = advance();
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = introducerFromToken(Tok);
            }
            return ast::BindingName::makeDiscard(Tok.Span);
        }
        return ast::BindingName::fromDeclName(parseDeclName(OutIntroducer));
    }

    ast::BindingTarget* ParserImpl::parseBindingTarget()
    {
        RecursionScope Guard(*this, "binding target");
        if (!Guard)
        {
            return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, ast::BindingName::makeDiscard(currentSpan()), {}, Source, currentSpan(), Token::InvalidPrePruneOrdinal, currentSpan()});
        }
        if (check(TokenKind::LParen))
        {
            return parseTupleBinding();
        }
        TokenIntroducer Intro;
        const ast::BindingName Name = parseBindingName(&Intro);
        return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, Name, {}, Intro.Source, Intro.Span, Intro.Ordinal, Name.Span});
    }

    ast::BindingTarget* ParserImpl::parseTupleBinding()
    {
        RecursionScope Guard(*this, "tuple binding");
        if (!Guard)
        {
            return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Tuple, {}, {}, Source, currentSpan(), Token::InvalidPrePruneOrdinal, currentSpan()});
        }
        const Token OpenToken = advance();
        const TokenIntroducer OpenIntro = introducerFromToken(OpenToken);
        const SourceRange OpenSpan = OpenToken.Span;
        if (match(TokenKind::RParen))
        {
            return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Tuple, {}, {}, OpenIntro.Source, OpenIntro.Span, OpenIntro.Ordinal, spanFrom(OpenSpan.getBegin())});
        }

        auto parseRestOrTarget = [this]() -> ast::TupleBindingItem
        {
            const SourceLocation ItemStart = peek().Span.getBegin();
            ast::TupleBindingItem Result;
            if (check(TokenKind::Ellipsis))
            {
                const Token EllipsisToken = advance();
                const TokenIntroducer Intro = introducerFromToken(EllipsisToken);
                Result = ast::TupleBindingItem{true, false, {}, nullptr, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(ItemStart)};
            }
            else
            {
                const std::optional<CursorItem> AfterName = peekAfterDeclName(0);
                if (AfterName.has_value() && AfterName->isToken(TokenKind::Ellipsis))
                {
                    TokenIntroducer Intro;
                    const ast::DeclName RestName = parseDeclName(&Intro);
                    expect(TokenKind::Ellipsis);
                    Result = ast::TupleBindingItem{true, true, RestName, nullptr, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(ItemStart)};
                }
                else
                {
                    ast::BindingTarget* SubTarget = parseBindingTarget();
                    Result = ast::TupleBindingItem{false, false, {}, SubTarget, SubTarget->IntroducerSource, SubTarget->IntroducerSpan, SubTarget->DeclarationTokenOrdinal, SubTarget->Span};
                }
            }
            if (match(TokenKind::Colon))
            {
                const SourceRange ColonSpan = previous().Span;
                ast::TypeNode* IgnoredType = parseType();
                reportInvalidSyntax(SourceRange(ColonSpan.getBegin(), IgnoredType->getSourceRange().getEnd()), "tuple binding", "type annotations apply to the whole tuple binding, not individual elements");
            }
            return Result;
        };

        std::vector<ast::TupleBindingItem> Items;
        const ast::TupleBindingItem First = parseRestOrTarget();
        Items.push_back(First);
        if (!First.IsRest)
        {
            if (!match(TokenKind::Comma))
            {
                reportInvalidSyntax(spanFrom(OpenSpan.getBegin()), "tuple binding", "single-element tuple binding requires a trailing ',' or '...'");
                expectClosing(TokenKind::RParen, OpenSpan);
                return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Tuple, {}, Ast.copySpan(Items), OpenIntro.Source, OpenIntro.Span, OpenIntro.Ordinal, spanFrom(OpenSpan.getBegin())});
            }
            if (!check(TokenKind::RParen))
            {
                while (!atEnd() && !check(TokenKind::RParen))
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Items.push_back(parseRestOrTarget());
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
        else
        {
            while (match(TokenKind::Comma))
            {
                if (check(TokenKind::RParen))
                {
                    break;
                }
                const std::size_t Before = Cursor.progressStamp();
                Items.push_back(parseRestOrTarget());
                if (Cursor.progressStamp() == Before)
                {
                    advance();
                }
            }
        }
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Tuple, {}, Ast.copySpan(Items), OpenIntro.Source, OpenIntro.Span, OpenIntro.Ordinal, spanFrom(OpenSpan.getBegin())});
    }

    ast::MetaPath ParserImpl::parseMetaPath()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        std::vector<ast::DeclName> Segments;
        Segments.push_back(parseDeclName());
        while (match(TokenKind::Dot))
        {
            Segments.push_back(parseDeclName());
        }
        bool HasGenericArgs = false;
        std::span<const ast::GenericArg> GenericArgs;
        if (check(TokenKind::LBracket))
        {
            HasGenericArgs = true;
            GenericArgs = parseGenericArgs();
        }
        return ast::MetaPath{Ast.copySpan(Segments), HasGenericArgs, GenericArgs, spanFrom(StartLoc)};
    }

    std::span<const ast::Attribute> ParserImpl::parseAttributes()
    {
        std::vector<ast::Attribute> Result;
        while (check(TokenKind::Hash))
        {
            const Token HashToken = advance();
            if (!check(TokenKind::LBracket))
            {
                reportExpected(describeTokenKind(TokenKind::LBracket));
                break;
            }
            const SourceRange OpenSpan = advance().Span;
            std::vector<ast::AttrItem> Items;
            while (!atEnd() && !check(TokenKind::RBracket))
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ItemStart = peek().Span.getBegin();
                const ast::MetaPath Path = parseMetaPath();
                bool HasArgs = false;
                std::span<const ast::Argument> Args;
                if (check(TokenKind::LParen))
                {
                    HasArgs = true;
                    Args = parseArgumentList();
                }
                Items.push_back(ast::AttrItem{Path, HasArgs, Args, spanFrom(ItemStart)});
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
            Result.push_back(ast::Attribute{Ast.copySpan(Items), spanFrom(HashToken.Span.getBegin())});
        }
        return Ast.copySpan(Result);
    }

    std::span<const ast::Decorator> ParserImpl::parseDecorators()
    {
        std::vector<ast::Decorator> Result;
        while (check(TokenKind::At))
        {
            const Token AtToken = advance();
            const ast::MetaPath Path = parseMetaPath();
            bool HasArgs = false;
            std::span<const ast::Argument> Args;
            if (check(TokenKind::LParen))
            {
                HasArgs = true;
                Args = parseArgumentList();
            }
            Result.push_back(ast::Decorator{Path, HasArgs, Args, AtToken.PrePruneOrdinal, spanFrom(AtToken.Span.getBegin())});
        }
        return Ast.copySpan(Result);
    }

    std::span<const ast::TemplateParam> ParserImpl::parseTemplateParamList(bool AllowEmpty)
    {
        std::vector<ast::TemplateParam> Params;
        if (AllowEmpty && (atEnd() || check(TokenKind::RBracket)))
        {
            return {};
        }
        while (!atEnd() && !check(TokenKind::RBracket))
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation ParamStart = peek().Span.getBegin();
            ast::TemplateParam Param;
            if (isAtSpliceExpr(0) || (check(TokenKind::Dollar) && checkAt(1, TokenKind::LParen)))
            {
                TokenIntroducer SpliceIntro;
                ast::SpliceExpr* Splice = parseSpliceExpr(&SpliceIntro);
                Param.IsSplice = true;
                Param.Splice = Splice;
                Param.IntroducerSource = SpliceIntro.Source;
                Param.IntroducerSpan = SpliceIntro.Span;
                Param.DeclarationTokenOrdinal = SpliceIntro.Ordinal;
                if (check(TokenKind::Ellipsis))
                {
                    const Token EllipsisToken = advance();
                    Param.IsSplicePackExpansion = true;
                    Param.KeywordTokenOrdinal = EllipsisToken.PrePruneOrdinal;
                }
            }
            else
            {
                TokenIntroducer Intro;
                Param.Name = parseDeclName(&Intro);
                Param.IntroducerSource = Intro.Source;
                Param.IntroducerSpan = Intro.Span;
                Param.DeclarationTokenOrdinal = Intro.Ordinal;
                expect(TokenKind::Colon);
                Param.Type = parseType();
                if (check(TokenKind::Ellipsis))
                {
                    const Token EllipsisToken = advance();
                    Param.IsPack = true;
                    Param.KeywordTokenOrdinal = EllipsisToken.PrePruneOrdinal;
                    if (match(TokenKind::Assign))
                    {
                        reportInvalidSyntax(previous().Span, "template parameter", "template parameter pack cannot have a default value");
                        Param.DefaultValue = parseExpr();
                    }
                }
                else if (match(TokenKind::Assign))
                {
                    Param.DefaultValue = parseExpr();
                }
            }
            Param.Span = spanFrom(ParamStart);
            Params.push_back(Param);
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
        return Ast.copySpan(Params);
    }

    ast::TemplateHeader* ParserImpl::parseTemplateHeader()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange BracketOpen = peek().Span;
        if (!expect(TokenKind::LBracket))
        {
            return Ast.make<ast::TemplateHeader>(ast::TemplateHeader{{}, nullptr, spanFrom(StartLoc)});
        }
        const std::span<const ast::TemplateParam> Params = parseTemplateParamList(false);
        if (Params.empty())
        {
            reportInvalidSyntax(spanFrom(BracketOpen.getBegin()), "template header", "template parameter list cannot be empty");
        }
        expectClosing(TokenKind::RBracket, BracketOpen);
        ast::WhereClause* Where = nullptr;
        if (check(TokenKind::KwWhere))
        {
            Where = parseWhereClause();
        }
        return Ast.make<ast::TemplateHeader>(ast::TemplateHeader{Params, Where, spanFrom(StartLoc)});
    }

    ast::WhereClause* ParserImpl::parseWhereClause()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        if (!expect(TokenKind::LParen))
        {
            return Ast.make<ast::WhereClause>(ast::WhereClause{{}, spanFrom(StartLoc)});
        }
        std::vector<ast::WhereItem> Items;
        while (!atEnd() && !check(TokenKind::RParen))
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation ItemStart = peek().Span.getBegin();
            ast::Expr* Predicate = parseExpr();
            bool IsPack = false;
            core::SourceId PackSource;
            SourceRange PackSpan;
            std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
            if (check(TokenKind::Ellipsis))
            {
                const Token EllipsisToken = advance();
                IsPack = true;
                PackSource = Source;
                PackSpan = EllipsisToken.Span;
                PackOrdinal = EllipsisToken.PrePruneOrdinal;
            }
            Items.push_back(ast::WhereItem{Predicate, IsPack, PackSource, PackSpan, PackOrdinal, spanFrom(ItemStart)});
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
        if (Items.empty())
        {
            reportInvalidSyntax(spanFrom(OpenSpan.getBegin()), "where clause", "where clause requires at least one predicate");
        }
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::WhereClause>(ast::WhereClause{Ast.copySpan(Items), spanFrom(StartLoc)});
    }

    std::span<const ast::Argument> ParserImpl::parseArgumentList()
    {
        const SourceRange OpenSpan = peek().Span;
        if (!expect(TokenKind::LParen))
        {
            return {};
        }
        std::vector<ast::Argument> Args;
        bool SeenNamed = false;
        while (!atEnd() && !check(TokenKind::RParen))
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation ArgStart = peek().Span.getBegin();
            ast::Argument Arg;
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
                    reportInvalidSyntax(spanFrom(ArgStart), "argument list", "positional argument cannot follow named argument");
                }
            }
            Arg.Span = spanFrom(ArgStart);
            Args.push_back(Arg);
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
        return Ast.copySpan(Args);
    }

    ast::RefModifierKind ParserImpl::parseOptionalRefModifier()
    {
        if (!check(TokenKind::Amp))
        {
            return ast::RefModifierKind::None;
        }
        advance();
        if (match(TokenKind::KwConst))
        {
            return ast::RefModifierKind::ConstRef;
        }
        return ast::RefModifierKind::Ref;
    }

    ast::ParamList ParserImpl::parseParamList(bool AllowCVariadic)
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        std::vector<ast::Param> Params;
        bool HasCVariadic = false;
        SourceRange VariadicSpan;
        while (!atEnd() && !check(TokenKind::RParen))
        {
            const std::size_t Before = Cursor.progressStamp();
            if (check(TokenKind::Ellipsis))
            {
                const Token EllipsisToken = advance();
                if (Params.empty())
                {
                    reportInvalidSyntax(EllipsisToken.Span, "parameter list", "C variadic '...' requires at least one preceding parameter");
                }
                else if (!AllowCVariadic)
                {
                    reportInvalidSyntax(EllipsisToken.Span, "parameter list", "C variadic '...' is only allowed in top-level function declarations");
                }
                HasCVariadic = true;
                VariadicSpan = EllipsisToken.Span;
                match(TokenKind::Comma);
                break;
            }
            const SourceLocation ParamStart = peek().Span.getBegin();
            ast::Param Entry;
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
                    const Token EllipsisToken = advance();
                    Entry.IsSplicePackExpansion = true;
                    Entry.KeywordTokenOrdinal = EllipsisToken.PrePruneOrdinal;
                }
            }
            else
            {
                if (match(TokenKind::KwForward))
                {
                    Entry.IsForward = true;
                }
                TokenIntroducer Intro;
                Entry.Name = parseBindingName(&Intro);
                Entry.IntroducerSource = Intro.Source;
                Entry.IntroducerSpan = Intro.Span;
                Entry.DeclarationTokenOrdinal = Intro.Ordinal;
                expect(TokenKind::Colon);
                Entry.Type = parseType();
                if (check(TokenKind::Ellipsis))
                {
                    const Token EllipsisToken = advance();
                    Entry.IsPack = true;
                    Entry.KeywordTokenOrdinal = EllipsisToken.PrePruneOrdinal;
                    if (match(TokenKind::Assign))
                    {
                        reportInvalidSyntax(previous().Span, "parameter", "parameter pack cannot have a default value");
                        Entry.DefaultValue = parseExpr();
                    }
                }
                else if (match(TokenKind::Assign))
                {
                    if (Entry.IsForward)
                    {
                        reportInvalidSyntax(previous().Span, "parameter", "'forward' parameter cannot have a default value");
                    }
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
        return ast::ParamList{Ast.copySpan(Params), HasCVariadic, VariadicSpan, spanFrom(StartLoc)};
    }

    ast::BaseType ParserImpl::parseBaseType()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        ast::TypeNode* BaseNode = parseType();
        bool IsPack = false;
        std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
        if (check(TokenKind::Ellipsis))
        {
            const Token EllipsisToken = advance();
            IsPack = true;
            PackOrdinal = EllipsisToken.PrePruneOrdinal;
        }
        return ast::BaseType{BaseNode, IsPack, PackOrdinal, spanFrom(StartLoc)};
    }

    ast::ComptimeBaseBranch ParserImpl::parseComptimeBaseBranch()
    {
        if (isAtSpliceBlockStart(0))
        {
            const Token DollarToken = advance();
            if (!TokenCursor::areAdjacent(DollarToken, peek()))
            {
                reportAdjacency(SourceRange(DollarToken.Span.getBegin(), peek().Span.getEnd()), "'$' and '{' must be adjacent in comptime base splice branch");
            }
            const SourceRange BraceOpen = advance().Span;
            const SourceRange GroupOpen(DollarToken.Span.getBegin(), BraceOpen.getEnd());
            const std::span<const ast::BaseItem> Items = parseBaseItemList(true, true);
            expectClosing(TokenKind::RBrace, GroupOpen);
            return ast::ComptimeBaseBranch{true, {}, Items, spanFrom(DollarToken.Span.getBegin())};
        }
        const ast::BaseType Single = parseBaseType();
        return ast::ComptimeBaseBranch{false, Single, {}, Single.Span};
    }

    ast::ComptimeBaseIf* ParserImpl::parseComptimeBaseIf()
    {
        RecursionScope Guard(*this, "comptime if base clause");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::ComptimeBaseIf>(ast::ComptimeBaseIf{Ast.make<ast::ErrorExpr>(Span), {}, {}, false, {}, Span});
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        expect(TokenKind::KwIf);
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        const ast::ComptimeBaseBranch ThenBranch = parseComptimeBaseBranch();
        std::vector<ast::ComptimeBaseElifBranch> ElifBranches;
        while (check(TokenKind::KwElif))
        {
            const SourceLocation ElifStart = advance().Span.getBegin();
            const SourceRange ElifOpen = peek().Span;
            expect(TokenKind::LParen);
            ast::Expr* ElifCond = parseExpr();
            expectClosing(TokenKind::RParen, ElifOpen);
            const ast::ComptimeBaseBranch ElifBody = parseComptimeBaseBranch();
            ElifBranches.push_back(ast::ComptimeBaseElifBranch{ElifCond, ElifBody, spanFrom(ElifStart)});
        }
        bool HasElse = false;
        ast::ComptimeBaseBranch ElseBranch;
        if (match(TokenKind::KwElse))
        {
            HasElse = true;
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwIf))
            {
                reportInvalidSyntax(peek().Span, "comptime if base clause", "use 'elif' instead of 'else comptime if'");
                const ast::ComptimeBaseIf* Recovered = parseComptimeBaseIf();
                const ast::BaseItem RecoveredItem{ast::BaseItemKind::ComptimeIf, {}, const_cast<ast::ComptimeBaseIf*>(Recovered), Recovered->Span};
                ElseBranch = ast::ComptimeBaseBranch{true, {}, Ast.copySpan(std::span<const ast::BaseItem>(&RecoveredItem, 1)), Recovered->Span};
            }
            else if (check(TokenKind::KwIf))
            {
                reportInvalidSyntax(peek().Span, "comptime if base clause", "use 'elif' instead of 'else if'");
                ElseBranch = parseComptimeBaseBranch();
            }
            else
            {
                ElseBranch = parseComptimeBaseBranch();
            }
        }
        return Ast.make<ast::ComptimeBaseIf>(ast::ComptimeBaseIf{Condition, ThenBranch, Ast.copySpan(ElifBranches), HasElse, ElseBranch, spanFrom(StartLoc)});
    }

    ast::BaseItem ParserImpl::parseBaseItem()
    {
        if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwIf))
        {
            ast::ComptimeBaseIf* CondBase = parseComptimeBaseIf();
            return ast::BaseItem{ast::BaseItemKind::ComptimeIf, {}, CondBase, CondBase->Span};
        }
        const ast::BaseType Base = parseBaseType();
        return ast::BaseItem{ast::BaseItemKind::BaseType, Base, nullptr, Base.Span};
    }

    std::span<const ast::BaseItem> ParserImpl::parseBaseItemList(bool AllowEmpty, bool StopAtRBrace)
    {
        auto atListEnd = [this, StopAtRBrace]() noexcept -> bool
        {
            if (atEnd())
            {
                return true;
            }
            if (StopAtRBrace)
            {
                return check(TokenKind::RBrace);
            }
            return check(TokenKind::LBrace) || check(TokenKind::Semicolon);
        };
        if (AllowEmpty && atListEnd())
        {
            return {};
        }
        std::vector<ast::BaseItem> Items;
        while (!atListEnd())
        {
            const std::size_t Before = Cursor.progressStamp();
            Items.push_back(parseBaseItem());
            if (!match(TokenKind::Comma))
            {
                break;
            }
            if (atListEnd())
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

    std::span<const ast::BaseItem> ParserImpl::parseBaseClause()
    {
        const SourceLocation ColonStart = advance().Span.getBegin();
        const std::span<const ast::BaseItem> Items = parseBaseItemList(false, false);
        if (Items.empty())
        {
            reportInvalidSyntax(spanFrom(ColonStart), "base clause", "base clause requires at least one base item");
        }
        return Items;
    }

    std::span<const ast::MetaOption> ParserImpl::parseMetaOptionList()
    {
        std::vector<ast::MetaOption> Options;
        while (!atEnd() && !check(TokenKind::RBracket))
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation OptStart = peek().Span.getBegin();
            core::Name Key = core::NAME_None;
            SourceRange KeySpan = currentSpan();
            if (check(TokenKind::Identifier))
            {
                const Token KeyToken = advance();
                Key = internToken(KeyToken);
                KeySpan = KeyToken.Span;
            }
            else
            {
                reportExpected("meta option identifier");
            }
            expect(TokenKind::Assign);
            ast::Expr* Value = parseExpr();
            Options.push_back(ast::MetaOption{Key, KeySpan, Value, spanFrom(OptStart)});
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
        return Ast.copySpan(Options);
    }
} // namespace ink::frontend::parser::detail

namespace ink::frontend::parser
{
    namespace
    {
        const tokenizer::Token* findDirectiveToken(std::span<const tokenizer::Token> Tokens) noexcept
        {
            for (const tokenizer::Token& Entry : Tokens)
            {
                if (tokenizer::isDirective(Entry.Kind))
                {
                    return &Entry;
                }
            }
            return nullptr;
        }

        const ast::QuoteRawToken* findDirectiveInQuoteTokens(std::span<const ast::QuoteToken> Tokens) noexcept
        {
            for (const ast::QuoteToken& Item : Tokens)
            {
                if (Item.Kind == ast::QuoteTokenKind::RawToken)
                {
                    if (tokenizer::isDirective(Item.Raw.Kind))
                    {
                        return &Item.Raw;
                    }
                }
                else if (const ast::QuoteRawToken* Nested = findDirectiveInQuoteTokens(Item.Children))
                {
                    return Nested;
                }
            }
            return nullptr;
        }
    } // namespace

    Parser::Parser(FrontendContext& Context)
        : Context(Context)
    {
    }

    ParsedUnit Parser::parse(const preprocessor::PreprocessedBuffer& Input) const
    {
        ParsedUnit Result;
        if (!Input.succeeded() || Input.tokens().empty() || !Input.isRegisteredWith(Context.sourceManager()))
        {
            return Result;
        }
        Result.Source = Input.sourceId();
        Result.SourceBuffer = Context.sourceManager().findSource(Input.sourceId());
        if (Result.SourceBuffer == nullptr)
        {
            return Result;
        }
        if (const tokenizer::Token* Directive = findDirectiveToken(Input.tokens()))
        {
            Context.diagnosticEngine().report<core::DiagnosticKind::ParserUnexpectedToken>(Result.Source, Directive->Span, detail::ParserImpl::describeTokenKind(Directive->Kind), "translation unit (unpreprocessed directive)");
            return Result;
        }
        TokenCursor Cursor(Input.tokens(), Input.source());
        detail::ParserImpl Impl(Context, Result.Context, std::move(Cursor), Result.Source);
        Result.Root = Impl.parseTranslationUnit();
        Result.Succeeded = Impl.succeeded();
        return Result;
    }

    ParsedCodeSlot Parser::parseCodeSlot(ast::ASTContext& AstContext, ast::CodeSlotKind Slot, std::span<const ast::QuoteToken> Tokens, core::SourceId Source, core::SourceRange ContainerSpan) const
    {
        if (const ast::QuoteRawToken* Directive = findDirectiveInQuoteTokens(Tokens))
        {
            Context.diagnosticEngine().report<core::DiagnosticKind::ParserUnexpectedToken>(Source, Directive->Span, detail::ParserImpl::describeTokenKind(Directive->Kind), "code slot (unpreprocessed directive)");
            ParsedCodeSlot Result;
            Result.Kind = Slot;
            return Result;
        }
        const std::uint32_t SubstitutionOwner = AstContext.allocateQuoteSubstitutionOwner();
        TokenCursor Cursor = TokenCursor::fromQuoteTokens(Tokens, ContainerSpan, SubstitutionOwner);
        detail::ParserImpl Impl(Context, AstContext, std::move(Cursor), Source);
        ParsedCodeSlot Result = Impl.parseCodeSlot(Slot);
        Result.SubstitutionOwner = SubstitutionOwner;
        return Result;
    }

    ParsedUnit parse(FrontendContext& Context, const preprocessor::PreprocessedBuffer& Input)
    {
        return Parser(Context).parse(Input);
    }

    ParsedCodeSlot parseCodeSlot(FrontendContext& Context, ast::ASTContext& AstContext, ast::CodeSlotKind Slot, std::span<const ast::QuoteToken> Tokens, core::SourceId Source, core::SourceRange ContainerSpan)
    {
        return Parser(Context).parseCodeSlot(AstContext, Slot, Tokens, Source, ContainerSpan);
    }
} // namespace ink::frontend::parser
