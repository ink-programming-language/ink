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
            Result.Statements = parseStmtList(TokenKind::EndOfFile);
            break;
        case ast::CodeSlotKind::Decl:
            Result.Decls = parseDeclList(ast::DeclSlotKind::TopLevel, DeclListKind::CodeSlot);
            break;
        case ast::CodeSlotKind::TypeMember:
            Result.Decls = parseDeclList(ast::DeclSlotKind::TypeMember, DeclListKind::CodeSlot);
            break;
        case ast::CodeSlotKind::InterfaceMember:
            Result.Decls = parseDeclList(ast::DeclSlotKind::InterfaceMember, DeclListKind::CodeSlot);
            break;
        case ast::CodeSlotKind::Param:
            if (!atEnd())
            {
                Result.Params = parseParamList(true);
            }
            break;
        case ast::CodeSlotKind::TemplateParam:
            Result.TemplateParams = parseTemplateParamList();
            break;
        case ast::CodeSlotKind::Type:
            Result.Type = parseType();
            break;
        case ast::CodeSlotKind::Base:
            Result.BaseItems = parseBaseItemList(false);
            break;
        }
        if (!atEnd())
        {
            reportUnexpected(ast::codeSlotKindName(Slot));
        }
        Result.Succeeded = !HasError;
        return Result;
    }

    bool ParserImpl::skipDeclName(TokenCursor::LookaheadScanner& Scan) const noexcept
    {
        const CursorItem Item = Scan.peekItem();
        if (Item.isToken(TokenKind::Identifier))
        {
            Scan.advanceRaw();
            return true;
        }
        if (Item.isDynamicIdent())
        {
            if (Scan.isPreparsedPlaceholder())
            {
                Scan.advanceRaw();
                return true;
            }
            // Direct or unescaped replay '$#(...)' has '(' at offset +2.
            Scan.advanceRaw(2U);
            return Scan.skipBalancedDelimiter();
        }
        return false;
    }

    std::optional<CursorItem> ParserImpl::peekAfterDeclName() const noexcept
    {
        TokenCursor::LookaheadScanner Scan = Cursor.lookahead();
        if (!skipDeclName(Scan))
        {
            return std::nullopt;
        }
        return Scan.peekItem();
    }

    std::size_t ParserImpl::functionModifierCount() const noexcept
    {
        std::size_t Count = 0;
        while (checkAt(Count, TokenKind::KwComptime) || checkAt(Count, TokenKind::KwAsync) || checkAt(Count, TokenKind::KwGenerator))
        {
            ++Count;
        }
        return Count;
    }

    void ParserImpl::parseFuncModifiersInto(ast::DeclModifiers& Modifiers, std::string_view ContextName)
    {
        // FuncModifiers ::= 'comptime' | CoroutineModifiers
        // CoroutineModifiers ::= ('async' 'comptime'? | 'comptime' 'async') 'generator'? | 'comptime'? 'generator'
        while (check(TokenKind::KwComptime) || check(TokenKind::KwAsync) || check(TokenKind::KwGenerator))
        {
            const Token& Mod = advance();
            if (Mod.is(TokenKind::KwComptime))
            {
                if (Modifiers.IsComptime)
                {
                    reportInvalidModifier(Mod.Span, ContextName, "duplicate 'comptime' modifier");
                }
                else if (Modifiers.IsGenerator)
                {
                    reportInvalidModifier(Mod.Span, ContextName, "'comptime' must precede 'generator'");
                }
                Modifiers.IsComptime = true;
                Modifiers.ComptimeSpan = Mod.Span;
            }
            else if (Mod.is(TokenKind::KwAsync))
            {
                if (Modifiers.IsAsync)
                {
                    reportInvalidModifier(Mod.Span, ContextName, "duplicate 'async' modifier");
                }
                else if (Modifiers.IsGenerator)
                {
                    reportInvalidModifier(Mod.Span, ContextName, "'async' must precede 'generator'");
                }
                Modifiers.IsAsync = true;
                Modifiers.AsyncSpan = Mod.Span;
            }
            else if (Mod.is(TokenKind::KwGenerator))
            {
                if (Modifiers.IsGenerator)
                {
                    reportInvalidModifier(Mod.Span, ContextName, "duplicate 'generator' modifier");
                }
                Modifiers.IsGenerator = true;
                Modifiers.GeneratorSpan = Mod.Span;
            }
        }
    }

    bool ParserImpl::expect(TokenKind Kind)
    {
        if (check(Kind))
        {
            advance();
            return true;
        }
        reportExpected(tokenizer::describeTokenKind(Kind));
        return false;
    }

    bool ParserImpl::expectClosing(TokenKind ClosingKind, SourceRange OpeningSpan)
    {
        if (check(ClosingKind))
        {
            advance();
            return true;
        }
        reportUnclosed(OpeningSpan, tokenizer::describeTokenKind(ClosingKind));
        return false;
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

    void ParserImpl::reportExpected(std::string_view Expected)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserExpectedToken>(Source, peek().Span, std::string(Expected), tokenizer::describeTokenKind(peek().Kind));
    }

    void ParserImpl::reportUnexpected(std::string_view ContextName)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserUnexpectedToken>(Source, peek().Span, tokenizer::describeTokenKind(peek().Kind), std::string(ContextName));
    }

    void ParserImpl::reportInvalidSyntax(SourceRange Span, std::string_view ContextName, std::string_view Description)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserInvalidSyntax>(Source, Span, std::string(ContextName), std::string(Description));
    }

    void ParserImpl::reportInvalidModifier(SourceRange Span, std::string_view ContextName, std::string_view Description)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserInvalidModifier>(Source, Span, std::string(ContextName), std::string(Description));
    }

    void ParserImpl::reportAdjacency(SourceRange Span, std::string_view Description)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserAdjacencyRequired>(Source, Span, std::string(Description));
    }

    void ParserImpl::reportNestingLimit(std::string_view ContextName)
    {
        HasError = true;
        Context.diagnosticEngine().report<DiagnosticKind::ParserNestingLimitExceeded>(Source, peek().Span, std::string(ContextName));
    }

    void ParserImpl::reportUnclosed(SourceRange OpeningSpan, std::string_view Expected)
    {
        HasError = true;
        auto Builder = core::makeDiagnosticBuilder<DiagnosticKind::ParserUnclosedDelimiter>(peek().Span, std::string(Expected));
        if (OpeningSpan.isValid())
        {
            Builder.related(DiagnosticRelatedKind::UnmatchedOpeningDelimiter, OpeningSpan);
        }
        core::Diagnostic Entry = std::move(Builder).build();
        Entry.Source = Source;
        Context.diagnosticEngine().report(std::move(Entry));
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
            const CursorItem Item = Cursor.peekItem();
            if (Item.isSpliceExpr())
            {
                return;
            }
            if (Item.isDynamicIdent() || Item.isToken(TokenKind::Identifier))
            {
                const auto AfterName = peekAfterDeclName();
                if (AfterName && AfterName->isToken(TokenKind::Colon))
                {
                    return;
                }
                Cursor.discardItem();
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
            const CursorItem Item = Cursor.peekItem();
            // Both splice forms can start a statement. Leave the entire item in place
            // so the next production sees the same input in direct and replay mode.
            if (!Item.isToken() || (Item.isToken(TokenKind::Identifier) && checkAt(1, TokenKind::Colon)))
            {
                return;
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
            reportNestingLimit(ContextName);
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

    ast::DeclName ParserImpl::parseDeclName(ast::TokenOrigin* OutIntroducer)
    {
        if (check(TokenKind::Identifier))
        {
            const Token& Ident = advance();
            if (OutIntroducer != nullptr)
            {
                *OutIntroducer = introducerFromToken(Ident);
            }
            return ast::DeclName::makeIdentifier(internPreviousIdentifier(), Ident.Span);
        }
        if (isAtDynamicIdent())
        {
            ast::DynamicIdentExpr* Dyn = parseDynamicIdentExpr(OutIntroducer);
            return ast::DeclName::makeDynamicIdent(Dyn, Dyn->getSourceRange());
        }
        reportExpected("identifier or dynamic identifier '$#(expr)'");
        if (OutIntroducer != nullptr)
        {
            *OutIntroducer = ast::TokenOrigin{Source, currentSpan(), Token::InvalidPrePruneOrdinal};
        }
        return ast::DeclName::makeIdentifier(core::NAME_None, currentSpan());
    }

    ast::BindingName ParserImpl::parseBindingName(ast::TokenOrigin* OutIntroducer)
    {
        if (check(TokenKind::Underscore))
        {
            const Token& Tok = advance();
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
            return Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingName::makeDiscard(currentSpan()), ast::TokenOrigin{Source, currentSpan(), Token::InvalidPrePruneOrdinal}, currentSpan()});
        }
        if (check(TokenKind::LParen))
        {
            return parseTupleBinding();
        }
        ast::TokenOrigin Intro;
        const ast::BindingName Name = parseBindingName(&Intro);
        return Ast.make<ast::BindingTarget>(ast::BindingTarget{Name, Intro, Name.Span});
    }

    ast::BindingTarget* ParserImpl::parseTupleBinding()
    {
        // Called exclusively from parseBindingTarget(), which already holds a RecursionScope.
        const Token& OpenToken = advance();
        const ast::TokenOrigin OpenIntro = introducerFromToken(OpenToken);
        const SourceRange OpenSpan = OpenToken.Span;
        if (match(TokenKind::RParen))
        {
            return Ast.make<ast::BindingTarget>(ast::BindingTarget{std::span<const ast::TupleBindingItem>{}, OpenIntro, spanFrom(OpenSpan.getBegin())});
        }

        auto parseRestOrTarget = [this]() -> ast::TupleBindingItem
        {
            const SourceLocation ItemStart = peek().Span.getBegin();
            ast::TupleBindingItem Result;
            if (check(TokenKind::Ellipsis))
            {
                const Token& EllipsisToken = advance();
                Result = ast::TupleBindingItem{ast::TupleRestBinding{std::nullopt, introducerFromToken(EllipsisToken)}, spanFrom(ItemStart)};
            }
            else
            {
                const std::optional<CursorItem> AfterName = peekAfterDeclName();
                if (AfterName.has_value() && AfterName->isToken(TokenKind::Ellipsis))
                {
                    ast::TokenOrigin Intro;
                    const ast::DeclName RestName = parseDeclName(&Intro);
                    expect(TokenKind::Ellipsis);
                    Result = ast::TupleBindingItem{ast::TupleRestBinding{RestName, Intro}, spanFrom(ItemStart)};
                }
                else
                {
                    ast::BindingTarget* SubTarget = parseBindingTarget();
                    Result = ast::TupleBindingItem{SubTarget, SubTarget->Span};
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
        if (!First.isRest() && !check(TokenKind::Comma))
        {
            reportInvalidSyntax(spanFrom(OpenSpan.getBegin()), "tuple binding", "single-element tuple binding requires a trailing ',' or '...'");
        }
        else if (match(TokenKind::Comma))
        {
            parseCommaSeparated([this]()
                                {
                                    return check(TokenKind::RParen);
                                },
                                [&]()
                                {
                                    Items.push_back(parseRestOrTarget());
                                });
        }
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::BindingTarget>(ast::BindingTarget{Ast.copySpan(Items), OpenIntro, spanFrom(OpenSpan.getBegin())});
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
        std::optional<std::span<const ast::GenericArg>> GenericArgs;
        if (check(TokenKind::LBracket))
        {
            GenericArgs = parseArgumentList(TokenKind::LBracket);
        }
        return ast::MetaPath{Ast.copySpan(Segments), GenericArgs, spanFrom(StartLoc)};
    }

    std::span<const ast::Attribute> ParserImpl::parseAttributes()
    {
        std::vector<ast::Attribute> Result;
        while (check(TokenKind::Hash))
        {
            const Token& HashToken = advance();
            if (!check(TokenKind::LBracket))
            {
                reportExpected(tokenizer::describeTokenKind(TokenKind::LBracket));
                break;
            }
            const SourceRange OpenSpan = advance().Span;
            std::vector<ast::AttrItem> Items;
            parseCommaSeparated([this]()
                                {
                                    return check(TokenKind::RBracket);
                                },
                                [&]()
                                {
                                    const SourceLocation ItemStart = peek().Span.getBegin();
                                    const ast::MetaPath Path = parseMetaPath();
                                    std::optional<std::span<const ast::Argument>> Args;
                                    if (check(TokenKind::LParen))
                                    {
                                        Args = parseArgumentList();
                                    }
                                    Items.push_back(ast::AttrItem{Path, Args, spanFrom(ItemStart)});
                                });
            if (Items.empty())
            {
                reportInvalidSyntax(spanFrom(OpenSpan.getBegin()), "attribute", "attribute list requires at least one item");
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
            const Token& AtToken = advance();
            const ast::MetaPath Path = parseMetaPath();
            std::optional<std::span<const ast::Argument>> Args;
            if (check(TokenKind::LParen))
            {
                Args = parseArgumentList();
            }
            Result.push_back(ast::Decorator{Path, Args, AtToken.PrePruneOrdinal, spanFrom(AtToken.Span.getBegin())});
        }
        return Ast.copySpan(Result);
    }

    ast::SpliceItem ParserImpl::parseSpliceItem(ast::TokenOrigin* OutIntroducer)
    {
        ast::SpliceItem Item;
        Item.Splice = parseSpliceExpr(OutIntroducer);
        Item.IsPackExpansion = matchPackEllipsis(Item.EllipsisTokenOrdinal);
        return Item;
    }

    void ParserImpl::parseParamPackOrDefault(bool& OutIsPack, std::uint32_t& OutEllipsisOrdinal, const ast::Expr*& OutDefaultValue, std::string_view ContextName, std::string_view PackDefaultMessage, bool RejectDefault, std::string_view RejectDefaultMessage)
    {
        if (matchPackEllipsis(OutEllipsisOrdinal))
        {
            OutIsPack = true;
            if (match(TokenKind::Assign))
            {
                reportInvalidSyntax(previous().Span, ContextName, PackDefaultMessage);
                OutDefaultValue = parseExpr();
            }
        }
        else if (match(TokenKind::Assign))
        {
            if (RejectDefault)
            {
                reportInvalidSyntax(previous().Span, ContextName, RejectDefaultMessage);
            }
            OutDefaultValue = parseExpr();
        }
    }

    bool ParserImpl::tryConsumeCVariadic(bool HasPrecedingParams, bool AllowCVariadic, std::string_view ContextName, std::string_view PrecedingMessage, bool& OutHasCVariadic, SourceRange& OutVariadicSpan)
    {
        if (!check(TokenKind::Ellipsis))
        {
            return false;
        }
        const Token& EllipsisToken = advance();
        if (!HasPrecedingParams)
        {
            reportInvalidSyntax(EllipsisToken.Span, ContextName, PrecedingMessage);
        }
        else if (!AllowCVariadic)
        {
            reportInvalidSyntax(EllipsisToken.Span, ContextName, "C variadic '...' is only allowed in top-level function declarations");
        }
        OutHasCVariadic = true;
        OutVariadicSpan = EllipsisToken.Span;
        match(TokenKind::Comma);
        return true;
    }

    std::span<const ast::TemplateParam> ParserImpl::parseTemplateParamList()
    {
        std::vector<ast::TemplateParam> Params;
        parseCommaSeparated([this]()
                            {
                                return check(TokenKind::RBracket);
                            },
                            [&]()
                            {
                                const SourceLocation ParamStart = peek().Span.getBegin();
                                ast::TokenOrigin Intro;
                                if (isAtSpliceExpr())
                                {
                                    const ast::SpliceItem Item = parseSpliceItem(&Intro);
                                    Params.push_back(ast::TemplateParam{Item, Intro, spanFrom(ParamStart)});
                                }
                                else
                                {
                                    ast::NormalTemplateParam Normal;
                                    Normal.Name = parseDeclName(&Intro);
                                    expect(TokenKind::Colon);
                                    Normal.Type = parseType();
                                    parseParamPackOrDefault(Normal.IsPack, Normal.EllipsisTokenOrdinal, Normal.DefaultValue, "template parameter", "template parameter pack cannot have a default value");
                                    Params.push_back(ast::TemplateParam{Normal, Intro, spanFrom(ParamStart)});
                                }
                            });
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
        const std::span<const ast::TemplateParam> Params = parseTemplateParamList();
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
        parseCommaSeparated([this]()
                            {
                                return check(TokenKind::RParen);
                            },
                            [&]()
                            {
                                const SourceLocation ItemStart = peek().Span.getBegin();
                                ast::Expr* Predicate = parseExpr();
                                std::optional<ast::TokenOrigin> PackExpansion;
                                if (check(TokenKind::Ellipsis))
                                {
                                    PackExpansion = introducerFromToken(advance());
                                }
                                Items.push_back(ast::WhereItem{Predicate, PackExpansion, spanFrom(ItemStart)});
                            });
        if (Items.empty())
        {
            reportInvalidSyntax(spanFrom(OpenSpan.getBegin()), "where clause", "where clause requires at least one predicate");
        }
        expectClosing(TokenKind::RParen, OpenSpan);
        return Ast.make<ast::WhereClause>(ast::WhereClause{Ast.copySpan(Items), spanFrom(StartLoc)});
    }

    std::span<const ast::Argument> ParserImpl::parseArgumentList(TokenKind Opening)
    {
        const bool IsGeneric = Opening == TokenKind::LBracket;
        const TokenKind Closing = IsGeneric ? TokenKind::RBracket : TokenKind::RParen;
        const SourceRange OpenSpan = peek().Span;
        if (!expect(Opening))
        {
            return {};
        }
        std::vector<ast::Argument> Args;
        bool SeenNamed = false;
        parseCommaSeparated([this, Closing]()
                            {
                                return check(Closing);
                            },
                            [&]()
                            {
                                const SourceLocation ArgStart = peek().Span.getBegin();
                                ast::Argument Arg;
                                const std::optional<CursorItem> AfterName = peekAfterDeclName();
                                if (AfterName.has_value() && AfterName->isToken(TokenKind::Assign))
                                {
                                    SeenNamed = true;
                                    Arg.Label = parseDeclName();
                                    expect(TokenKind::Assign);
                                    Arg.Value = parseExpr();
                                }
                                else
                                {
                                    Arg.Value = parseExpr();
                                    Arg.IsPackExpansion = matchPackEllipsis(Arg.EllipsisTokenOrdinal);
                                    if (SeenNamed)
                                    {
                                        reportInvalidSyntax(spanFrom(ArgStart), IsGeneric ? "generic argument list" : "argument list", IsGeneric ? "positional generic argument cannot follow named generic argument" : "positional argument cannot follow named argument");
                                    }
                                }
                                Arg.Span = spanFrom(ArgStart);
                                Args.push_back(Arg);
                            });
        expectClosing(Closing, OpenSpan);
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
        parseCommaSeparated([this]()
                            {
                                return check(TokenKind::RParen);
                            },
                            [&]() -> bool
                            {
                                if (tryConsumeCVariadic(!Params.empty(), AllowCVariadic, "parameter list", "C variadic '...' requires at least one preceding parameter", HasCVariadic, VariadicSpan))
                                {
                                    return false;
                                }
                                const SourceLocation ParamStart = peek().Span.getBegin();
                                ast::TokenOrigin Intro;
                                if (isAtSpliceExpr())
                                {
                                    const ast::SpliceItem Item = parseSpliceItem(&Intro);
                                    Params.push_back(ast::Param{Item, Intro, spanFrom(ParamStart)});
                                }
                                else
                                {
                                    ast::NormalParam Normal;
                                    if (match(TokenKind::KwForward))
                                    {
                                        Normal.IsForward = true;
                                    }
                                    Normal.Name = parseBindingName(&Intro);
                                    expect(TokenKind::Colon);
                                    Normal.Type = parseType();
                                    parseParamPackOrDefault(Normal.IsPack, Normal.EllipsisTokenOrdinal, Normal.DefaultValue, "parameter", "parameter pack cannot have a default value", Normal.IsForward, "'forward' parameter cannot have a default value");
                                    Params.push_back(ast::Param{Normal, Intro, spanFrom(ParamStart)});
                                }
                                return true;
                            });
        return ast::ParamList{Ast.copySpan(Params), HasCVariadic, VariadicSpan, spanFrom(StartLoc)};
    }

    std::span<const ast::MetaOption> ParserImpl::parseMetaOptionList()
    {
        const SourceRange BracketOpen = peek().Span;
        if (!expect(TokenKind::LBracket))
        {
            return {};
        }
        std::vector<ast::MetaOption> Options;
        parseCommaSeparated([this]()
                            {
                                return check(TokenKind::RBracket);
                            },
                            [&]()
                            {
                                const SourceLocation OptStart = peek().Span.getBegin();
                                core::Name Key = core::NAME_None;
                                SourceRange KeySpan = currentSpan();
                                if (check(TokenKind::Identifier))
                                {
                                    const Token& KeyToken = advance();
                                    Key = internPreviousIdentifier();
                                    KeySpan = KeyToken.Span;
                                }
                                else
                                {
                                    reportExpected("meta option identifier");
                                }
                                expect(TokenKind::Assign);
                                ast::Expr* Value = parseExpr();
                                Options.push_back(ast::MetaOption{Key, KeySpan, Value, spanFrom(OptStart)});
                            });
        if (Options.empty())
        {
            reportInvalidSyntax(spanFrom(BracketOpen.getBegin()), "meta option list", "at least one meta option is required");
        }
        expectClosing(TokenKind::RBracket, BracketOpen);
        return Ast.copySpan(Options);
    }
} // namespace ink::frontend::parser::detail

namespace ink::frontend::parser
{
    namespace
    {
        bool rawPayloadMatchesKind(const ast::QuoteRawToken& Raw) noexcept
        {
            switch (Raw.Kind)
            {
            case tokenizer::TokenKind::Identifier:
                {
                    const auto* Name = std::get_if<core::Name>(&Raw.Payload);
                    return Name && Name->valid();
                }
            case tokenizer::TokenKind::IntegerLiteral:
            case tokenizer::TokenKind::FloatLiteral:
                return std::holds_alternative<ast::QuoteNumericPayload>(Raw.Payload);
            case tokenizer::TokenKind::StringLiteral:
                return std::holds_alternative<ast::QuoteStringPayload>(Raw.Payload);
            case tokenizer::TokenKind::CharLiteral:
                return std::holds_alternative<ast::QuoteCharPayload>(Raw.Payload);
            default:
                return (tokenizer::isKeyword(Raw.Kind) || tokenizer::isSymbol(Raw.Kind)) && std::holds_alternative<std::monostate>(Raw.Payload);
            }
        }

        bool validPlaceholder(ast::QuoteTokenKind Kind, const ast::QuotePlaceholderPayload& Info) noexcept
        {
            if (Kind == ast::QuoteTokenKind::Splice || Kind == ast::QuoteTokenKind::DynamicIdent)
            {
                return Info.Splice != nullptr;
            }
            if (Kind != ast::QuoteTokenKind::Substitution)
            {
                return false;
            }
            // Only an already bound outer expression can pass through another quote.
            if (Info.IsDynamicIdent)
            {
                const auto* Existing = ast::dynCast<ast::DynamicIdentExpr>(Info.Splice);
                return Existing && Existing->NameExpr && Existing->Substitution.isBound();
            }
            const auto* Existing = ast::dynCast<ast::SpliceExpr>(Info.Splice);
            return Existing && Existing->Inner && Existing->Substitution.isBound();
        }

        bool validateQuoteTokens(FrontendContext& Context, std::span<const ast::QuoteToken> Tokens, core::SourceId Source)
        {
            ast::QuoteTraversal Tree(Tokens);
            // Keep the final EOF and placeholder sentinel representable before allocating
            // any owner or expanding dollar runs.
            std::uint64_t ReplaySize = 0;
            while (const auto Step = Tree.next())
            {
                const ast::QuoteToken& Item = Step->Item;
                if (Step->Depth > Context.limits().ParserMaxRecursionDepth)
                {
                    const auto* Group = Item.group();
                    const core::SourceRange ReportSpan = Group != nullptr && Group->OpenSpan.isValid() ? Group->OpenSpan : Item.span();
                    Context.diagnosticEngine().report<core::DiagnosticKind::ParserNestingLimitExceeded>(Source, ReportSpan, "quote token tree");
                    return false;
                }
                if (Step->Closing)
                {
                    continue;
                }
                if (const auto* Group = Item.group())
                {
                    switch (Item.kind())
                    {
                    case ast::QuoteTokenKind::DelimitedGroup:
                        if (Group->Delimiter != ast::QuoteDelimiterKind::Brace && Group->Delimiter != ast::QuoteDelimiterKind::Bracket && Group->Delimiter != ast::QuoteDelimiterKind::Paren)
                        {
                            Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "invalid group delimiter");
                            return false;
                        }
                        ReplaySize += 2U;
                        break;
                    case ast::QuoteTokenKind::SpliceBraceGroup:
                        ReplaySize += 3U;
                        break;
                    case ast::QuoteTokenKind::EscapedSpliceGroup:
                        if (Group->DollarCount < 2U)
                        {
                            Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "escaped splice requires at least two dollar signs");
                            return false;
                        }
                        // The stripped '$' and the closing ')' cancel in the size calculation.
                        ReplaySize += static_cast<std::uint64_t>(Group->DollarCount) + (Group->IsDynamicIdent ? 2U : 1U);
                        break;
                    default:
                        Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "quote group payload does not match token kind");
                        return false;
                    }
                }
                else if (const auto* Info = Item.placeholder())
                {
                    if (!validPlaceholder(Item.kind(), *Info))
                    {
                        Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "missing interpolation expression or invalid outer substitution");
                        return false;
                    }
                    ++ReplaySize;
                }
                else if (const auto* Raw = Item.raw())
                {
                    // Replay supplies the sole EOF after the complete input.
                    const bool IsEof = Raw->Kind == tokenizer::TokenKind::EndOfFile;
                    if (IsEof || tokenizer::isDirective(Raw->Kind))
                    {
                        Context.diagnosticEngine().report<core::DiagnosticKind::ParserUnexpectedToken>(Source, Item.span(), tokenizer::describeTokenKind(Raw->Kind), IsEof ? "code slot (embedded end of file)" : "code slot (unpreprocessed directive)");
                        return false;
                    }
                    if (!rawPayloadMatchesKind(*Raw))
                    {
                        Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "quote raw token payload does not match token kind");
                        return false;
                    }
                    ++ReplaySize;
                }
                if (ReplaySize > core::SourceLocation::MaxByteOffset)
                {
                    Context.diagnosticEngine().report<core::DiagnosticKind::ParserInvalidSyntax>(Source, Item.span(), "quote token tree", "expanded token count exceeds representable range");
                    return false;
                }
            }
            return true;
        }
    } // namespace

    ParsedUnit parse(FrontendContext& Context, const preprocessor::PreprocessedBuffer& Input)
    {
        ParsedUnit Result;
        if (!Input.succeeded() || Input.tokens().empty())
        {
            return Result;
        }
        Result.SourceBuffer = Input.registeredSource(Context.sourceManager());
        if (Result.SourceBuffer == nullptr)
        {
            return Result;
        }
        Result.Source = Result.SourceBuffer->id();
        TokenCursor Cursor(Input);
        detail::ParserImpl Impl(Context, Result.Context, std::move(Cursor), Result.Source);
        Result.Root = Impl.parseTranslationUnit();
        Result.Succeeded = Impl.succeeded();
        return Result;
    }

    ParsedCodeSlot parseCodeSlot(FrontendContext& Context, ast::ASTContext& AstContext, ast::CodeSlotKind Slot, std::span<const ast::QuoteToken> Tokens, core::SourceId Source, core::SourceRange ContainerSpan)
    {
        if (!validateQuoteTokens(Context, Tokens, Source))
        {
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
} // namespace ink::frontend::parser
