#include "parser_internal.h"

namespace ink::frontend::parser::detail
{
    ast::TranslationUnit* ParserImpl::parseTranslationUnit()
    {
        const SourceLocation StartLoc = peek().Span.getBegin();
        const auto Items = parseDeclList(ast::DeclSlotKind::TopLevel, DeclListKind::TranslationUnit);
        return Ast.make<ast::TranslationUnit>(ast::TranslationUnit{Source, Items, spanFrom(StartLoc)});
    }

    std::span<ast::Decl* const> ParserImpl::parseDeclList(ast::DeclSlotKind Slot, DeclListKind Kind)
    {
        std::vector<ast::Decl*> Items;
        while (!atEnd() && (Kind != DeclListKind::Braced || !check(TokenKind::RBrace)))
        {
            const std::size_t Before = Cursor.progressStamp();
            Items.push_back(parseDeclWithPrefix(Slot, {}, {}, Kind == DeclListKind::TranslationUnit));
            if (Cursor.progressStamp() == Before)
            {
                advance();
            }
        }
        return Ast.copySpan(Items);
    }

    ast::DottedName ParserImpl::parseDottedName(std::string_view MissingFirstExpected)
    {
        const SourceLocation PathStart = peek().Span.getBegin();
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
        else if (!MissingFirstExpected.empty())
        {
            reportExpected(std::string(MissingFirstExpected));
        }
        return ast::DottedName{Ast.copySpan(Segments), Segments.empty() ? SourceRange{} : spanFrom(PathStart)};
    }

    core::Name ParserImpl::parseOptionalAlias()
    {
        if (!match(TokenKind::KwAs))
        {
            return core::NAME_None;
        }
        if (check(TokenKind::Identifier))
        {
            return internToken(advance());
        }
        reportExpected("alias identifier after 'as'");
        return core::NAME_None;
    }

    ast::Decl* ParserImpl::parseImportDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc)
    {
        if (check(TokenKind::KwImport))
        {
            advance();
            std::vector<ast::DottedAsName> Targets;
            parseCommaSeparated([this]()
                                {
                                    return check(TokenKind::Semicolon);
                                },
                                true, [&]()
                                {
                                    const SourceLocation ItemStart = peek().Span.getBegin();
                                    const ast::DottedName Path = parseDottedName("module path identifier");
                                    const core::Name Alias = parseOptionalAlias();
                                    Targets.push_back(ast::DottedAsName{Path, Alias, spanFrom(ItemStart)});
                                });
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
            while (check(TokenKind::Dot) || check(TokenKind::DotDot) || check(TokenKind::Ellipsis))
            {
                if (RelativeDepth != 0)
                {
                    checkAdjacent(previous(), peek(), "relative import prefix dots must be adjacent");
                }
                const Token& Tok = advance();
                RelativeDepth += Tok.is(TokenKind::Dot) ? 1U : (Tok.is(TokenKind::DotDot) ? 2U : 3U);
            }
            RelativePrefixSpan = spanFrom(PrefixStart);
        }
        const ast::DottedName ModulePath = parseDottedName(RelativeDepth == 0 ? "module path or relative dot prefix after 'from'" : "");
        expect(TokenKind::KwImport);
        bool IsWildcard = false;
        std::vector<ast::ImportAsName> Items;
        if (match(TokenKind::Star))
        {
            IsWildcard = true;
        }
        else
        {
            parseCommaSeparated([this]()
                                {
                                    return check(TokenKind::Semicolon);
                                },
                                true, [&]()
                                {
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
                                    const core::Name Alias = parseOptionalAlias();
                                    Items.push_back(ast::ImportAsName{Name, Alias, spanFrom(ItemStart)});
                                });
            if (Items.empty())
            {
                reportInvalidSyntax(spanFrom(StartLoc), "from-import declaration", "expected '*' or at least one imported symbol after 'import'");
            }
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::FromImportDecl>(Attributes, RelativeDepth, RelativePrefixSpan, ModulePath, IsWildcard, Ast.copySpan(Items), spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseEnumCaseDecl(std::span<const ast::Attribute> Attributes, SourceLocation StartLoc)
    {
        const Token& CaseToken = advance();
        const ast::TokenOrigin CaseIntro = introducerFromToken(CaseToken);
        std::vector<ast::EnumVariant> Variants;
        parseCommaSeparated([this]()
                            {
                                return check(TokenKind::Semicolon);
                            },
                            true, [&]()
                            {
                                const SourceLocation VarStart = peek().Span.getBegin();
                                ast::TokenOrigin VariantIntro;
                                const ast::DeclName Name = parseDeclName(&VariantIntro);
                                ast::Expr* Discriminant = match(TokenKind::Assign) ? parseExpr() : nullptr;
                                Variants.push_back(ast::EnumVariant{Name, Discriminant, VariantIntro, spanFrom(VarStart)});
                            });
        if (Variants.empty())
        {
            reportInvalidSyntax(spanFrom(CaseToken.Span.getBegin()), "enum case declaration", "at least one enum variant is required");
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::EnumCaseDecl>(Attributes, Ast.copySpan(Variants), CaseIntro, spanFrom(StartLoc));
    }

    ast::SpliceDecl* ParserImpl::parseSpliceDecl(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, SourceLocation OverrideStart)
    {
        ast::SpliceExpr* Seed = parseSpliceExpr();
        const SourceLocation StartLoc = OverrideStart.isValid() ? OverrideStart : Seed->getSourceRange().getBegin();
        std::uint32_t PackOrdinal = Token::InvalidPrePruneOrdinal;
        const bool IsPack = matchPackEllipsis(PackOrdinal);
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::SpliceDecl>(Slot, Attributes, Seed, IsPack, PackOrdinal, spanFrom(StartLoc));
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
    }

    void ParserImpl::validateDeclModifiers(std::string_view ConstructName, const ast::DeclModifiers& Modifiers, DeclModifier Allowed)
    {
        auto allows = [Allowed](DeclModifier Flag) noexcept
        {
            return (std::to_underlying(Allowed) & std::to_underlying(Flag)) != 0;
        };
        auto reject = [&](SourceRange Span, std::string_view Description)
        {
            const std::string ContextName(ConstructName);
            reportInvalidModifier(Span, ContextName, std::string(Description) + ContextName);
        };
        if (!allows(DeclModifier::Attributes) && !Modifiers.Attributes.empty())
        {
            reject(Modifiers.Attributes.front().Span, "attributes are not allowed on ");
        }
        if (!allows(DeclModifier::Decorators) && !Modifiers.Decorators.empty())
        {
            reject(Modifiers.Decorators.front().Span, "decorators are not allowed on ");
        }
        if (!allows(DeclModifier::Template) && Modifiers.Template != nullptr)
        {
            reject(Modifiers.Template->Span, "'template' header is not allowed on ");
        }
        if (!allows(DeclModifier::Visibility) && Modifiers.Visibility != ast::VisibilityKind::Default)
        {
            reject(Modifiers.VisibilitySpan, "visibility modifier is not allowed on ");
        }
        if (!allows(DeclModifier::Static) && Modifiers.IsStatic)
        {
            reject(Modifiers.StaticSpan, "'static' is not allowed on ");
        }
        if (!allows(DeclModifier::Comptime) && Modifiers.IsComptime)
        {
            reject(Modifiers.ComptimeSpan, "'comptime' is not allowed on ");
        }
        if (!allows(DeclModifier::Coroutine) && Modifiers.IsAsync)
        {
            reject(Modifiers.AsyncSpan, "'async' is not allowed on ");
        }
        if (!allows(DeclModifier::Coroutine) && Modifiers.IsGenerator)
        {
            reject(Modifiers.GeneratorSpan, "'generator' is not allowed on ");
        }
    }

    ast::DeclModifiers ParserImpl::parseDeclPrefix(std::span<const ast::Attribute> InitialAttributes)
    {
        ast::DeclModifiers Modifiers;
        Modifiers.Attributes = InitialAttributes;
        if (InitialAttributes.empty())
        {
            if (check(TokenKind::KwTemplate))
            {
                Modifiers.Template = parseTemplateHeader();
            }
            if (check(TokenKind::At))
            {
                Modifiers.Decorators = parseDecorators();
            }
            if (check(TokenKind::Hash))
            {
                Modifiers.Attributes = parseAttributes();
            }
        }
        if (check(TokenKind::KwPublic) || check(TokenKind::KwPrivate))
        {
            const Token& VisToken = advance();
            Modifiers.Visibility = VisToken.is(TokenKind::KwPublic) ? ast::VisibilityKind::Public : ast::VisibilityKind::Private;
            Modifiers.VisibilitySpan = VisToken.Span;
        }

        // Consume misplaced prefixes for recovery, retaining the original
        // prefix without reordering or copying its arena-backed slices.
        while (true)
        {
            if (check(TokenKind::KwTemplate))
            {
                reportInvalidModifier(currentSpan(), "declaration prefix", Modifiers.Template ? "duplicate 'template' header" : "'template' header must precede decorators, attributes, and visibility");
                parseTemplateHeader();
            }
            else if (check(TokenKind::At))
            {
                reportInvalidModifier(currentSpan(), "declaration prefix", Modifiers.Visibility != ast::VisibilityKind::Default ? "decorators must precede visibility" : "decorators must precede attributes");
                parseDecorators();
            }
            else if (check(TokenKind::Hash))
            {
                reportInvalidModifier(currentSpan(), "declaration prefix", "attributes must precede visibility");
                parseAttributes();
            }
            else if (check(TokenKind::KwPublic) || check(TokenKind::KwPrivate))
            {
                reportInvalidModifier(advance().Span, "declaration prefix", "duplicate visibility modifier");
            }
            else
            {
                return Modifiers;
            }
        }
    }

    ast::Decl* ParserImpl::parseDeclWithPrefix(ast::DeclSlotKind Slot, std::span<const ast::Attribute> InitialAttributes, SourceLocation InitialStart, bool AllowImport)
    {
        RecursionScope Guard(*this, "declaration");
        if (!Guard)
        {
            return Ast.make<ast::ErrorDecl>(currentSpan());
        }
        const SourceLocation StartLoc = InitialAttributes.empty() ? peek().Span.getBegin() : InitialStart;
        const std::size_t PrefixStart = Cursor.progressStamp();
        ast::DeclModifiers Modifiers = parseDeclPrefix(InitialAttributes);
        using enum DeclModifier;
        constexpr auto MetaPrefix = Attributes | Decorators;
        constexpr auto DeclPrefix = MetaPrefix | Visibility;
        constexpr auto FuncModifiers = Comptime | Coroutine;
        const auto TypePrefix = Template | (Slot == ast::DeclSlotKind::Local ? MetaPrefix : DeclPrefix);

        // Dispatch constructs that accept only Attribute* (or no prefix at all) before parsing static/func modifiers.
        if (AllowImport && Slot == ast::DeclSlotKind::TopLevel && (check(TokenKind::KwImport) || check(TokenKind::KwFrom)))
        {
            validateDeclModifiers("import declaration", Modifiers, Attributes);
            return parseImportDecl(Modifiers.Attributes, StartLoc);
        }
        if (Slot == ast::DeclSlotKind::TypeMember && check(TokenKind::KwCase))
        {
            validateDeclModifiers("enum case declaration", Modifiers, Attributes);
            return parseEnumCaseDecl(Modifiers.Attributes, StartLoc);
        }
        if (Slot != ast::DeclSlotKind::Local)
        {
            if (isAtSpliceExpr())
            {
                validateDeclModifiers("splice declaration", Modifiers, Attributes);
                return parseSpliceDecl(Slot, Modifiers.Attributes, StartLoc);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwIf))
            {
                validateDeclModifiers("comptime if declaration", Modifiers, Attributes);
                return parseComptimeDeclIf(Slot, Modifiers.Attributes, StartLoc);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwFor))
            {
                validateDeclModifiers("comptime for declaration", Modifiers, Attributes);
                return parseComptimeDeclFor(Slot, Modifiers.Attributes, {}, StartLoc);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::LBrace))
            {
                validateDeclModifiers("comptime block declaration", Modifiers, Attributes);
                advance();
                ast::BlockStmt* Body = parseBlock();
                return Ast.make<ast::ComptimeBlockDecl>(Slot, Modifiers.Attributes, Body, spanFrom(StartLoc));
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwBreak))
            {
                validateDeclModifiers("comptime break declaration", Modifiers, None);
                return parseComptimeJumpDecl<ast::ComptimeBreakDecl>(Slot);
            }
            if (check(TokenKind::KwComptime) && checkAt(1, TokenKind::KwContinue))
            {
                validateDeclModifiers("comptime continue declaration", Modifiers, None);
                return parseComptimeJumpDecl<ast::ComptimeContinueDecl>(Slot);
            }
            const std::optional<CursorItem> AfterLabel = Cursor.peekAfterDeclName();
            if (AfterLabel.has_value() && AfterLabel->isToken(TokenKind::Colon))
            {
                validateDeclModifiers("comptime for declaration", Modifiers, Attributes);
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
            const Token& StaticToken = advance();
            Modifiers.IsStatic = true;
            Modifiers.StaticSpan = StaticToken.Span;
        }

        parseFuncModifiersInto(Modifiers, Slot == ast::DeclSlotKind::InterfaceMember ? "interface method declaration" : "declaration");
        if (!InitialAttributes.empty() || Cursor.progressStamp() != PrefixStart)
        {
            Modifiers.Span = spanFrom(StartLoc);
        }

        if (check(TokenKind::KwVar) || check(TokenKind::KwConst))
        {
            if (Slot == ast::DeclSlotKind::InterfaceMember)
            {
                reportInvalidSyntax(peek().Span, "interface member", "variable declarations are not allowed in interface bodies");
                synchronizeToDeclBoundary();
                return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
            }
            if (Slot == ast::DeclSlotKind::TopLevel)
            {
                validateDeclModifiers("top-level variable declaration", Modifiers, DeclPrefix | Comptime);
                return parseVarDeclCore(Slot, Modifiers);
            }
            if (Slot == ast::DeclSlotKind::TypeMember)
            {
                validateDeclModifiers("member variable declaration", Modifiers, DeclPrefix | Static | Comptime);
                if (Modifiers.IsComptime && !Modifiers.IsStatic)
                {
                    reportInvalidModifier(Modifiers.ComptimeSpan, "member variable declaration", "'comptime' member variable requires 'static'");
                }
                return parseVarDeclCore(Slot, Modifiers);
            }
            validateDeclModifiers("local variable declaration", Modifiers, Comptime);
            return parseVarDeclCore(Slot, Modifiers);
        }

        if (check(TokenKind::KwFunc))
        {
            switch (Slot)
            {
            case ast::DeclSlotKind::TopLevel:
                validateDeclModifiers("top-level function declaration", Modifiers, Template | DeclPrefix | FuncModifiers);
                break;
            case ast::DeclSlotKind::TypeMember:
                validateDeclModifiers(Modifiers.IsStatic ? "static method declaration" : "instance method declaration", Modifiers, Template | DeclPrefix | Static | FuncModifiers);
                break;
            case ast::DeclSlotKind::InterfaceMember:
                validateDeclModifiers("interface method declaration", Modifiers, MetaPrefix | FuncModifiers);
                if (Modifiers.IsComptime && !Modifiers.IsAsync && !Modifiers.IsGenerator)
                {
                    reportInvalidModifier(Modifiers.ComptimeSpan, "interface method declaration", "standalone 'comptime' modifier is not allowed on interface methods");
                }
                break;
            case ast::DeclSlotKind::Local:
                validateDeclModifiers("local function declaration", Modifiers, Template | MetaPrefix | FuncModifiers);
                break;
            }
            return parseFuncDeclCore(Slot, Modifiers);
        }

        if (Slot == ast::DeclSlotKind::InterfaceMember)
        {
            reportUnexpected("interface body");
            synchronizeToDeclBoundary();
            return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
        }

        if (check(TokenKind::KwStruct))
        {
            validateDeclModifiers("struct declaration", Modifiers, TypePrefix);
            return parseCompositeTypeCore(Slot, Modifiers, ast::CompositeTypeKind::Struct);
        }
        if (check(TokenKind::KwClass))
        {
            validateDeclModifiers("class declaration", Modifiers, TypePrefix);
            return parseCompositeTypeCore(Slot, Modifiers, ast::CompositeTypeKind::Class);
        }
        if (check(TokenKind::KwUnion))
        {
            validateDeclModifiers("union declaration", Modifiers, TypePrefix);
            return parseCompositeTypeCore(Slot, Modifiers, ast::CompositeTypeKind::Union);
        }
        if (check(TokenKind::KwEnum))
        {
            validateDeclModifiers("enum declaration", Modifiers, TypePrefix);
            return parseCompositeTypeCore(Slot, Modifiers, ast::CompositeTypeKind::Enum);
        }
        if (check(TokenKind::KwInterface))
        {
            validateDeclModifiers("interface declaration", Modifiers, TypePrefix);
            return parseInterfaceDeclCore(Slot, Modifiers);
        }
        if (check(TokenKind::KwUsing))
        {
            validateDeclModifiers("type alias declaration", Modifiers, TypePrefix);
            return parseTypeAliasCore(Slot, Modifiers);
        }
        if (Slot == ast::DeclSlotKind::TopLevel && check(TokenKind::KwExtend))
        {
            validateDeclModifiers("extend declaration", Modifiers, Template | MetaPrefix);
            return parseExtendDeclCore(Modifiers);
        }
        if (Slot == ast::DeclSlotKind::TopLevel && check(TokenKind::KwAttribute))
        {
            validateDeclModifiers("attribute declaration", Modifiers, Template | Attributes | Visibility);
            return parseAttributeDeclCore(Modifiers);
        }
        if (Slot == ast::DeclSlotKind::TopLevel && check(TokenKind::KwDecorator))
        {
            validateDeclModifiers("decorator declaration", Modifiers, Template | Visibility);
            return parseDecoratorDeclCore(Modifiers);
        }

        reportUnexpected(std::string(ast::declSlotKindName(Slot)) + " declaration");
        synchronizeToSlotBoundary(Slot);
        return Ast.make<ast::ErrorDecl>(spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseVarDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = declarationStart(Modifiers);
        const Token& MutToken = advance();
        const ast::TokenOrigin VarIntro = introducerFromToken(MutToken);
        const ast::MutabilityKind Mutability = MutToken.is(TokenKind::KwConst) ? ast::MutabilityKind::Const : ast::MutabilityKind::Var;
        std::vector<ast::VarBinding> Bindings;
        if (Slot != ast::DeclSlotKind::Local)
        {
            const SourceLocation BindStart = peek().Span.getBegin();
            ast::TokenOrigin NameIntro;
            const ast::DeclName Name = parseDeclName(&NameIntro);
            auto* Target = Ast.make<ast::BindingTarget>(ast::BindingTarget{ast::BindingName::fromDeclName(Name), NameIntro, Name.Span});
            expect(TokenKind::Colon);
            ast::TypeNode* Type = parseType();
            ast::Expr* Init = match(TokenKind::Assign) ? parseExpr() : nullptr;
            Bindings.push_back(ast::VarBinding{Target, Type, Init, spanFrom(BindStart)});
            if (check(TokenKind::Comma))
            {
                reportInvalidSyntax(peek().Span, "typed variable declaration", "multiple bindings are not allowed in top-level or member variable declarations");
                synchronizeToSlotBoundary(Slot);
                return Ast.make<ast::VarDecl>(Slot, internModifiers(Modifiers), Mutability, Ast.copySpan(Bindings), VarIntro, spanFrom(StartLoc));
            }
        }
        else
        {
            parseCommaSeparated([]() noexcept
                                {
                                    return false;
                                },
                                false, [&]()
                                {
                                    const SourceLocation BindStart = peek().Span.getBegin();
                                    ast::BindingTarget* Target = parseBindingTarget();
                                    ast::TypeNode* Type = match(TokenKind::Colon) ? parseType() : nullptr;
                                    ast::Expr* Init = match(TokenKind::Assign) ? parseExpr() : nullptr;
                                    const auto* Name = Target->name();
                                    const bool IsDiscard = Name != nullptr && Name->Kind == ast::BindingNameKind::Discard;
                                    if (Target->isTuple() && Init == nullptr)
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
                                    Bindings.push_back(ast::VarBinding{Target, Type, Init, spanFrom(BindStart)});
                                });
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::VarDecl>(Slot, internModifiers(Modifiers), Mutability, Ast.copySpan(Bindings), VarIntro, spanFrom(StartLoc));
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
        const bool IsParen = check(TokenKind::LParen);
        ast::Expr* ParenInner = nullptr;
        std::span<const ast::TypeSegmentSuffix> ParenSuffixes;
        std::vector<ast::TypeSegment> Segments;
        if (IsParen)
        {
            const SourceRange OpenSpan = advance().Span;
            ParenInner = parseExpr();
            expectClosing(TokenKind::RParen, OpenSpan);
            ParenSuffixes = parseTypeSegmentSuffixes();
        }
        else
        {
            Segments.push_back(parseTypeHeadSegment());
        }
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
                Segments.push_back(ast::TypeSegment{SegName, Suffixes, spanFrom(SegStart)});
                expect(TokenKind::Dot);
                continue;
            }
            OutQualifier = IsParen ? static_cast<ast::TypeNode*>(Ast.make<ast::ParenType>(ParenInner, ParenSuffixes, Ast.copySpan(Segments), SourceRange(QualStart, QualEnd))) : static_cast<ast::TypeNode*>(Ast.make<ast::NamedType>(Ast.copySpan(Segments), SourceRange(QualStart, QualEnd)));
            OutName = SegName;
            return;
        }
    }

    ast::Decl* ParserImpl::parseFuncDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers)
    {
        const bool IsInstanceMethod = Slot == ast::DeclSlotKind::InterfaceMember || (Slot == ast::DeclSlotKind::TypeMember && !Modifiers.IsStatic);
        const bool AllowCVariadic = Slot == ast::DeclSlotKind::TopLevel;
        const bool AllowBodyless = Slot == ast::DeclSlotKind::TopLevel || Slot == ast::DeclSlotKind::InterfaceMember;
        const SourceLocation StartLoc = declarationStart(Modifiers);
        const Token& FuncToken = advance();
        const ast::TokenOrigin FuncIntro = introducerFromToken(FuncToken);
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
        std::optional<ast::SelfParam> Receiver;
        ast::ParamList Params;
        if (expect(TokenKind::LParen))
        {
            if (IsInstanceMethod)
            {
                const SourceLocation SelfStart = peek().Span.getBegin();
                ast::SelfParam Self;
                Self.Modifier = parseOptionalRefModifier();
                const Token& SelfTok = peek();
                if (expect(TokenKind::KwSelf))
                {
                    Self.Introducer = introducerFromToken(SelfTok);
                }
                Self.Span = spanFrom(SelfStart);
                Receiver = Self;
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
        return Ast.make<ast::FuncDecl>(Slot, internModifiers(Modifiers), ExplicitInterfaceQualifier, Name, Receiver, Params, ReturnType, Body, FuncIntro, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseCompositeTypeCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers, ast::CompositeTypeKind Kind)
    {
        const bool AllowBodyless = Slot == ast::DeclSlotKind::TopLevel && (Kind == ast::CompositeTypeKind::Struct || Kind == ast::CompositeTypeKind::Union);
        const SourceLocation StartLoc = declarationStart(Modifiers);
        const Token& KeywordToken = advance();
        const ast::TokenOrigin Intro = introducerFromToken(KeywordToken);
        const ast::DeclName Name = parseDeclName();
        std::span<const ast::BaseItem> Bases;
        if (check(TokenKind::Colon))
        {
            Bases = parseBaseClause();
        }
        std::optional<std::span<ast::Decl* const>> Members;
        if (check(TokenKind::LBrace))
        {
            const SourceRange BraceOpen = advance().Span;
            Members = parseDeclList(ast::DeclSlotKind::TypeMember);
            expectClosing(TokenKind::RBrace, BraceOpen);
        }
        else if (AllowBodyless && match(TokenKind::Semicolon))
        {
            Members = std::nullopt;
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
        return Ast.make<ast::CompositeTypeDecl>(Slot, internModifiers(Modifiers), Kind, Name, Bases, Members, Intro, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseInterfaceDeclCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = declarationStart(Modifiers);
        const Token& KeywordToken = advance();
        const ast::TokenOrigin Intro = introducerFromToken(KeywordToken);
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
            Members = parseDeclList(ast::DeclSlotKind::InterfaceMember);
            expectClosing(TokenKind::RBrace, BraceOpen);
        }
        return Ast.make<ast::InterfaceDecl>(Slot, internModifiers(Modifiers), Name, Bases, Members, Intro, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseTypeAliasCore(ast::DeclSlotKind Slot, ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = declarationStart(Modifiers);
        const Token& KeywordToken = advance();
        const ast::TokenOrigin Intro = introducerFromToken(KeywordToken);
        const ast::DeclName Name = parseDeclName();
        expect(TokenKind::Assign);
        ast::Expr* AliasedExpr = parseExpr();
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<ast::TypeAliasDecl>(Slot, internModifiers(Modifiers), Name, AliasedExpr, Intro, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseExtendDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = declarationStart(Modifiers);
        const Token& KeywordToken = advance();
        const ast::TokenOrigin Intro = introducerFromToken(KeywordToken);
        ast::TypeNode* TargetType = parseType();
        const SourceRange BraceOpen = peek().Span;
        std::span<ast::Decl* const> Members;
        if (expect(TokenKind::LBrace))
        {
            Members = parseDeclList(ast::DeclSlotKind::TypeMember);
            expectClosing(TokenKind::RBrace, BraceOpen);
        }
        return Ast.make<ast::ExtendDecl>(internModifiers(Modifiers), TargetType, Members, Intro, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseAttributeDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = declarationStart(Modifiers);
        const Token& KeywordToken = advance();
        const ast::TokenOrigin Intro = introducerFromToken(KeywordToken);
        const std::span<const ast::MetaOption> Options = parseMetaOptionList();
        const ast::DeclName Name = parseDeclName();
        std::optional<ast::ParamList> Params;
        if (check(TokenKind::LParen))
        {
            const SourceRange ParenOpen = advance().Span;
            ast::ParamList ParsedParams;
            if (!check(TokenKind::RParen))
            {
                ParsedParams = parseParamList(false);
            }
            expectClosing(TokenKind::RParen, ParenOpen);
            Params = ParsedParams;
        }
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToDeclBoundary();
        }
        return Ast.make<ast::AttributeDecl>(internModifiers(Modifiers), Options, Name, Params, Intro, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseDecoratorDeclCore(ast::DeclModifiers Modifiers)
    {
        const SourceLocation StartLoc = declarationStart(Modifiers);
        const Token& KeywordToken = advance();
        const ast::TokenOrigin Intro = introducerFromToken(KeywordToken);
        const std::span<const ast::MetaOption> Options = parseMetaOptionList();
        const ast::DeclName Name = parseDeclName();
        const SourceRange ParenOpen = peek().Span;
        ast::ParamList Params;
        if (expect(TokenKind::LParen))
        {
            if (check(TokenKind::RParen))
            {
                reportInvalidSyntax(spanFrom(ParenOpen.getBegin()), "decorator declaration", "decorator requires at least one parameter");
            }
            else
            {
                Params = parseParamList(false);
            }
            expectClosing(TokenKind::RParen, ParenOpen);
        }
        expect(TokenKind::Arrow);
        ast::TypeNode* ReturnType = parseType();
        ast::BlockStmt* Body = parseBlock();
        return Ast.make<ast::DecoratorDecl>(internModifiers(Modifiers), Options, Name, Params, ReturnType, Body, Intro, spanFrom(StartLoc));
    }

    ast::DeclSpliceBranch ParserImpl::parseDeclSpliceBranch(ast::DeclSlotKind Slot)
    {
        if (isAtSpliceBlockStart())
        {
            auto [Decls, Span] = parseSpliceBraceBody("'$' and '{' must be adjacent in splice branch", [this, Slot]()
                                                      {
                                                          return parseDeclList(Slot);
                                                      });
            return ast::DeclSpliceBranch{Decls, Span};
        }
        if (isAtSpliceExpr())
        {
            auto* Splice = parseSpliceDecl(Slot);
            return ast::DeclSpliceBranch{Splice, Splice->getSourceRange()};
        }
        reportExpected("'${ ... }' or '$(...);'");
        return ast::DeclSpliceBranch{std::span<ast::Decl* const>{}, currentSpan()};
    }

    ast::ComptimeDeclIf* ParserImpl::parseComptimeDeclIf(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, SourceLocation StartLoc)
    {
        RecursionScope Guard(*this, "comptime if declaration");
        if (!Guard)
        {
            const SourceRange Span = currentSpan();
            return Ast.make<ast::ComptimeDeclIf>(Slot, Attributes, Ast.make<ast::ErrorExpr>(Span), ast::DeclSpliceBranch{std::span<ast::Decl* const>{}, Span}, std::span<const ast::ComptimeDeclElifBranch>{}, std::nullopt, Span);
        }
        advance();
        expect(TokenKind::KwIf);
        ast::Expr* Condition = parseParenthesizedExpr();
        const ast::DeclSpliceBranch ThenBranch = parseDeclSpliceBranch(Slot);
        const auto ElifBranches = parseElifBranches<ast::ComptimeDeclElifBranch>([this, Slot]()
                                                                                 {
                                                                                     return parseDeclSpliceBranch(Slot);
                                                                                 });
        std::optional<ast::DeclSpliceBranch> ElseBranch;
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
                ElseBranch = parseDeclSpliceBranch(Slot);
            }
        }
        return Ast.make<ast::ComptimeDeclIf>(Slot, Attributes, Condition, ThenBranch, ElifBranches, ElseBranch, spanFrom(StartLoc));
    }

    ast::Decl* ParserImpl::parseComptimeDeclFor(ast::DeclSlotKind Slot, std::span<const ast::Attribute> Attributes, ast::DeclName Label, SourceLocation StartLoc)
    {
        advance();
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
        const ast::DeclSpliceBranch Body = parseDeclSpliceBranch(Slot);
        return Ast.make<ast::ComptimeDeclFor>(Slot, Attributes, Label, Header, Body, ForOrdinal, spanFrom(StartLoc));
    }

    template <typename DeclT>
    ast::Decl* ParserImpl::parseComptimeJumpDecl(ast::DeclSlotKind Slot)
    {
        const SourceLocation StartLoc = advance().Span.getBegin();
        advance();
        const ast::DeclName Label = isAtDeclNameStart() ? parseDeclName() : ast::DeclName{};
        if (!expect(TokenKind::Semicolon))
        {
            synchronizeToSlotBoundary(Slot);
        }
        return Ast.make<DeclT>(Slot, Label, spanFrom(StartLoc));
    }
} // namespace ink::frontend::parser::detail
