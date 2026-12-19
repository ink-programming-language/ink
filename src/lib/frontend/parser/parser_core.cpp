#include "parser_internal.h"

#include <utility>

namespace ink::frontend::parser::detail
{
    ParserImpl::ParserImpl(FrontendContext& Context, ast::ASTContext& Ast, TokenCursor Cursor, core::SourceId Source)
        : Context(Context),
          Ast(Ast),
          Cursor(std::move(Cursor)),
          Source(Source),
          MaxRecursionDepth(core::ConfigManager::getSize<core::ConfigKind::ParserMaxRecursionDepth>())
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
                Result.Params = parseParamList();
            }
            break;
        case ast::CodeSlotKind::MatchStmtArm:
            {
                std::vector<ast::MatchStmtArm> Arms;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Arms.push_back(parseMatchStmtArm());
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.MatchStmtArms = Ast.copySpan(Arms);
                break;
            }
        case ast::CodeSlotKind::ComptimeMatchStmtArm:
            {
                std::vector<ast::ComptimeMatchStmtArm> Arms;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Arms.push_back(parseComptimeMatchStmtArm());
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.ComptimeMatchStmtArms = Ast.copySpan(Arms);
                break;
            }
        case ast::CodeSlotKind::MatchExprArm:
            Result.MatchExprArms = parseMatchExprArmList(true);
            break;
        case ast::CodeSlotKind::DeclMatchArm:
            {
                std::vector<ast::ComptimeDeclMatchArm> Arms;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Arms.push_back(parseComptimeDeclMatchArm(ast::DeclSlotKind::TopLevel));
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.ComptimeDeclMatchArms = Ast.copySpan(Arms);
                break;
            }
        case ast::CodeSlotKind::TypeMemberMatchArm:
            {
                std::vector<ast::ComptimeDeclMatchArm> Arms;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Arms.push_back(parseComptimeDeclMatchArm(ast::DeclSlotKind::TypeMember));
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.ComptimeDeclMatchArms = Ast.copySpan(Arms);
                break;
            }
        case ast::CodeSlotKind::InterfaceMatchArm:
            {
                std::vector<ast::ComptimeDeclMatchArm> Arms;
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    Arms.push_back(parseComptimeDeclMatchArm(ast::DeclSlotKind::InterfaceMember));
                    if (Cursor.progressStamp() == Before)
                    {
                        advance();
                    }
                }
                Result.ComptimeDeclMatchArms = Ast.copySpan(Arms);
                break;
            }
        }
        if (!atEnd())
        {
            reportUnexpected(std::string(ast::codeSlotKindName(Slot)));
        }
        Result.Succeeded = !HasError;
        return Result;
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
            if (check(TokenKind::RBrace))
            {
                return;
            }
            if (!Cursor.isPreparsedSplice(0) && peek().isOneOf(TokenKind::KwImport, TokenKind::KwFrom, TokenKind::KwPublic, TokenKind::KwPrivate, TokenKind::KwStatic, TokenKind::KwComptime, TokenKind::KwUnsafe, TokenKind::KwTemplate, TokenKind::KwVar, TokenKind::KwConst, TokenKind::KwFunc, TokenKind::KwStruct, TokenKind::KwClass, TokenKind::KwUnion, TokenKind::KwEnum, TokenKind::KwInterface, TokenKind::KwUsing, TokenKind::KwAssoc, TokenKind::KwExtend, TokenKind::KwAttribute, TokenKind::KwDecorator, TokenKind::KwCase, TokenKind::Hash, TokenKind::At))
            {
                return;
            }
            advance();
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
            if (check(TokenKind::RBrace))
            {
                return;
            }
            if (!Cursor.isPreparsedSplice(0) && peek().isOneOf(TokenKind::LBrace, TokenKind::Hash, TokenKind::At, TokenKind::KwVar, TokenKind::KwConst, TokenKind::KwFunc, TokenKind::KwFuncPtr, TokenKind::KwStruct, TokenKind::KwClass, TokenKind::KwUnion, TokenKind::KwEnum, TokenKind::KwInterface, TokenKind::KwUsing, TokenKind::KwIf, TokenKind::KwWhile, TokenKind::KwDo, TokenKind::KwFor, TokenKind::KwMatch, TokenKind::KwReturn, TokenKind::KwBreak, TokenKind::KwContinue, TokenKind::KwDefer, TokenKind::KwYield, TokenKind::KwComptime, TokenKind::KwUnsafe, TokenKind::KwTemplate))
            {
                return;
            }
            advance();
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

    ast::DeclName ParserImpl::parseDeclName()
    {
        if (isAtSpliceStart())
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            return ast::DeclName::makeSplice(Splice, Splice->getSourceRange());
        }
        if (check(TokenKind::Identifier))
        {
            const Token Entry = advance();
            return ast::DeclName::makeIdentifier(internToken(Entry), Entry.Span);
        }
        reportExpected("identifier or '$(...)'");
        return ast::DeclName::makeIdentifier(core::NAME_None, currentSpan());
    }

    ast::BindingName ParserImpl::parseBindingName()
    {
        if (check(TokenKind::Underscore))
        {
            const Token Entry = advance();
            return ast::BindingName::makeDiscard(Entry.Span);
        }
        return ast::BindingName::fromDeclName(parseDeclName());
    }

    std::span<const ast::Attribute> ParserImpl::parseAttributes()
    {
        std::vector<ast::Attribute> Attributes;
        while (check(TokenKind::Hash))
        {
            const Token HashToken = advance();
            const SourceLocation AttrStart = HashToken.Span.getBegin();
            const SourceRange OpenSpan = peek().Span;
            if (!expect(TokenKind::LBracket))
            {
                break;
            }
            std::vector<ast::AttrItem> Items;
            if (check(TokenKind::RBracket))
            {
                reportExpected("attribute item");
            }
            else
            {
                while (!atEnd())
                {
                    const std::size_t Before = Cursor.progressStamp();
                    const SourceLocation ItemStart = peek().Span.getBegin();
                    ast::NamedType* Path = parseNamedType();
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
            }
            expectClosing(TokenKind::RBracket, OpenSpan);
            Attributes.push_back(ast::Attribute{Ast.copySpan(Items), spanFrom(AttrStart)});
        }
        return Ast.copySpan(Attributes);
    }

    std::span<const ast::Decorator> ParserImpl::parseDecorators()
    {
        std::vector<ast::Decorator> Decorators;
        while (check(TokenKind::At))
        {
            const Token AtToken = advance();
            const SourceLocation StartLoc = AtToken.Span.getBegin();
            ast::NamedType* Path = parseNamedType();
            bool HasArgs = false;
            std::span<const ast::Argument> Args;
            if (check(TokenKind::LParen))
            {
                HasArgs = true;
                Args = parseArgumentList();
            }
            Decorators.push_back(ast::Decorator{Path, HasArgs, Args, spanFrom(StartLoc)});
        }
        return Ast.copySpan(Decorators);
    }

    ast::TemplateHeader* ParserImpl::parseTemplateHeader()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        if (!expect(TokenKind::LBracket))
        {
            return Ast.make<ast::TemplateHeader>(ast::TemplateHeader{{}, nullptr, spanFrom(StartLoc)});
        }
        std::vector<ast::TemplateParam> Params;
        if (check(TokenKind::RBracket))
        {
            reportExpected("template parameter");
        }
        else
        {
            while (!atEnd())
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ParamStart = peek().Span.getBegin();
                core::Name Name = core::NAME_None;
                SourceRange NameSpan = currentSpan();
                if (check(TokenKind::Identifier))
                {
                    const Token NameToken = advance();
                    Name = internToken(NameToken);
                    NameSpan = NameToken.Span;
                }
                else
                {
                    reportExpected("template parameter name");
                }
                expect(TokenKind::Colon);
                ast::TypeNode* ParamType = parseType();
                bool IsPack = false;
                ast::Expr* DefaultValue = nullptr;
                if (match(TokenKind::Ellipsis))
                {
                    IsPack = true;
                }
                else if (match(TokenKind::Assign))
                {
                    DefaultValue = parseExpr();
                }
                Params.push_back(ast::TemplateParam{Name, NameSpan, ParamType, IsPack, DefaultValue, spanFrom(ParamStart)});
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
        ast::WhereClause* Where = check(TokenKind::KwWhere) ? parseWhereClause() : nullptr;
        return Ast.make<ast::TemplateHeader>(ast::TemplateHeader{Ast.copySpan(Params), Where, spanFrom(StartLoc)});
    }

    ast::WhereClause* ParserImpl::parseWhereClause()
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        const SourceRange OpenSpan = peek().Span;
        if (!expect(TokenKind::LParen))
        {
            return Ast.make<ast::WhereClause>(ast::WhereClause{{}, spanFrom(StartLoc)});
        }
        std::vector<ast::Expr*> Predicates;
        if (check(TokenKind::RParen))
        {
            reportExpected("where constraint expression");
        }
        else
        {
            while (!atEnd())
            {
                const std::size_t Before = Cursor.progressStamp();
                Predicates.push_back(parseExpr());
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
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::WhereClause>(ast::WhereClause{Ast.copySpan(Predicates), spanFrom(StartLoc)});
    }

    std::span<const ast::Argument> ParserImpl::parseArgumentList()
    {
        const SourceRange OpenSpan = peek().Span;
        if (!expect(TokenKind::LParen))
        {
            return {};
        }
        std::vector<ast::Argument> Args;
        while (!atEnd() && !check(TokenKind::RParen))
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation ArgStart = peek().Span.getBegin();
            if (check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Assign))
            {
                const Token LabelToken = advance();
                advance();
                ast::Expr* Value = parseExpr();
                Args.push_back(ast::Argument{true, ast::DeclName::makeIdentifier(internToken(LabelToken), LabelToken.Span), Value, false, spanFrom(ArgStart)});
            }
            else if (isAtSpliceStart())
            {
                ast::SpliceExpr* Splice = parseSpliceExpr();
                if (match(TokenKind::Assign))
                {
                    ast::Expr* Value = parseExpr();
                    Args.push_back(ast::Argument{true, ast::DeclName::makeSplice(Splice, Splice->getSourceRange()), Value, false, spanFrom(ArgStart)});
                }
                else
                {
                    ast::Expr* Value = parseExprFromPrimary(Splice);
                    const bool IsPack = match(TokenKind::Ellipsis);
                    Args.push_back(ast::Argument{false, {}, Value, IsPack, spanFrom(ArgStart)});
                }
            }
            else
            {
                ast::Expr* Value = parseExpr();
                const bool IsPack = match(TokenKind::Ellipsis);
                Args.push_back(ast::Argument{false, {}, Value, IsPack, spanFrom(ArgStart)});
            }
            if (!match(TokenKind::Comma))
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

    ast::ParamModifierKind ParserImpl::parseOptionalRefModifier()
    {
        if (match(TokenKind::Amp))
        {
            return match(TokenKind::KwConst) ? ast::ParamModifierKind::ConstRef : ast::ParamModifierKind::Ref;
        }
        return parseLegacyRefModifier();
    }

    ast::ParamModifierKind ParserImpl::parseLegacyRefModifier()
    {
        if (check(TokenKind::KwConst))
        {
            advance();
            if (!expect(TokenKind::KwRef))
            {
                return ast::ParamModifierKind::None;
            }
            return ast::ParamModifierKind::ConstRef;
        }
        if (match(TokenKind::KwRef))
        {
            return ast::ParamModifierKind::Ref;
        }
        return ast::ParamModifierKind::None;
    }

    ast::ParamList ParserImpl::parseParamList()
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
                VariadicSpan = advance().Span;
                HasCVariadic = true;
                match(TokenKind::Comma);
                break;
            }
            const SourceLocation ParamStart = peek().Span.getBegin();
            const ast::ParamModifierKind Modifier = match(TokenKind::KwForward) ? ast::ParamModifierKind::Forward : parseLegacyRefModifier();
            ast::BindingName Name;
            bool ParsedParamSplice = false;
            if (Modifier == ast::ParamModifierKind::None && isAtSpliceStart())
            {
                ast::SpliceExpr* Splice = parseSpliceExpr();
                if (match(TokenKind::Ellipsis))
                {
                    Params.push_back(ast::Param{true, Splice, ast::ParamModifierKind::None, {}, nullptr, false, nullptr, spanFrom(ParamStart)});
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
                expect(TokenKind::Colon);
                ast::TypeNode* ParamType = parseType();
                bool IsPack = false;
                ast::Expr* DefaultValue = nullptr;
                if (match(TokenKind::Ellipsis))
                {
                    IsPack = true;
                }
                else if (match(TokenKind::Assign))
                {
                    if (Modifier == ast::ParamModifierKind::Forward)
                    {
                        reportInvalidSyntax(previous().Span, "forward parameter", "a 'forward' parameter cannot have a default argument");
                    }
                    DefaultValue = parseExpr();
                }
                Params.push_back(ast::Param{false, nullptr, Modifier, Name, ParamType, IsPack, DefaultValue, spanFrom(ParamStart)});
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
        return ast::ParamList{Ast.copySpan(Params), HasCVariadic, VariadicSpan, spanFrom(StartLoc)};
    }

    std::span<const ast::BaseType> ParserImpl::parseBaseClause()
    {
        advance();
        std::vector<ast::BaseType> Bases;
        while (!atEnd())
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation StartLoc = peek().Span.getBegin();
            ast::TypeNode* Type = parseType();
            const bool IsPack = match(TokenKind::Ellipsis);
            Bases.push_back(ast::BaseType{Type, IsPack, spanFrom(StartLoc)});
            if (!match(TokenKind::Comma))
            {
                break;
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return Ast.copySpan(Bases);
    }

    std::span<const ast::MetaOption> ParserImpl::parseMetaOptionList()
    {
        std::vector<ast::MetaOption> Options;
        if (check(TokenKind::RBracket))
        {
            reportExpected("metadata option");
            return {};
        }
        while (!atEnd())
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation StartLoc = peek().Span.getBegin();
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
                reportExpected("option key identifier");
            }
            expect(TokenKind::Assign);
            ast::Expr* Value = parseExpr();
            Options.push_back(ast::MetaOption{Key, KeySpan, Value, spanFrom(StartLoc)});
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
            for (const ast::QuoteToken& Entry : Tokens)
            {
                if (Entry.Kind == ast::QuoteTokenKind::RawToken && tokenizer::isDirective(Entry.Raw.Kind))
                {
                    return &Entry.Raw;
                }
                if (!Entry.Children.empty())
                {
                    if (const ast::QuoteRawToken* Nested = findDirectiveInQuoteTokens(Entry.Children))
                    {
                        return Nested;
                    }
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
