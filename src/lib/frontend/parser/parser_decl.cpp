#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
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
        return parseDeclWithPrefix(ast::DeclSlotKind::TopLevel, {}, {}, false, true);
    }

    ast::Decl* ParserImpl::parseTopLevelDecl()
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::TopLevel, {}, {}, false, false);
    }

    ast::Decl* ParserImpl::parseTypeMember()
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::TypeMember, {}, {}, false);
    }

    ast::Decl* ParserImpl::parseInterfaceMember()
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::InterfaceMember, {}, {}, false);
    }

    ast::Decl* ParserImpl::parseLocalDeclWithLeadingAttributes(std::span<const ast::Attribute> LeadingAttributes, SourceRange PrefixStart)
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::Local, LeadingAttributes, PrefixStart.getBegin(), true);
    }

    ast::Decl* ParserImpl::parseLocalDecl()
    {
        return parseDeclWithPrefix(ast::DeclSlotKind::Local, {}, {}, false);
    }

    std::span<ast::Decl* const> ParserImpl::parseDeclListUntilRBrace(ast::DeclSlotKind Slot)
    {
        std::vector<ast::Decl*> Items;
        while (!atEnd() && !check(TokenKind::RBrace))
        {
            const std::size_t Before = Cursor.progressStamp();
            if (Slot == ast::DeclSlotKind::TopLevel)
            {
                Items.push_back(parseTopLevelDecl());
            }
            else if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                Items.push_back(parseInterfaceMember());
            }
            else
            {
                Items.push_back(parseTypeMember());
            }
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return Ast.copySpan(Items);
    }

    ast::Decl* ParserImpl::parseImportDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc)
    {
        if (check(TokenKind::KwImport))
        {
            advance();
            std::vector<ast::DottedAsName> Targets;
            while (!atEnd() && !check(TokenKind::Semicolon))
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation ItemStart = peek().Span.getBegin();
                std::vector<core::Name> Segments;
                if (check(TokenKind::Identifier))
                {
                    Segments.push_back(internToken(advance()));
                    while (match(TokenKind::Dot))
                    {
                        if (check(TokenKind::Identifier))
                        {
                            Segments.push_back(internToken(advance()));
                        }
                        else
                        {
                            reportExpected("module identifier after '.'");
                            break;
                        }
                    }
                }
                else
                {
                    reportExpected("module path identifier");
                }
                const ast::DottedName Path{Ast.copySpan(Segments), spanFrom(ItemStart)};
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
                Targets.push_back(ast::DottedAsName{Path, Alias, spanFrom(ItemStart)});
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
            if (Targets.empty())
            {
                reportInvalidSyntax(spanFrom(StartLoc), "import declaration", "expected at least one module path after 'import'");
            }
            if (!expect(TokenKind::Semicolon))
            {
                synchronizeToDeclBoundary();
            }
            return Ast.make<ast::DirectImportDecl>(Attributes, Ast.copySpan(Targets), spanFrom(StartLoc));
        }

        // FromImportDecl ::= 'from' RelativeModule 'import' ImportTarget ';'
        advance();
        std::uint32_t RelativeDepth = 0;
        SourceRange RelativePrefixSpan;
        if (check(TokenKind::Dot) || check(TokenKind::DotDot) || check(TokenKind::Ellipsis))
        {
            const SourceLocation PrefixStart = peek().Span.getBegin();
            Token PrevDot;
            bool HasPrevDot = false;
            while (check(TokenKind::Dot) || check(TokenKind::DotDot) || check(TokenKind::Ellipsis))
            {
                if (HasPrevDot && !TokenCursor::areAdjacent(PrevDot, peek()))
                {
                    reportAdjacency(SourceRange(PrevDot.Span.getBegin(), peek().Span.getEnd()), "relative import prefix dots must be adjacent");
                }
                const Token Tok = advance();
                PrevDot = Tok;
                HasPrevDot = true;
                if (Tok.is(TokenKind::Dot))
                {
                    RelativeDepth += 1;
                }
                else if (Tok.is(TokenKind::DotDot))
                {
                    RelativeDepth += 2;
                }
                else
                {
                    RelativeDepth += 3;
                }
            }
            RelativePrefixSpan = spanFrom(PrefixStart);
        }
        std::vector<core::Name> Segments;
        SourceRange ModulePathSpan;
        if (check(TokenKind::Identifier))
        {
            const SourceLocation PathStart = peek().Span.getBegin();
            Segments.push_back(internToken(advance()));
            while (match(TokenKind::Dot))
            {
                if (check(TokenKind::Identifier))
                {
                    Segments.push_back(internToken(advance()));
                }
                else
                {
                    reportExpected("module identifier after '.'");
                    break;
                }
            }
            ModulePathSpan = spanFrom(PathStart);
        }
        else if (RelativeDepth == 0)
        {
            reportExpected("module path or relative dot prefix after 'from'");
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
            while (!atEnd() && !check(TokenKind::Semicolon))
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
                    reportExpected("imported symbol identifier");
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
                if (check(TokenKind::Semicolon))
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
                reportInvalidSyntax(spanFrom(StartLoc), "from-import declaration", "expected '*' or at least one imported symbol after 'import'");
            }
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        const ast::DottedName ModulePath{Ast.copySpan(Segments), ModulePathSpan};
        return Ast.make<ast::FromImportDecl>(Attributes, RelativeDepth, RelativePrefixSpan, ModulePath, IsWildcard, Ast.copySpan(Items), spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseEnumCaseDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc)
    {
        const Token CaseToken = advance();
        const TokenIntroducer CaseIntro = introducerFromToken(CaseToken);
        std::vector<ast::EnumVariant> Variants;
        while (!atEnd() && !check(TokenKind::Semicolon))
        {
            const std::size_t Before = Cursor.progressStamp();
            const SourceLocation VarStart = peek().Span.getBegin();
            TokenIntroducer VariantIntro;
            const ast::DeclName Name = parseDeclName(&VariantIntro);
            ast::Expr* Discriminant = nullptr;
            if (match(TokenKind::Assign))
            {
                Discriminant = parseExpr();
            }
            Variants.push_back(ast::EnumVariant{Name, Discriminant, VariantIntro.Source, VariantIntro.Span, VariantIntro.Ordinal, spanFrom(VarStart)});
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
        return Ast.make<ast::EnumCaseDecl>(Attributes, Ast.copySpan(Variants), CaseIntro.Source, CaseIntro.Span, CaseIntro.Ordinal, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseSpliceDecl(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, SourceLocation OverrideStart)
    {
        ast::SpliceExpr* Splice = parseSpliceExpr();
        return parseSpliceDeclFromSeed(Slot, Splice, Attributes, OverrideStart);
    }

    ast::Decl* ParserImpl::parseSpliceDeclFromSeed(ast::DeclSlotKind Slot, ast::SpliceExpr* Seed, std::span<const ast::Attribute> Attributes, SourceLocation OverrideStart)
    {
        const SourceLocation StartLoc = OverrideStart.isValid() ? OverrideStart : Seed->getSourceRange().getBegin();
        bool IsPack = false;
        std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
        if (check(TokenKind::Ellipsis))
        {
            const Token EllipsisToken = advance();
            IsPack = true;
            PackOrdinal = EllipsisToken.PrePruneOrdinal;
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::SpliceDecl>(Slot, Attributes, Seed, IsPack, PackOrdinal, spanFrom(StartLoc));
    }

    void ParserImpl::parseFuncModifiersInto(ast::DeclModifiers& Modifiers, std::string_view ContextName, bool AllowStandaloneComptime)
    {
        // FuncModifiers ::= 'comptime' | CoroutineModifiers
        // CoroutineModifiers ::= ('async' 'comptime'? | 'comptime' 'async') 'generator'? | 'comptime'? 'generator'
        while (check(TokenKind::KwComptime) || check(TokenKind::KwAsync) || check(TokenKind::KwGenerator))
        {
            const Token Mod = advance();
            if (Mod.is(TokenKind::KwComptime))
            {
                if (Modifiers.IsComptime)
                {
                    reportInvalidModifier(Mod.Span, std::string(ContextName), "duplicate 'comptime' modifier");
                }
                else if (Modifiers.IsGenerator)
                {
                    reportInvalidModifier(Mod.Span, std::string(ContextName), "'comptime' must precede 'generator'");
                }
                Modifiers.IsComptime = true;
                Modifiers.ComptimeSpan = Mod.Span;
            }
            else if (Mod.is(TokenKind::KwAsync))
            {
                if (Modifiers.IsAsync)
                {
                    reportInvalidModifier(Mod.Span, std::string(ContextName), "duplicate 'async' modifier");
                }
                else if (Modifiers.IsGenerator)
                {
                    reportInvalidModifier(Mod.Span, std::string(ContextName), "'async' must precede 'generator'");
                }
                Modifiers.IsAsync = true;
                Modifiers.AsyncSpan = Mod.Span;
            }
            else if (Mod.is(TokenKind::KwGenerator))
            {
                if (Modifiers.IsGenerator)
                {
                    reportInvalidModifier(Mod.Span, std::string(ContextName), "duplicate 'generator' modifier");
                }
                Modifiers.IsGenerator = true;
                Modifiers.GeneratorSpan = Mod.Span;
            }
        }
        if (!AllowStandaloneComptime && Modifiers.IsComptime && !Modifiers.IsAsync && !Modifiers.IsGenerator)
        {
            reportInvalidModifier(Modifiers.ComptimeSpan, std::string(ContextName), "standalone 'comptime' modifier is not allowed on interface methods");
        }
    }

    void ParserImpl::validateDeclModifiers(ast::DeclSlotKind Slot, std::string_view ConstructName, const ast::DeclModifiers& Modifiers, bool AllowAttributes, bool AllowDecorators, bool AllowTemplate, bool AllowVisibility, bool AllowStatic, bool AllowComptime, bool AllowCoroutine, bool ComptimeRequiresStatic)
    {
        (void)Slot;
        const std::string ContextName(ConstructName);
        if (!AllowAttributes && !Modifiers.Attributes.empty())
        {
            reportInvalidModifier(Modifiers.Attributes.front().Span, ContextName, "attributes are not allowed on " + ContextName);
        }
        if (!AllowDecorators && !Modifiers.Decorators.empty())
        {
            reportInvalidModifier(Modifiers.Decorators.front().Span, ContextName, "decorators are not allowed on " + ContextName);
        }
        if (!AllowTemplate && Modifiers.Template != nullptr)
        {
            reportInvalidModifier(Modifiers.Template->Span, ContextName, "'template' header is not allowed on " + ContextName);
        }
        if (!AllowVisibility && Modifiers.Visibility != ast::VisibilityKind::Default)
        {
            reportInvalidModifier(Modifiers.VisibilitySpan, ContextName, "visibility modifier is not allowed on " + ContextName);
        }
        if (!AllowStatic && Modifiers.IsStatic)
        {
            reportInvalidModifier(Modifiers.StaticSpan, ContextName, "'static' is not allowed on " + ContextName);
        }
        if (!AllowComptime && Modifiers.IsComptime)
        {
            reportInvalidModifier(Modifiers.ComptimeSpan, ContextName, "'comptime' is not allowed on " + ContextName);
        }
        if (!AllowCoroutine && Modifiers.IsAsync)
        {
            reportInvalidModifier(Modifiers.AsyncSpan, ContextName, "'async' is not allowed on " + ContextName);
        }
        if (!AllowCoroutine && Modifiers.IsGenerator)
        {
            reportInvalidModifier(Modifiers.GeneratorSpan, ContextName, "'generator' is not allowed on " + ContextName);
        }
        if (ComptimeRequiresStatic && Modifiers.IsComptime && !Modifiers.IsStatic)
        {
            reportInvalidModifier(Modifiers.ComptimeSpan, ContextName, "'comptime' member variable requires 'static'");
        }
    }

    ast::Decl* ParserImpl::parseDeclWithPrefix(ast::DeclSlotKind Slot, std::span<const ast::Attribute> InitialAttributes, SourceLocation InitialStart, bool HasInitialAttributes, bool AllowImport)
    {
        RecursionScope Guard(*this, "declaration");
        if (!Guard)
        {
            return Ast.make<ast::ErrorDecl>(currentSpan());
        }
        const SourceLocation StartLoc = HasInitialAttributes ? InitialStart : peek().Span.getBegin();

        // Parse declaration prefix in strict grammar order: TemplateHeader? Decorator* Attribute* Visibility?
        // Record first-seen positions of template, '@', '#' and diagnose out-of-order occurrences without reordering.
        ast::DeclModifiers Modifiers;
        std::vector<ast::Decorator> Decorators;
        std::vector<ast::Attribute> Attributes(InitialAttributes.begin(), InitialAttributes.end());

        SourceRange FirstTemplateSpan;
        SourceRange FirstDecoratorSpan;
        SourceRange FirstAttributeSpan = Attributes.empty() ? SourceRange{} : Attributes.front().Span;
        bool SeenPrefix = !Attributes.empty();

        if (!HasInitialAttributes)
        {
            if (check(TokenKind::KwTemplate))
            {
                FirstTemplateSpan = peek().Span;
                Modifiers.Template = parseTemplateHeader();
                SeenPrefix = true;
            }
            if (check(TokenKind::At))
            {
                FirstDecoratorSpan = peek().Span;
                const std::span<const ast::Decorator> Parsed = parseDecorators();
                Decorators.insert(Decorators.end(), Parsed.begin(), Parsed.end());
                SeenPrefix = true;
            }
            if (check(TokenKind::Hash))
            {
                FirstAttributeSpan = peek().Span;
                const std::span<const ast::Attribute> Parsed = parseAttributes();
                Attributes.insert(Attributes.end(), Parsed.begin(), Parsed.end());
                SeenPrefix = true;
            }
            if (check(TokenKind::KwPublic) || check(TokenKind::KwPrivate))
            {
                const Token VisToken = advance();
                Modifiers.Visibility = VisToken.is(TokenKind::KwPublic) ? ast::VisibilityKind::Public : ast::VisibilityKind::Private;
                Modifiers.VisibilitySpan = VisToken.Span;
                SeenPrefix = true;
            }
        }

        // Recover cleanly from misplaced or duplicate prefix elements while reporting exact ordering diagnostics.
        while (check(TokenKind::KwTemplate) || check(TokenKind::At) || check(TokenKind::Hash) || check(TokenKind::KwPublic) || check(TokenKind::KwPrivate))
        {
            if (check(TokenKind::KwTemplate))
            {
                const SourceRange Loc = peek().Span;
                if (Modifiers.Template != nullptr)
                {
                    reportInvalidModifier(Loc, "declaration prefix", "duplicate 'template' header");
                }
                else
                {
                    reportInvalidModifier(Loc, "declaration prefix", "'template' header must precede decorators, attributes, and visibility");
                }
                ast::TemplateHeader* Extra = parseTemplateHeader();
                if (Modifiers.Template == nullptr)
                {
                    Modifiers.Template = Extra;
                }
                SeenPrefix = true;
            }
            else if (check(TokenKind::At))
            {
                const SourceRange Loc = peek().Span;
                if (Modifiers.Visibility != ast::VisibilityKind::Default)
                {
                    reportInvalidModifier(Loc, "declaration prefix", "decorators must precede visibility");
                }
                else if (FirstAttributeSpan.isValid())
                {
                    reportInvalidModifier(Loc, "declaration prefix", "decorators must precede attributes");
                }
                const std::span<const ast::Decorator> Extra = parseDecorators();
                Decorators.insert(Decorators.end(), Extra.begin(), Extra.end());
                SeenPrefix = true;
            }
            else if (check(TokenKind::Hash))
            {
                const SourceRange Loc = peek().Span;
                reportInvalidModifier(Loc, "declaration prefix", "attributes must precede visibility");
                const std::span<const ast::Attribute> Extra = parseAttributes();
                Attributes.insert(Attributes.end(), Extra.begin(), Extra.end());
                SeenPrefix = true;
            }
            else
            {
                const Token VisToken = advance();
                reportInvalidModifier(VisToken.Span, "declaration prefix", "duplicate visibility modifier");
                SeenPrefix = true;
            }
        }
        (void)FirstTemplateSpan;
        (void)FirstDecoratorSpan;

        Modifiers.Decorators = Ast.copySpan(Decorators);
        Modifiers.Attributes = Ast.copySpan(Attributes);

        // Dispatch constructs that accept only Attribute* (or no prefix at all) before parsing static/func modifiers.
        if (AllowImport && Slot == ast::DeclSlotKind::TopLevel && (check(TokenKind::KwImport) || check(TokenKind::KwFrom)))
        {
            validateDeclModifiers(Slot, "import declaration", Modifiers, true, false, false, false, false, false, false);
            return parseImportDecl(Modifiers.Attributes, StartLoc);
        }
        if (Slot == ast::DeclSlotKind::TypeMember && check(TokenKind::KwCase))
        {
            validateDeclModifiers(Slot, "enum case declaration", Modifiers, true, false, false, false, false, false, false);
            return parseEnumCaseDecl(Modifiers.Attributes, StartLoc);
        }
        if (Slot != ast::DeclSlotKind::Local)
        {
            if (isAtSpliceExpr(0) || (check(TokenKind::Dollar) && checkAt(1, TokenKind::LParen)))
            {
                validateDeclModifiers(Slot, "splice declaration", Modifiers, true, false, false, false, false, false, false);
                return parseSpliceDecl(Slot, Modifiers.Attributes, StartLoc);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwIf))
            {
                validateDeclModifiers(Slot, "comptime if declaration", Modifiers, true, false, false, false, false, false, false);
                return parseComptimeDeclIf(Slot, Modifiers.Attributes, StartLoc);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwFor))
            {
                validateDeclModifiers(Slot, "comptime for declaration", Modifiers, true, false, false, false, false, false, false);
                return parseComptimeDeclFor(Slot, Modifiers.Attributes, {}, StartLoc);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::LBrace))
            {
                validateDeclModifiers(Slot, "comptime block declaration", Modifiers, true, false, false, false, false, false, false);
                advance();
                ast::BlockStmt* Body = parseBlock();
                return Ast.make<ast::ComptimeBlockDecl>(Slot, Modifiers.Attributes, Body, spanFrom(StartLoc));
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwBreak))
            {
                validateDeclModifiers(Slot, "comptime break declaration", Modifiers, false, false, false, false, false, false, false);
                return parseComptimeBreakDecl(Slot);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwContinue))
            {
                validateDeclModifiers(Slot, "comptime continue declaration", Modifiers, false, false, false, false, false, false, false);
                return parseComptimeContinueDecl(Slot);
            }
            const std::optional<CursorItem> AfterLabel = peekAfterDeclName(0);
            if (AfterLabel.has_value() && AfterLabel->isToken(TokenKind::Colon))
            {
                validateDeclModifiers(Slot, "comptime for declaration", Modifiers, true, false, false, false, false, false, false);
                const ast::DeclName Label = parseDeclName();
                expect(TokenKind::Colon);
                if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwFor))
                {
                    return parseComptimeDeclFor(Slot, Modifiers.Attributes, Label, StartLoc);
                }
                reportExpected("'comptime for' after declaration label");
                synchronizeToSlotBoundary(Slot);
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
        }

        // Parse optional 'static' modifier (valid on member variables and static methods).
        if (check(TokenKind::KwStatic))
        {
            const Token StaticToken = advance();
            Modifiers.IsStatic = true;
            Modifiers.StaticSpan = StaticToken.Span;
            SeenPrefix = true;
        }

        // Dispatch variable/constant declarations ('comptime'? ('var' | 'const')).
        if ((check(TokenKind::KwComptime) && (checkAt(1, TokenKind::KwVar) || checkAt(1, TokenKind::KwConst))) || check(TokenKind::KwVar) || check(TokenKind::KwConst))
        {
            if (check(TokenKind::KwComptime))
            {
                const Token ComptimeToken = advance();
                Modifiers.IsComptime = true;
                Modifiers.ComptimeSpan = ComptimeToken.Span;
                SeenPrefix = true;
            }
            if (SeenPrefix)
            {
                Modifiers.Span = spanFrom(StartLoc);
            }
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                reportInvalidSyntax(peek().Span, "interface member", "variable declarations are not allowed in interface bodies");
                synchronizeToDeclBoundary();
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            if (Slot == ast::DeclSlotKind::TopLevel)
            {
                validateDeclModifiers(Slot, "top-level variable declaration", Modifiers, true, true, false, true, false, true, false, false);
                return parseVarDeclCore(Slot, Modifiers, true);
            }
            if (Slot == ast::DeclSlotKind::TypeMember)
            {
                validateDeclModifiers(Slot, "member variable declaration", Modifiers, true, true, false, true, true, true, false, true);
                return parseVarDeclCore(Slot, Modifiers, true);
            }
            validateDeclModifiers(Slot, "local variable declaration", Modifiers, false, false, false, false, false, true, false, false);
            return parseVarDeclCore(Slot, Modifiers, false);
        }

        // Dispatch function/method declarations (FuncModifiers? 'func' ...).
        if (check(TokenKind::KwFunc) || isAtFuncModifierSequence(0))
        {
            const bool AllowStandaloneComptime = Slot != ast::DeclSlotKind::InterfaceMember;
            const std::string_view FuncContext = Slot == ast::DeclSlotKind::InterfaceMember ? "interface method declaration" : "function declaration";
            if (!check(TokenKind::KwFunc))
            {
                parseFuncModifiersInto(Modifiers, FuncContext, AllowStandaloneComptime);
                SeenPrefix = true;
            }
            if (SeenPrefix)
            {
                Modifiers.Span = spanFrom(StartLoc);
            }
            if (Slot == ast::DeclSlotKind::TopLevel)
            {
                validateDeclModifiers(Slot, "top-level function declaration", Modifiers, true, true, true, true, false, true, true);
                return parseFuncDeclCore(Slot, Modifiers, false, true, true);
            }
            if (Slot == ast::DeclSlotKind::TypeMember)
            {
                if (Modifiers.IsStatic)
                {
                    validateDeclModifiers(Slot, "static method declaration", Modifiers, true, true, true, true, true, true, true);
                    return parseFuncDeclCore(Slot, Modifiers, false, false, false);
                }
                validateDeclModifiers(Slot, "instance method declaration", Modifiers, true, true, true, true, false, true, true);
                return parseFuncDeclCore(Slot, Modifiers, true, false, false);
            }
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                validateDeclModifiers(Slot, "interface method declaration", Modifiers, true, true, false, false, false, true, true);
                return parseFuncDeclCore(Slot, Modifiers, true, true, false);
            }
            validateDeclModifiers(Slot, "local function declaration", Modifiers, true, true, true, false, false, true, true);
            return parseFuncDeclCore(Slot, Modifiers, false, false, false);
        }

        // Remaining declarations do not allow comptime/async/generator; consume stray modifier keywords for cleaner recovery.
        while (check(TokenKind::KwComptime) || check(TokenKind::KwAsync) || check(TokenKind::KwGenerator))
        {
            const Token Mod = advance();
            if (Mod.is(TokenKind::KwComptime))
            {
                Modifiers.IsComptime = true;
                Modifiers.ComptimeSpan = Mod.Span;
            }
            else if (Mod.is(TokenKind::KwAsync))
            {
                Modifiers.IsAsync = true;
                Modifiers.AsyncSpan = Mod.Span;
            }
            else
            {
                Modifiers.IsGenerator = true;
                Modifiers.GeneratorSpan = Mod.Span;
            }
            SeenPrefix = true;
        }
        if (SeenPrefix)
        {
            Modifiers.Span = spanFrom(StartLoc);
        }

        if (Slot == ast::DeclSlotKind::InterfaceMember)
        {
            reportUnexpected("interface body");
            synchronizeToDeclBoundary();
            return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
        }

        const bool AllowVis = Slot == ast::DeclSlotKind::TopLevel || Slot == ast::DeclSlotKind::TypeMember;
        if (check(TokenKind::KwStruct))
        {
            validateDeclModifiers(Slot, "struct declaration", Modifiers, true, true, true, AllowVis, false, false, false);
            return parseCompositeTypeCore(Slot, Modifiers, ast::CompositeTypeKind::Struct, Slot == ast::DeclSlotKind::TopLevel);
        }
        if (check(TokenKind::KwClass))
        {
            validateDeclModifiers(Slot, "class declaration", Modifiers, true, true, true, AllowVis, false, false, false);
            return parseCompositeTypeCore(Slot, Modifiers, ast::CompositeTypeKind::Class, false);
        }
        if (check(TokenKind::KwUnion))
        {
            validateDeclModifiers(Slot, "union declaration", Modifiers, true, true, true, AllowVis, false, false, false);
            return parseCompositeTypeCore(Slot, Modifiers, ast::CompositeTypeKind::Union, Slot == ast::DeclSlotKind::TopLevel);
        }
        if (check(TokenKind::KwEnum))
        {
            validateDeclModifiers(Slot, "enum declaration", Modifiers, true, true, true, AllowVis, false, false, false);
            return parseCompositeTypeCore(Slot, Modifiers, ast::CompositeTypeKind::Enum, false);
        }
        if (check(TokenKind::KwInterface))
        {
            validateDeclModifiers(Slot, "interface declaration", Modifiers, true, true, true, AllowVis, false, false, false);
            return parseInterfaceDeclCore(Slot, Modifiers);
        }
        if (check(TokenKind::KwUsing))
        {
            validateDeclModifiers(Slot, "type alias declaration", Modifiers, true, true, true, AllowVis, false, false, false);
            return parseTypeAliasCore(Slot, Modifiers);
        }
        if (Slot == ast::DeclSlotKind::TopLevel && check(TokenKind::KwExtend))
        {
            validateDeclModifiers(Slot, "extend declaration", Modifiers, true, true, true, false, false, false, false);
            return parseExtendDeclCore(Modifiers);
        }
        if (Slot == ast::DeclSlotKind::TopLevel && check(TokenKind::KwAttribute))
        {
            validateDeclModifiers(Slot, "attribute declaration", Modifiers, true, false, true, true, false, false, false);
            return parseAttributeDeclCore(Modifiers);
        }
        if (Slot == ast::DeclSlotKind::TopLevel && check(TokenKind::KwDecorator))
        {
            validateDeclModifiers(Slot, "decorator declaration", Modifiers, false, false, true, true, false, false, false);
            return parseDecoratorDeclCore(Modifiers);
        }

        reportUnexpected(std::string(ast::declSlotKindName(Slot)) + " declaration");
        synchronizeToSlotBoundary(Slot);
        return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseVarDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, bool IsTypedOnly)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const Token MutToken = advance();
        const TokenIntroducer VarIntro = introducerFromToken(MutToken);
        const ast::MutabilityKind Mutability = MutToken.is(TokenKind::KwConst) ? ast::MutabilityKind::Const : ast::MutabilityKind::Var;
        std::vector<ast::VarBinding> Bindings;
        if (IsTypedOnly)
        {
            const SourceLocation BindStart = peek().Span.getBegin();
            TokenIntroducer NameIntro;
            const ast::DeclName Name = parseDeclName(&NameIntro);
            auto* Target = Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingTargetKind::Name, ast::BindingName::fromDeclName(Name), {}, NameIntro.Source, NameIntro.Span, NameIntro.Ordinal, Name.Span});
            expect(TokenKind::Colon);
            ast::TypeNode* Type = parseType();
            ast::Expr* Init = match(TokenKind::Assign) ? parseExpr() : nullptr;
            Bindings.push_back(ast::VarBinding{Target, Type, Init, NameIntro.Source, NameIntro.Span, NameIntro.Ordinal, spanFrom(BindStart)});
            if (check(TokenKind::Comma))
            {
                reportInvalidSyntax(peek().Span, "typed variable declaration", "multiple bindings are not allowed in top-level or member variable declarations");
                synchronizeToSlotBoundary(Slot);
                return Ast.make<ast::VarDecl>(Slot, Modifiers, Mutability, Ast.copySpan(Bindings), VarIntro.Source, VarIntro.Span, VarIntro.Ordinal, spanFrom(StartLoc));
            }
        }
        else
        {
            while (!atEnd())
            {
                const std::size_t Before = Cursor.progressStamp();
                const SourceLocation BindStart = peek().Span.getBegin();
                ast::BindingTarget* Target = parseBindingTarget();
                ast::TypeNode* Type = match(TokenKind::Colon) ? parseType() : nullptr;
                ast::Expr* Init = match(TokenKind::Assign) ? parseExpr() : nullptr;
                const bool IsDiscard = Target->Kind == ast::BindingTargetKind::Name && Target->Name.Kind == ast::BindingNameKind::Discard;
                if (Target->Kind == ast::BindingTargetKind::Tuple && Init == nullptr)
                {
                    reportInvalidSyntax(spanFrom(BindStart), "variable declaration", "tuple destructuring binding requires an initializer '= expr'");
                }
                else if (IsDiscard && Init == nullptr)
                {
                    reportInvalidSyntax(spanFrom(BindStart), "variable declaration", "discard binding '_' requires an initializer '= expr'");
                }
                else if (Type == nullptr && Init == nullptr)
                {
                    reportInvalidSyntax(spanFrom(BindStart), "variable declaration", "variable binding requires ': Type' or '= expr'");
                }
                Bindings.push_back(ast::VarBinding{Target, Type, Init, Target->IntroducerSource, Target->IntroducerSpan, Target->DeclarationTokenOrdinal, spanFrom(BindStart)});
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
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::VarDecl>(Slot, Modifiers, Mutability, Ast.copySpan(Bindings), VarIntro.Source, VarIntro.Span, VarIntro.Ordinal, spanFrom(StartLoc));
    }

    void ParserImpl::parseInstanceMethodName(ast::TypeNode*& OutQualifier, ast::DeclName& OutName)
    {
        if (!Cursor.hasInstanceMethodQualifierDot())
        {
            OutQualifier = nullptr;
            OutName = parseDeclName();
            return;
        }
        const SourceLocation QualStart = peek().Span.getBegin();
        if (check(TokenKind::LParen))
        {
            const SourceRange OpenSpan = advance().Span;
            ast::Expr* Inner = parseExpr();
            expectClosing(TokenKind::RParen, OpenSpan);
            const std::span<const ast::TypeSegmentSuffix> HeadSuffixes = parseTypeSegmentSuffixes();
            SourceLocation QualEnd = previous().Span.getEnd();
            std::vector<ast::TypeSegment> TailSegments;
            expect(TokenKind::Dot);
            while (true)
            {
                const SourceLocation SegStart = peek().Span.getBegin();
                const ast::DeclName SegName = parseDeclName();
                if (Cursor.hasDotAfterTypeSegmentSuffixes())
                {
                    const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
                    QualEnd = previous().Span.getEnd();
                    TailSegments.push_back(ast::TypeSegment{false, nullptr, SegName, Suffixes, spanFrom(SegStart)});
                    expect(TokenKind::Dot);
                    continue;
                }
                OutQualifier = Ast.make<ast::ParenType>(Inner, HeadSuffixes, Ast.copySpan(TailSegments), SourceRange(QualStart, QualEnd));
                OutName = SegName;
                return;
            }
        }

        std::vector<ast::TypeSegment> Segments;
        Segments.push_back(parseTypeHeadSegment());
        SourceLocation QualEnd = previous().Span.getEnd();
        expect(TokenKind::Dot);
        while (true)
        {
            const SourceLocation SegStart = peek().Span.getBegin();
            const ast::DeclName SegName = parseDeclName();
            if (Cursor.hasDotAfterTypeSegmentSuffixes())
            {
                const std::span<const ast::TypeSegmentSuffix> Suffixes = parseTypeSegmentSuffixes();
                QualEnd = previous().Span.getEnd();
                Segments.push_back(ast::TypeSegment{false, nullptr, SegName, Suffixes, spanFrom(SegStart)});
                expect(TokenKind::Dot);
                continue;
            }
            OutQualifier = Ast.make<ast::NamedType>(Ast.copySpan(Segments), SourceRange(QualStart, QualEnd));
            OutName = SegName;
            return;
        }
    }

    ast::Decl* ParserImpl::parseFuncDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, bool IsInstanceMethod, bool AllowBodyless, bool AllowCVariadic)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const Token FuncToken = advance();
        const TokenIntroducer FuncIntro = introducerFromToken(FuncToken);
        ast::TypeNode* ExplicitInterfaceQualifier = nullptr;
        ast::DeclName Name;
        if (IsInstanceMethod && Slot == ast::DeclSlotKind::TypeMember)
        {
            parseInstanceMethodName(ExplicitInterfaceQualifier, Name);
        }
        else
        {
            Name = parseDeclName();
        }
        const SourceRange ParenOpen = peek().Span;
        bool HasSelfParam = false;
        ast::SelfParam Receiver;
        ast::ParamList Params;
        if (expect(TokenKind::LParen))
        {
            if (IsInstanceMethod)
            {
                const SourceLocation SelfStart = peek().Span.getBegin();
                Receiver.Modifier = parseOptionalRefModifier();
                const Token SelfTok = peek();
                if (expect(TokenKind::KwSelf))
                {
                    Receiver.IntroducerSource = Source;
                    Receiver.IntroducerSpan = SelfTok.Span;
                    Receiver.DeclarationTokenOrdinal = SelfTok.PrePruneOrdinal;
                }
                Receiver.Span = spanFrom(SelfStart);
                HasSelfParam = true;
                if (match(TokenKind::Comma) && !check(TokenKind::RParen))
                {
                    Params = parseParamList(false);
                }
            }
            else if (!check(TokenKind::RParen))
            {
                Params = parseParamList(AllowCVariadic);
            }
            expectClosing(TokenKind::RParen, ParenOpen);
        }
        expect(TokenKind::Arrow);
        ast::TypeNode* ReturnType = parseType();
        ast::BlockStmt* Body = nullptr;
        if (check(TokenKind::LBrace))
        {
            Body = parseBlock();
        }
        else if (AllowBodyless && match(TokenKind::Semicolon))
        {
            // Extern, forward, or abstract interface declaration without body.
        }
        else if (AllowBodyless)
        {
            reportExpected("'{' or ';'");
            synchronizeToSlotBoundary(Slot);
        }
        else
        {
            if (match(TokenKind::Semicolon))
            {
                reportInvalidSyntax(previous().Span, "function declaration", "function body '{ ... }' is required in this declaration slot");
            }
            else
            {
                reportExpected("'{' for function body");
                synchronizeToSlotBoundary(Slot);
            }
        }
        return Ast.make<ast::FuncDecl>(Slot, Modifiers, ExplicitInterfaceQualifier, Name, HasSelfParam, Receiver, Params, ReturnType, Body, FuncIntro.Source, FuncIntro.Span, FuncIntro.Ordinal, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseCompositeTypeCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, ast::CompositeTypeKind Kind, bool AllowBodyless)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const Token KeywordToken = advance();
        const TokenIntroducer Intro = introducerFromToken(KeywordToken);
        const ast::DeclName Name = parseDeclName();
        std::span<const ast::BaseItem> Bases;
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
        else if (AllowBodyless && match(TokenKind::Semicolon))
        {
            HasBody = false;
        }
        else if (AllowBodyless)
        {
            reportExpected("'{' or ';'");
            synchronizeToSlotBoundary(Slot);
        }
        else
        {
            if (match(TokenKind::Semicolon))
            {
                reportInvalidSyntax(previous().Span, std::string(ast::compositeTypeKindName(Kind)) + " declaration", "type body '{ ... }' is required");
            }
            else
            {
                reportExpected("'{' for type body");
                synchronizeToSlotBoundary(Slot);
            }
        }
        return Ast.make<ast::CompositeTypeDecl>(Slot, Modifiers, Kind, Name, Bases, HasBody, Members, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseInterfaceDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const Token KeywordToken = advance();
        const TokenIntroducer Intro = introducerFromToken(KeywordToken);
        const ast::DeclName Name = parseDeclName();
        std::span<const ast::BaseItem> Bases;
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
        return Ast.make<ast::InterfaceDecl>(Slot, Modifiers, Name, Bases, Members, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseTypeAliasCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const Token KeywordToken = advance();
        const TokenIntroducer Intro = introducerFromToken(KeywordToken);
        const ast::DeclName Name = parseDeclName();
        expect(TokenKind::Assign);
        ast::Expr* AliasedExpr = parseExpr();
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::TypeAliasDecl>(Slot, Modifiers, Name, AliasedExpr, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseExtendDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const Token KeywordToken = advance();
        const TokenIntroducer Intro = introducerFromToken(KeywordToken);
        ast::TypeNode* TargetType = parseType();
        const SourceRange BraceOpen = peek().Span;
        std::span<ast::Decl* const> Members;
        if (expect(TokenKind::LBrace))
        {
            Members = parseDeclListUntilRBrace(ast::DeclSlotKind::TypeMember);
            expectClosing(TokenKind::RBrace, BraceOpen);
        }
        return Ast.make<ast::ExtendDecl>(Modifiers, TargetType, Members, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseAttributeDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const Token KeywordToken = advance();
        const TokenIntroducer Intro = introducerFromToken(KeywordToken);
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
                Params = parseParamList(false);
            }
            expectClosing(TokenKind::RParen, ParenOpen);
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::AttributeDecl>(Modifiers, Options, Name, HasParams, Params, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseDecoratorDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = Modifiers.Span.isValid() && !Modifiers.Span.empty() ? Modifiers.Span.getBegin() : peek().Span.getBegin();
        const Token KeywordToken = advance();
        const TokenIntroducer Intro = introducerFromToken(KeywordToken);
        const SourceRange BracketOpen = peek().Span;
        expect(TokenKind::LBracket);
        const std::span<const ast::MetaOption> Options = parseMetaOptionList();
        expectClosing(TokenKind::RBracket, BracketOpen);
        const ast::DeclName Name = parseDeclName();
        const SourceRange ParenOpen = peek().Span;
        expect(TokenKind::LParen);
        ast::ParamList Params;
        if (check(TokenKind::RParen))
        {
            reportInvalidSyntax(spanFrom(ParenOpen.getBegin()), "decorator declaration", "decorator requires at least one parameter");
        }
        else
        {
            Params = parseParamList(false);
        }
        expectClosing(TokenKind::RParen, ParenOpen);
        expect(TokenKind::Arrow);
        ast::TypeNode* ReturnType = parseType();
        ast::BlockStmt* Body = parseBlock();
        return Ast.make<ast::DecoratorDecl>(Modifiers, Options, Name, Params, ReturnType, Body, Intro.Source, Intro.Span, Intro.Ordinal, spanFrom(StartLoc));
    }

    ast::DeclSpliceBranch ParserImpl::parseDeclSpliceBranch(ast::DeclSlotKind Slot)
    {
        if (isAtSpliceBlockStart(0))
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
        if (isAtSpliceExpr(0) || (check(TokenKind::Dollar) && checkAt(1, TokenKind::LParen)))
        {
            auto* Splice = static_cast<ast::SpliceDecl*>(parseSpliceDecl(Slot));
            return ast::DeclSpliceBranch{true, {}, Splice, Splice->getSourceRange()};
        }
        reportExpected("'${ ... }' or '$(...);'");
        return ast::DeclSpliceBranch{false, {}, nullptr, currentSpan()};
    }

    ast::ComptimeDeclIf* ParserImpl::parseComptimeDeclIf(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, SourceLocation StartLoc)
    {
        RecursionScope Guard(*this, "comptime if declaration");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::ComptimeDeclIf>(Slot, Attributes, Ast.make<ast::ErrorExpr>(Span), ast::DeclSpliceBranch{false, {}, nullptr, Span}, std::span<const ast::ComptimeDeclElifBranch>{}, ast::ComptimeDeclElse{}, Span);
        }
        advance();
        expect(TokenKind::KwIf);
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        ast::Expr* Condition = parseExpr();
        expectClosing(TokenKind::RParen, OpenSpan);
        const ast::DeclSpliceBranch ThenBranch = parseDeclSpliceBranch(Slot);
        std::vector<ast::ComptimeDeclElifBranch> ElifBranches;
        while (check(TokenKind::KwElif))
        {
            const SourceLocation ElifStart = advance().Span.getBegin();
            const SourceRange ElifOpen = peek().Span;
            expect(TokenKind::LParen);
            ast::Expr* ElifCond = parseExpr();
            expectClosing(TokenKind::RParen, ElifOpen);
            const ast::DeclSpliceBranch ElifBody = parseDeclSpliceBranch(Slot);
            ElifBranches.push_back(ast::ComptimeDeclElifBranch{ElifCond, ElifBody, spanFrom(ElifStart)});
        }
        ast::ComptimeDeclElse ElseBranch;
        if (match(TokenKind::KwElse))
        {
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwIf))
            {
                reportInvalidSyntax(peek().Span, "comptime if declaration", "use 'elif' instead of 'else comptime if'");
                parseComptimeDeclIf(Slot, {}, peek().Span.getBegin());
            }
            else if (check(TokenKind::KwIf))
            {
                reportInvalidSyntax(peek().Span, "comptime if declaration", "use 'elif' instead of 'else if'");
                synchronizeToSlotBoundary(Slot);
            }
            else
            {
                ElseBranch.Kind = ast::ComptimeDeclElseKind::Branch;
                ElseBranch.Branch = parseDeclSpliceBranch(Slot);
            }
        }
        return Ast.make<ast::ComptimeDeclIf>(Slot, Attributes, Condition, ThenBranch, Ast.copySpan(ElifBranches), ElseBranch, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseComptimeDeclFor(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, ast::DeclName Label, SourceLocation StartLoc)
    {
        advance();
        const Token ForToken = peek();
        const std::uint32_t ForOrdinal = expect(TokenKind::KwFor) ? ForToken.PrePruneOrdinal : Token::InvalidPrePruneOrdinal;
        const SourceRange OpenSpan = peek().Span;
        expect(TokenKind::LParen);
        const ast::ForHeader Header = parseForHeader();
        expectClosing(TokenKind::RParen, OpenSpan);
        const ast::DeclSpliceBranch Body = parseDeclSpliceBranch(Slot);
        return Ast.make<ast::ComptimeDeclFor>(Slot, Attributes, Header, Body, ForOrdinal, spanFrom(StartLoc), Label);
    }

    ast::Decl* ParserImpl::parseComptimeBreakDecl(ast::DeclSlotKind Slot)
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        advance();
        ast::DeclName Label;
        if (isAtDeclNameStart(0) || (check(TokenKind::Dollar) && checkAt(1, TokenKind::Hash)))
        {
            Label = parseDeclName();
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::ComptimeBreakDecl>(Slot, Label, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseComptimeContinueDecl(ast::DeclSlotKind Slot)
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        advance();
        ast::DeclName Label;
        if (isAtDeclNameStart(0) || (check(TokenKind::Dollar) && checkAt(1, TokenKind::Hash)))
        {
            Label = parseDeclName();
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::ComptimeContinueDecl>(Slot, Label, spanFrom(StartLoc));
    }
} // namespace ink::frontend::parser::detail
