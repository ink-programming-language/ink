#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    namespace
    {
        std::uint32_t relativeDotCount(TokenKind Kind) noexcept
        {
            return static_cast<std::uint32_t>(tokenizer::tokenSpelling(Kind).size());
        }
    } // namespace

    ast::TranslationUnit* ParserImpl::parseTranslationUnit()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        std::vector<ast::Decl*> Items;
        while (!atEnd())
        {
            const std::size_t Before = Cursor.progressStamp();
            Items.push_back(parseTopLevelItem());
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return Ast.make<ast::TranslationUnit>(ast::TranslationUnit{Source, Ast.copySpan(Items), spanFrom(StartLoc)});
    }

    ast::Decl* ParserImpl::parseTopLevelItem()
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::TopLevel, {}, SourceLocation{}, false);
    }

    ast::Decl* ParserImpl::parseTopLevelDecl()
    {
        ast::Decl* Result = parseTopLevelItem();
        if (Result->getKind() == ast::DeclKind::DirectImport || Result->getKind() == ast::DeclKind::FromImport)
        {
            reportInvalidSyntax(Result->getSourceRange(), "top-level declaration slot", "import declarations are not allowed in CodeKind.Decl slots");
        }
        return Result;
    }

    ast::Decl* ParserImpl::parseTypeMember()
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::TypeMember, {}, SourceLocation{}, false);
    }

    ast::Decl* ParserImpl::parseInterfaceMember()
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::InterfaceMember, {}, SourceLocation{}, false);
    }

    ast::Decl* ParserImpl::parseLocalDecl()
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::Local, {}, SourceLocation{}, false);
    }

    ast::Decl* ParserImpl::parseLocalDeclWithLeadingAttributes(std::span<const ast::Attribute> LeadingAttributes, SourceRange PrefixStart)
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::Local, LeadingAttributes, PrefixStart.getBegin(), true);
    }

    ast::Decl* ParserImpl::parseSpliceDecl(ast::DeclSlotKind Slot)
    {
        ast::SpliceExpr* Splice = parseSpliceExpr();
        return parseSpliceDeclFromSeed(Slot, Splice);
    }

    ast::Decl* ParserImpl::parseSpliceDeclFromSeed(ast::DeclSlotKind Slot, ast::SpliceExpr* Seed)
    {
        const SourceLocation StartLoc = Seed->getSourceRange().getBegin();
        expect(TokenKind::Semicolon);
        return Ast.make<ast::SpliceDecl>(Slot, Seed, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseImportDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc)
    {
        auto ParseDottedName = [&]() -> ast::DottedName
        {
            const SourceLocation PathStart = peek().Span.getBegin();
            std::vector<core::Name> Segments;
            if (check(TokenKind::Identifier))
            {
                Segments.push_back(internToken(advance()));
            }
            else
            {
                reportExpected("module identifier");
            }
            while (match(TokenKind::Dot))
            {
                if (check(TokenKind::Identifier))
                {
                    Segments.push_back(internToken(advance()));
                }
                else
                {
                    reportExpected("identifier after '.'");
                    break;
                }
            }
            return ast::DottedName{Ast.copySpan(Segments), spanFrom(PathStart)};
        };

        if (match(TokenKind::KwImport))
        {
            std::vector<ast::DottedAsName> Targets;
            while (!atEnd())
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation TargetStart = peek().Span.getBegin();
                const ast::DottedName Path = ParseDottedName();
                core::Name Alias = core::NAME_None;
                if (match(TokenKind::KwAs))
                {
                    if (check(TokenKind::Identifier))
                    {
                        Alias = internToken(advance());
                    }
                    else
                    {
                        reportExpected("alias identifier after 'as'");
                    }
                }
                Targets.push_back(ast::DottedAsName{Path, Alias, spanFrom(TargetStart)});
                if (!match(TokenKind::Comma))
                {
                    break;
                }
                if (Cursor.progressStamp() == Before)
                {
                    advance();
                }
            }
            if (!expect(TokenKind::Semicolon))
            {
                synchronizeToDeclBoundary();
            }
            return Ast.make<ast::DirectImportDecl>(Attributes, Ast.copySpan(Targets), spanFrom(StartLoc));
        }

        advance();
        std::uint32_t RelativeDepth = 0;
        SourceRange PrefixSpan;
        if (check(TokenKind::Dot) || check(TokenKind::DotDot) || check(TokenKind::Ellipsis))
        {
            const Token FirstDot = advance();
            PrefixSpan = FirstDot.Span;
            RelativeDepth += relativeDotCount(FirstDot.Kind);
            Token LastDot = FirstDot;
            while (check(TokenKind::Dot) || check(TokenKind::DotDot) || check(TokenKind::Ellipsis))
            {
                const Token NextDot = advance();
                if (!TokenCursor::areAdjacent(LastDot, NextDot))
                {
                    reportAdjacency(SourceRange(LastDot.Span.getBegin(), NextDot.Span.getEnd()), "consecutive dots in relative import prefix must be adjacent");
                }
                RelativeDepth += relativeDotCount(NextDot.Kind);
                PrefixSpan.setEnd(NextDot.Span.getEnd());
                LastDot = NextDot;
            }
        }
        ast::DottedName ModulePath;
        if (check(TokenKind::Identifier))
        {
            ModulePath = ParseDottedName();
        }
        else if (RelativeDepth == 0)
        {
            reportExpected("module path or relative dot prefix");
        }
        expect(TokenKind::KwImport);
        bool IsWildcard = false;
        std::vector<ast::ImportAsName> Items;
        if (match(TokenKind::Star))
        {
            IsWildcard = true;
        }
        else
        {
            while (!atEnd())
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ItemStart = peek().Span.getBegin();
                core::Name Name = core::NAME_None;
                if (check(TokenKind::Identifier))
                {
                    Name = internToken(advance());
                }
                else
                {
                    reportExpected("imported identifier or '*'");
                }
                core::Name Alias = core::NAME_None;
                if (match(TokenKind::KwAs))
                {
                    if (check(TokenKind::Identifier))
                    {
                        Alias = internToken(advance());
                    }
                    else
                    {
                        reportExpected("alias identifier after 'as'");
                    }
                }
                Items.push_back(ast::ImportAsName{Name, Alias, spanFrom(ItemStart)});
                if (!match(TokenKind::Comma))
                {
                    break;
                }
                if (Cursor.progressStamp() == Before)
                {
                    advance();
                }
            }
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::FromImportDecl>(Attributes, RelativeDepth, PrefixSpan, ModulePath, IsWildcard, Ast.copySpan(Items), spanFrom(StartLoc));
    }

    void ParserImpl::validateDeclModifiers(ast::DeclSlotKind Slot, std::string_view ConstructName, const ast::DeclModifiers& Modifiers, bool AllowDecorators, bool AllowTemplate, bool AllowVisibility, bool AllowStatic, bool AllowComptime, bool AllowUnsafe, bool ComptimeRequiresStatic)
    {
        (void)Slot;
        const std::string ContextName(ConstructName);
        if (!AllowDecorators && !Modifiers.Decorators.empty())
        {
            reportInvalidModifier(Modifiers.Decorators.front().Span, ContextName, "decorators are not permitted here");
        }
        if (!AllowTemplate && Modifiers.Template != nullptr)
        {
            reportInvalidModifier(Modifiers.Template->Span, ContextName, "template header is not permitted here");
        }
        if (!AllowVisibility && Modifiers.Visibility != ast::VisibilityKind::Default)
        {
            reportInvalidModifier(Modifiers.VisibilitySpan, ContextName, "visibility modifier is not permitted here");
        }
        if (!AllowStatic && Modifiers.IsStatic)
        {
            reportInvalidModifier(Modifiers.StaticSpan, ContextName, "'static' modifier is not permitted here");
        }
        if (!AllowComptime && Modifiers.IsComptime)
        {
            reportInvalidModifier(Modifiers.ComptimeSpan, ContextName, "'comptime' modifier is not permitted here");
        }
        else if (ComptimeRequiresStatic && Modifiers.IsComptime && !Modifiers.IsStatic)
        {
            reportInvalidModifier(Modifiers.ComptimeSpan, ContextName, "'comptime' member field requires 'static'");
        }
        if (!AllowUnsafe && Modifiers.IsUnsafe)
        {
            reportInvalidModifier(Modifiers.UnsafeSpan, ContextName, "'unsafe' modifier is not permitted here");
        }
        else if (Modifiers.IsUnsafe && Modifiers.IsComptime)
        {
            reportInvalidModifier(Modifiers.UnsafeSpan, ContextName, "'unsafe' and 'comptime' modifiers cannot be combined");
        }
    }

    ast::Decl* ParserImpl::parseDeclWithPrefix(ast::DeclSlotKind Slot, std::span<const ast::Attribute> InitialAttributes, SourceLocation InitialStart, bool HasInitialAttributes)
    {
        RecursionScope Guard(*this, "declaration");
        if (!Guard)
        {
            return Ast.make<ast::ErrorDecl>(currentSpan());
        }
        const SourceLocation StartLoc = HasInitialAttributes ? InitialStart : peek().Span.getBegin();
        if (!HasInitialAttributes)
        {
            if (Slot != ast::DeclSlotKind::Local && isAtSpliceStart())
            {
                return parseSpliceDecl(Slot);
            }
            if (Slot != ast::DeclSlotKind::Local && check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Colon))
            {
                const Token LabelToken = advance();
                advance();
                if (check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwFor))
                {
                    return parseComptimeDeclFor(Slot, internToken(LabelToken), LabelToken.Span, LabelToken.Span.getBegin());
                }
                reportExpected("'comptime for' after declaration label");
                synchronizeToSlotBoundary(Slot);
                return Ast.make<ast::ErrorDecl>(spanFrom(LabelToken.Span.getBegin()));
            }
            if (Slot != ast::DeclSlotKind::Local && check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1))
            {
                const TokenKind Next = peek(1).Kind;
                if (Next == TokenKind::KwIf)
                {
                    return parseComptimeDeclIf(Slot);
                }
                if (Next == TokenKind::KwMatch)
                {
                    return parseComptimeDeclMatch(Slot);
                }
                if (Next == TokenKind::KwFor)
                {
                    return parseComptimeDeclFor(Slot);
                }
                if (Next == TokenKind::KwBreak)
                {
                    return parseComptimeBreakDecl(Slot);
                }
                if (Next == TokenKind::KwContinue)
                {
                    return parseComptimeContinueDecl(Slot);
                }
                if (Next == TokenKind::LBrace)
                {
                    const SourceLocation BlockStart = advance().Span.getBegin();
                    ast::BlockStmt* Body = parseBlock();
                    return Ast.make<ast::ComptimeBlockDecl>(Slot, Body, spanFrom(BlockStart));
                }
            }
        }

        const std::span<const ast::Attribute> Attributes = HasInitialAttributes ? InitialAttributes : parseAttributes();
        if (!HasInitialAttributes && Slot == ast::DeclSlotKind::TopLevel && (check(TokenKind::KwImport) || check(TokenKind::KwFrom)))
        {
            return parseImportDecl(Attributes, StartLoc);
        }
        if (!HasInitialAttributes && Slot == ast::DeclSlotKind::TypeMember && check(TokenKind::KwCase))
        {
            return parseEnumCaseDecl(Attributes, StartLoc);
        }

        ast::DeclModifiers Modifiers;
        Modifiers.Attributes = Attributes;
        Modifiers.Decorators = parseDecorators();
        if (check(TokenKind::KwTemplate))
        {
            Modifiers.Template = parseTemplateHeader();
        }
        if (check(TokenKind::KwPublic))
        {
            Modifiers.Visibility = ast::VisibilityKind::Public;
            Modifiers.VisibilitySpan = advance().Span;
        }
        else if (check(TokenKind::KwPrivate))
        {
            Modifiers.Visibility = ast::VisibilityKind::Private;
            Modifiers.VisibilitySpan = advance().Span;
        }
        if (check(TokenKind::KwStatic))
        {
            Modifiers.IsStatic = true;
            Modifiers.StaticSpan = advance().Span;
        }
        if (check(TokenKind::KwComptime))
        {
            Modifiers.IsComptime = true;
            Modifiers.ComptimeSpan = advance().Span;
        }
        if (check(TokenKind::KwUnsafe))
        {
            Modifiers.IsUnsafe = true;
            Modifiers.UnsafeSpan = advance().Span;
        }
        if (!Modifiers.IsComptime && check(TokenKind::KwComptime))
        {
            Modifiers.IsComptime = true;
            Modifiers.ComptimeSpan = advance().Span;
        }
        Modifiers.Span = spanFrom(StartLoc);

        if (check(TokenKind::KwVar) || check(TokenKind::KwConst))
        {
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                reportInvalidSyntax(peek().Span, "interface body", "variable declarations are not permitted in interfaces");
                synchronizeToDeclBoundary();
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            if (Slot == ast::DeclSlotKind::TopLevel)
            {
                validateDeclModifiers(Slot, "top-level variable declaration", Modifiers, true, false, true, false, true);
                return parseVarDeclCore(Slot, Modifiers, true);
            }
            if (Slot == ast::DeclSlotKind::TypeMember)
            {
                validateDeclModifiers(Slot, "member field declaration", Modifiers, true, false, true, true, true, false, true);
                return parseVarDeclCore(Slot, Modifiers, true);
            }
            validateDeclModifiers(Slot, "local variable declaration", Modifiers, true, false, false, false, true);
            return parseVarDeclCore(Slot, Modifiers, false);
        }

        if (check(TokenKind::KwFunc))
        {
            if (Slot == ast::DeclSlotKind::TopLevel)
            {
                validateDeclModifiers(Slot, "top-level function declaration", Modifiers, true, true, true, false, true, true);
                return parseFuncDeclCore(Slot, Modifiers, false, true);
            }
            if (Slot == ast::DeclSlotKind::TypeMember)
            {
                validateDeclModifiers(Slot, "method declaration", Modifiers, true, true, true, true, true, true);
                return parseFuncDeclCore(Slot, Modifiers, true, true);
            }
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                validateDeclModifiers(Slot, "interface method declaration", Modifiers, true, true, false, true, true, true);
                return parseFuncDeclCore(Slot, Modifiers, true, true);
            }
            validateDeclModifiers(Slot, "local function declaration", Modifiers, true, true, false, false, true, true);
            return parseFuncDeclCore(Slot, Modifiers, false, false);
        }

        if (check(TokenKind::KwStruct) || check(TokenKind::KwClass) || check(TokenKind::KwUnion) || check(TokenKind::KwEnum))
        {
            const ast::CompositeTypeKind Kind = check(TokenKind::KwStruct) ? ast::CompositeTypeKind::Struct : (check(TokenKind::KwClass) ? ast::CompositeTypeKind::Class : (check(TokenKind::KwUnion) ? ast::CompositeTypeKind::Union : ast::CompositeTypeKind::Enum));
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                reportInvalidSyntax(peek().Span, "interface body", "nested type declarations are not permitted in interfaces");
                synchronizeToDeclBoundary();
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            validateDeclModifiers(Slot, "composite type declaration", Modifiers, true, true, Slot != ast::DeclSlotKind::Local, false, false);
            return parseCompositeTypeCore(Slot, Modifiers, Kind, true);
        }

        if (check(TokenKind::KwInterface))
        {
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                reportInvalidSyntax(peek().Span, "interface body", "nested interface declarations are not permitted in interfaces");
                synchronizeToDeclBoundary();
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            validateDeclModifiers(Slot, "interface declaration", Modifiers, true, true, Slot != ast::DeclSlotKind::Local, false, false);
            return parseInterfaceDeclCore(Slot, Modifiers);
        }

        if (check(TokenKind::KwUsing))
        {
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                reportInvalidSyntax(peek().Span, "interface body", "type alias declarations are not permitted in interfaces");
                synchronizeToDeclBoundary();
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            validateDeclModifiers(Slot, "type alias declaration", Modifiers, true, true, Slot != ast::DeclSlotKind::Local, false, false);
            return parseTypeAliasCore(Slot, Modifiers);
        }

        if (check(TokenKind::KwAssoc))
        {
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                validateDeclModifiers(Slot, "interface associated type declaration", Modifiers, true, true, false, false, false);
                return parseInterfaceAssocTypeCore(Modifiers);
            }
            if (Slot == ast::DeclSlotKind::TypeMember)
            {
                validateDeclModifiers(Slot, "associated type binding", Modifiers, true, true, false, false, false);
                return parseAssocTypeBindingCore(Modifiers);
            }
            reportInvalidSyntax(peek().Span, std::string(ast::declSlotKindName(Slot)), "'assoc' declarations are only permitted in interfaces, composite types, or extend blocks");
            synchronizeToSlotBoundary(Slot);
            return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
        }

        if (check(TokenKind::KwExtend))
        {
            if (Slot != ast::DeclSlotKind::TopLevel)
            {
                reportInvalidSyntax(peek().Span, std::string(ast::declSlotKindName(Slot)), "'extend' declarations are only permitted at top level");
                synchronizeToSlotBoundary(Slot);
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            validateDeclModifiers(Slot, "extend declaration", Modifiers, true, true, false, false, false);
            return parseExtendDeclCore(Modifiers);
        }

        if (check(TokenKind::KwAttribute))
        {
            if (Slot != ast::DeclSlotKind::TopLevel)
            {
                reportInvalidSyntax(peek().Span, std::string(ast::declSlotKindName(Slot)), "'attribute' declarations are only permitted at top level");
                synchronizeToSlotBoundary(Slot);
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            validateDeclModifiers(Slot, "attribute declaration", Modifiers, true, true, true, false, false);
            return parseAttributeDeclCore(Modifiers);
        }

        if (check(TokenKind::KwDecorator))
        {
            if (Slot != ast::DeclSlotKind::TopLevel)
            {
                reportInvalidSyntax(peek().Span, std::string(ast::declSlotKindName(Slot)), "'decorator' declarations are only permitted at top level");
                synchronizeToSlotBoundary(Slot);
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            validateDeclModifiers(Slot, "decorator declaration", Modifiers, true, true, true, false, false);
            return parseDecoratorDeclCore(Modifiers);
        }

        if (check(TokenKind::KwCase))
        {
            if (Slot != ast::DeclSlotKind::TypeMember)
            {
                reportInvalidSyntax(peek().Span, std::string(ast::declSlotKindName(Slot)), "'case' declarations are only permitted inside enum bodies");
                synchronizeToSlotBoundary(Slot);
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            reportInvalidModifier(peek().Span, "enum case declaration", "'case' only permits leading metadata attributes");
            return parseEnumCaseDecl(Attributes, StartLoc);
        }

        reportUnexpected(std::string(ast::declSlotKindName(Slot)) + " declaration");
        synchronizeToSlotBoundary(Slot);
        return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseVarDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, bool IsTypedOnly)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const ast::MutabilityKind Mut = check(TokenKind::KwVar) ? ast::MutabilityKind::Var : ast::MutabilityKind::Const;
        advance();
        std::vector<ast::VarBinding> Bindings;
        while (!atEnd())
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation BindStart = peek().Span.getBegin();
            ast::BindingTarget* Target = nullptr;
            ast::TypeNode* AnnotatedType = nullptr;
            ast::Expr* Init = nullptr;
            if (IsTypedOnly)
            {
                const ast::DeclName Name = parseDeclName();
                Target = Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, ast::BindingName::fromDeclName(Name), {}, Name.Span});
                expect(TokenKind::Colon);
                AnnotatedType = parseType();
                if (match(TokenKind::Assign))
                {
                    Init = parseExpr();
                }
            }
            else if (check(TokenKind::LParen))
            {
                Target = parseTupleBinding();
                if (match(TokenKind::Colon))
                {
                    AnnotatedType = parseType();
                }
                expect(TokenKind::Assign);
                Init = parseExpr();
            }
            else
            {
                const ast::BindingName Name = parseBindingName();
                Target = Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, Name, {}, Name.Span});
                if (match(TokenKind::Colon))
                {
                    AnnotatedType = parseType();
                    if (match(TokenKind::Assign))
                    {
                        Init = parseExpr();
                    }
                }
                else if (match(TokenKind::Assign))
                {
                    Init = parseExpr();
                }
                else
                {
                    reportExpected("':' or '='");
                }
            }
            Bindings.push_back(ast::VarBinding{Target, AnnotatedType, Init, spanFrom(BindStart)});
            if (!match(TokenKind::Comma))
            {
                break;
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::VarDecl>(Slot, Modifiers, Mut, Ast.copySpan(Bindings), spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseFuncDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, bool IsMethod, bool AllowBodyless)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        const ast::DeclName Name = parseDeclName();
        const SourceRange ParamOpen = peek().Span;
        expect(TokenKind::LParen);
        bool HasSelfParam = false;
        ast::SelfParam Receiver;
        ast::ParamList Params;
        if (IsMethod && !Modifiers.IsStatic)
        {
            HasSelfParam = true;
            const SourceLocation SelfStart = peek().Span.getBegin();
            const ast::ParamModifierKind SelfMod = parseOptionalParamModifier();
            const bool FoundSelf = expect(TokenKind::KwSelf);
            Receiver = ast::SelfParam{SelfMod, spanFrom(SelfStart)};
            if (FoundSelf)
            {
                if (match(TokenKind::Comma) && !check(TokenKind::RParen))
                {
                    Params = parseParamList();
                }
            }
            else
            {
                while (!atEnd() && !check(TokenKind::RParen) && !check(TokenKind::LBrace) && !check(TokenKind::Semicolon))
                {
                    advance();
                }
            }
        }
        else if (!check(TokenKind::RParen))
        {
            Params = parseParamList();
        }
        expectClosing(TokenKind::RParen, ParamOpen);
        expect(TokenKind::Arrow);
        ast::TypeNode* ReturnType = parseType();
        ast::BlockStmt* Body = nullptr;
        if (check(TokenKind::LBrace))
        {
            Body = parseBlock();
        }
        else if (match(TokenKind::Semicolon))
        {
            if (!AllowBodyless)
            {
                reportInvalidSyntax(previous().Span, "local function declaration", "local functions must provide a block body");
            }
        }
        else
        {
            reportExpected(AllowBodyless ? "'{' or ';'" : "'{'");
        }
        return Ast.make<ast::FuncDecl>(Slot, Modifiers, Name, HasSelfParam, Receiver, Params, ReturnType, Body, spanFrom(StartLoc));
    }

    std::span<ast::Decl* const> ParserImpl::parseDeclListUntilRBrace(ast::DeclSlotKind Slot)
    {
        std::vector<ast::Decl*> Members;
        while (!atEnd() && !check(TokenKind::RBrace))
        {
            const std::size_t Before = Cursor.progressStamp();
            if (Slot == ast::DeclSlotKind::TopLevel)
            {
                Members.push_back(parseTopLevelDecl());
            }
            else if (Slot == ast::DeclSlotKind::TypeMember)
            {
                Members.push_back(parseTypeMember());
            }
            else
            {
                Members.push_back(parseInterfaceMember());
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return Ast.copySpan(Members);
    }

    ast::Decl* ParserImpl::parseCompositeTypeCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, ast::CompositeTypeKind Kind, bool AllowBodyless)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        const ast::DeclName Name = parseDeclName();
        std::span<const ast::BaseType> Bases;
        if (check(TokenKind::Colon))
        {
            Bases = parseBaseClause();
        }
        bool HasBody = false;
        std::span<ast::Decl* const> Members;
        if (check(TokenKind::LBrace))
        {
            HasBody = true;
            const SourceRange BraceOpen = advance().Span;
            Members = parseDeclListUntilRBrace(ast::DeclSlotKind::TypeMember);
            expectClosing(TokenKind::RBrace, BraceOpen);
        }
        else if (match(TokenKind::Semicolon))
        {
            if (!AllowBodyless)
            {
                reportInvalidSyntax(previous().Span, "composite type declaration", "bodyless declaration is not permitted here");
            }
        }
        else
        {
            reportExpected("'{' or ';'");
        }
        return Ast.make<ast::CompositeTypeDecl>(Slot, Modifiers, Kind, Name, Bases, HasBody, Members, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseEnumCaseDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc)
    {
        advance();
        std::vector<ast::EnumVariant> Variants;
        while (!atEnd())
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation VarStart = peek().Span.getBegin();
            const ast::DeclName Name = parseDeclName();
            bool HasPayload = false;
            std::vector<ast::EnumPayloadField> Payload;
            if (check(TokenKind::LParen))
            {
                HasPayload = true;
                const SourceRange ParenOpen = advance().Span;
                if (!check(TokenKind::RParen))
                {
                    while (!atEnd())
                    {
                        const std::size_t FieldBefore = Cursor.progressStamp();
                        const SourceLocation FieldStart = peek().Span.getBegin();
                        if (check(TokenKind::Identifier) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::Colon))
                        {
                            const Token FieldNameToken = advance();
                            advance();
                            ast::TypeNode* FieldType = parseType();
                            Payload.push_back(ast::EnumPayloadField{true, ast::DeclName::makeIdentifier(internToken(FieldNameToken), FieldNameToken.Span), FieldType, false, spanFrom(FieldStart)});
                        }
                        else if (isAtSpliceStart())
                        {
                            ast::SpliceExpr* Splice = parseSpliceExpr();
                            const ast::DeclName FirstName = ast::DeclName::makeSplice(Splice, Splice->getSourceRange());
                            if (match(TokenKind::Colon))
                            {
                                ast::TypeNode* FieldType = parseType();
                                Payload.push_back(ast::EnumPayloadField{true, FirstName, FieldType, false, spanFrom(FieldStart)});
                            }
                            else
                            {
                                ast::TypeNode* FieldType = parseTypeFromFirstDeclName(FirstName);
                                const bool IsPack = match(TokenKind::Ellipsis);
                                Payload.push_back(ast::EnumPayloadField{false, {}, FieldType, IsPack, spanFrom(FieldStart)});
                            }
                        }
                        else
                        {
                            ast::TypeNode* FieldType = parseType();
                            const bool IsPack = match(TokenKind::Ellipsis);
                            Payload.push_back(ast::EnumPayloadField{false, {}, FieldType, IsPack, spanFrom(FieldStart)});
                        }
                        if (!match(TokenKind::Comma))
                        {
                            break;
                        }
                        if (check(TokenKind::RParen))
                        {
                            break;
                        }
                        if (Cursor.progressStamp() == FieldBefore)
                        {
                            advance();
                        }
                    }
                }
                expectClosing(TokenKind::RParen, ParenOpen);
            }
            ast::Expr* Discriminant = match(TokenKind::Assign) ? parseExpr() : nullptr;
            Variants.push_back(ast::EnumVariant{Name, HasPayload, Ast.copySpan(Payload), Discriminant, spanFrom(VarStart)});
            if (!match(TokenKind::Comma))
            {
                break;
            }
            if (check(TokenKind::Semicolon))
            {
                break;
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::EnumCaseDecl>(Attributes, Ast.copySpan(Variants), spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseInterfaceDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        const ast::DeclName Name = parseDeclName();
        std::span<const ast::BaseType> Bases;
        if (check(TokenKind::Colon))
        {
            Bases = parseBaseClause();
        }
        const SourceRange BraceOpen = peek().Span;
        std::span<ast::Decl* const> Members;
        if (expect(TokenKind::LBrace))
        {
            Members = parseDeclListUntilRBrace(ast::DeclSlotKind::InterfaceMember);
            expectClosing(TokenKind::RBrace, BraceOpen);
        }
        return Ast.make<ast::InterfaceDecl>(Slot, Modifiers, Name, Bases, Members, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseTypeAliasCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        const ast::DeclName Name = parseDeclName();
        expect(TokenKind::Assign);
        ast::Expr* Aliased = parseExpr();
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::TypeAliasDecl>(Slot, Modifiers, Name, Aliased, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseInterfaceAssocTypeCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        const ast::DeclName Name = parseDeclName();
        std::span<const ast::BaseType> Bases;
        if (check(TokenKind::Colon))
        {
            Bases = parseBaseClause();
        }
        ast::WhereClause* TrailingWhere = check(TokenKind::KwWhere) ? parseWhereClause() : nullptr;
        ast::Expr* DefaultExpr = match(TokenKind::Assign) ? parseExpr() : nullptr;
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::InterfaceAssocTypeDecl>(Modifiers, Name, Bases, TrailingWhere, DefaultExpr, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseAssocTypeBindingCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        const ast::DeclName Name = parseDeclName();
        expect(TokenKind::Assign);
        ast::Expr* TargetExpr = parseExpr();
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::AssocTypeBindingDecl>(Modifiers, Name, TargetExpr, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseExtendDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        ast::TypeNode* TargetType = parseType();
        std::span<const ast::BaseType> Bases;
        if (check(TokenKind::Colon))
        {
            Bases = parseBaseClause();
        }
        const SourceRange BraceOpen = peek().Span;
        std::span<ast::Decl* const> Members;
        if (expect(TokenKind::LBrace))
        {
            Members = parseDeclListUntilRBrace(ast::DeclSlotKind::TypeMember);
            expectClosing(TokenKind::RBrace, BraceOpen);
        }
        return Ast.make<ast::ExtendDecl>(Modifiers, TargetType, Bases, Members, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseAttributeDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        const SourceRange BracketOpen = peek().Span;
        expect(TokenKind::LBracket);
        const std::span<const ast::MetaOption> Options = parseMetaOptionList();
        expectClosing(TokenKind::RBracket, BracketOpen);
        const ast::DeclName Name = parseDeclName();
        bool HasParams = false;
        ast::ParamList Params;
        if (check(TokenKind::LParen))
        {
            HasParams = true;
            const SourceRange ParenOpen = advance().Span;
            if (!check(TokenKind::RParen))
            {
                Params = parseParamList();
            }
            expectClosing(TokenKind::RParen, ParenOpen);
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::AttributeDecl>(Modifiers, Options, Name, HasParams, Params, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseDecoratorDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        advance();
        const SourceRange BracketOpen = peek().Span;
        expect(TokenKind::LBracket);
        const std::span<const ast::MetaOption> Options = parseMetaOptionList();
        expectClosing(TokenKind::RBracket, BracketOpen);
        const ast::DeclName Name = parseDeclName();
        const SourceRange ParenOpen = peek().Span;
        expect(TokenKind::LParen);
        ast::ParamList Params;
        if (!check(TokenKind::RParen))
        {
            Params = parseParamList();
        }
        expectClosing(TokenKind::RParen, ParenOpen);
        expect(TokenKind::Arrow);
        ast::TypeNode* ReturnType = parseType();
        ast::BlockStmt* Body = parseBlock();
        return Ast.make<ast::DecoratorDecl>(Modifiers, Options, Name, Params, ReturnType, Body, spanFrom(StartLoc));
    }

    ast::DeclSpliceBranch ParserImpl::parseDeclSpliceBranch(ast::DeclSlotKind Slot)
    {
        if (check(TokenKind::Dollar) && !Cursor.isPreparsedSplice(0) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::LBrace))
        {
            const Token DollarToken = advance();
            if (!TokenCursor::areAdjacent(DollarToken, peek()))
            {
                reportAdjacency(SourceRange(DollarToken.Span.getBegin(), peek().Span.getEnd()), "'$' and '{' must be adjacent in splice branch");
            }
            const SourceRange BraceOpen = advance().Span;
            const SourceRange GroupOpen(DollarToken.Span.getBegin(), BraceOpen.getEnd());
            const std::span<ast::Decl* const> Decls = parseDeclListUntilRBrace(Slot);
            expectClosing(TokenKind::RBrace, GroupOpen);
            return ast::DeclSpliceBranch{false, Decls, nullptr, spanFrom(DollarToken.Span.getBegin())};
        }
        if (isAtSpliceStart())
        {
            auto* Splice = static_cast<ast::SpliceDecl*>(parseSpliceDecl(Slot));
            return ast::DeclSpliceBranch{true, {}, Splice, Splice->getSourceRange()};
        }
        reportExpected("'${ ... }' or '$(...);'");
        return ast::DeclSpliceBranch{false, {}, nullptr, currentSpan()};
    }

    ast::ComptimeDeclIf* ParserImpl::parseComptimeDeclIf(ast::DeclSlotKind Slot)
    {
        RecursionScope Guard(*this, "comptime if declaration");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::ComptimeDeclIf>(Slot, Ast.make<ast::ErrorExpr>(Span), ast::DeclSpliceBranch{false, {}, nullptr, Span}, ast::ComptimeDeclElse{}, Span);
        }
        const SourceLocation StartLoc = advance().Span.getBegin();
        expect(TokenKind::KwIf);
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        const ast::DeclSpliceBranch ThenBranch = parseDeclSpliceBranch(Slot);
        ast::ComptimeDeclElse ElseBranch;
        if (match(TokenKind::KwElse))
        {
            if (check(TokenKind::KwComptime) && !Cursor.isPreparsedSplice(1) && peek(1).is(TokenKind::KwIf))
            {
                ElseBranch.Kind = ast::ComptimeDeclElseKind::ComptimeIf;
                ElseBranch.ComptimeIf = parseComptimeDeclIf(Slot);
            }
            else
            {
                ElseBranch.Kind = ast::ComptimeDeclElseKind::Branch;
                ElseBranch.Branch = parseDeclSpliceBranch(Slot);
            }
        }
        return Ast.make<ast::ComptimeDeclIf>(Slot, Condition, ThenBranch, ElseBranch, spanFrom(StartLoc));
    }

    ast::ComptimeDeclMatchArm ParserImpl::parseComptimeDeclMatchArm(ast::DeclSlotKind Slot)
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        if (isAtSpliceStart())
        {
            ast::SpliceExpr* Splice = parseSpliceExpr();
            if (check(TokenKind::Semicolon))
            {
                auto* SpliceDeclNode = static_cast<ast::SpliceDecl*>(parseSpliceDeclFromSeed(Slot, Splice));
                return ast::ComptimeDeclMatchArm{true, SpliceDeclNode, nullptr, nullptr, ast::DeclSpliceBranch{}, spanFrom(StartLoc)};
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
            const ast::DeclSpliceBranch Body = parseDeclSpliceBranch(Slot);
            return ast::ComptimeDeclMatchArm{false, nullptr, Pat, Guard, Body, spanFrom(StartLoc)};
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
        const ast::DeclSpliceBranch Body = parseDeclSpliceBranch(Slot);
        return ast::ComptimeDeclMatchArm{false, nullptr, Pat, Guard, Body, spanFrom(StartLoc)};
    }

    ast::Decl* ParserImpl::parseComptimeDeclMatch(ast::DeclSlotKind Slot)
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        expect(TokenKind::KwMatch);
        const SourceRange ParenOpen = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Scrutinee = parseExpr();
        expectClosing(TokenKind::RParen, ParenOpen);
        const SourceRange BraceOpen = peek().Span;
        expect(TokenKind::LBrace);
        std::vector<ast::ComptimeDeclMatchArm> Arms;
        while (!atEnd() && !check(TokenKind::RBrace))
        {
            const std::size_t Before = Cursor.progressStamp();
            Arms.push_back(parseComptimeDeclMatchArm(Slot));
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        expectClosing(TokenKind::RBrace, BraceOpen);
        return Ast.make<ast::ComptimeDeclMatch>(Slot, Scrutinee, Ast.copySpan(Arms), spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseComptimeDeclFor(ast::DeclSlotKind Slot, core::Name Label, SourceRange LabelSpan, SourceLocation OverrideStart)
    {
        const SourceLocation ComptimeStart = advance().Span.getBegin();
        const SourceLocation StartLoc = OverrideStart.isValid() ? OverrideStart : ComptimeStart;
        expect(TokenKind::KwFor);
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        const ast::ForHeader Header = parseForHeader(false);
        expectClosing(TokenKind::RParen, OpenSpan);
        const ast::DeclSpliceBranch Body = parseDeclSpliceBranch(Slot);
        return Ast.make<ast::ComptimeDeclFor>(Slot, Header, Body, spanFrom(StartLoc), Label, LabelSpan);
    }

    ast::Decl* ParserImpl::parseComptimeBreakDecl(ast::DeclSlotKind Slot)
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
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::ComptimeBreakDecl>(Slot, Label, LabelSpan, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseComptimeContinueDecl(ast::DeclSlotKind Slot)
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
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::ComptimeContinueDecl>(Slot, Label, LabelSpan, spanFrom(StartLoc));
    }
} // namespace ink::frontend::parser::detail
