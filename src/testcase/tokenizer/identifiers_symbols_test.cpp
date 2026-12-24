#include "tokenizer_test_support.h"

#include <string>

namespace ink::frontend::tokenizer::test
{
    // Visibility spellings are reserved only as complete lowercase keywords, preserving prefixed identifiers and case distinctions.
    TEST_F(TokenizerTest, VisibilityKeywordsAndIdentifierBoundaries)
    {
        expectKinds(lex("public private public_value private2 Public Private"), {TokenKind::KwPublic, TokenKind::KwPrivate, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        EXPECT_EQ(lookupKeyword("public"), TokenKind::KwPublic);
        EXPECT_EQ(lookupKeyword("private"), TokenKind::KwPrivate);
    }

    // Module import keyword is reserved, while removed foreign linkage spellings and keyword prefixes remain identifiers.
    TEST_F(TokenizerTest, LinkageKeywordsAndIdentifierBoundaries)
    {
        expectKinds(lex("import extern export dllimport dllexport external import_value Extern"), {TokenKind::KwImport, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        EXPECT_EQ(lookupKeyword("import"), TokenKind::KwImport);
        EXPECT_FALSE(lookupKeyword("extern"));
        EXPECT_FALSE(lookupKeyword("export"));
    }

    // Only the exact func_ptr spelling is reserved, independent of the shorter func keyword.
    TEST_F(TokenizerTest, FuncPtrKeywordAndIdentifierBoundaries)
    {
        expectKinds(lex("func func_ptr func_ptr2 func_ptr_ Func_ptr func_Ptr funcptr fnptr fn"), {TokenKind::KwFunc, TokenKind::KwFuncPtr, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        EXPECT_TRUE(isKeyword(TokenKind::KwFuncPtr));
        EXPECT_EQ(lookupKeyword("func_ptr"), TokenKind::KwFuncPtr);
        EXPECT_EQ(tokenSpelling(TokenKind::KwFuncPtr), "func_ptr");
        EXPECT_STREQ(tokenKindName(TokenKind::KwFuncPtr), "KW_FUNC_PTR");
    }

    // Language keywords are reserved only as exact lowercase spellings while removed legacy spellings remain identifiers.
    TEST_F(TokenizerTest, RedesignedGrammarKeywordsAreReserved)
    {
        expectKinds(lex("async attribute await case decorator default delete elif extend false forward generator is lambda new nullptr orelse quote self static struct super switch template true union using where"), {TokenKind::KwAsync, TokenKind::KwAttribute, TokenKind::KwAwait, TokenKind::KwCase, TokenKind::KwDecorator, TokenKind::KwDefault, TokenKind::KwDelete, TokenKind::KwElif, TokenKind::KwExtend, TokenKind::KwFalse, TokenKind::KwForward, TokenKind::KwGenerator, TokenKind::KwIs, TokenKind::KwLambda, TokenKind::KwNew, TokenKind::KwNullptr, TokenKind::KwOrelse, TokenKind::KwQuote, TokenKind::KwSelf, TokenKind::KwStatic, TokenKind::KwStruct, TokenKind::KwSuper, TokenKind::KwSwitch, TokenKind::KwTemplate, TokenKind::KwTrue, TokenKind::KwUnion, TokenKind::KwUsing, TokenKind::KwWhere});
        expectKinds(lex("Self True False Try Unsafe unsafe_op Struct struct_name template2 using_ inout ref_ Case Lambda Attribute Decorator attribute_ decorator2 init deinit __init__ __deinit__"), {TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        expectKinds(lex("null nullptr2 orelse_ optional newValue forwarding assoc match ref unsafe"), {TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        EXPECT_FALSE(lookupKeyword("inout"));
        EXPECT_FALSE(lookupKeyword("init"));
        EXPECT_FALSE(lookupKeyword("deinit"));
        EXPECT_FALSE(lookupKeyword("__init__"));
        EXPECT_FALSE(lookupKeyword("__deinit__"));
        EXPECT_FALSE(lookupKeyword("assoc"));
        EXPECT_FALSE(lookupKeyword("match"));
        EXPECT_FALSE(lookupKeyword("ref"));
        EXPECT_FALSE(lookupKeyword("unsafe"));
    }

    // Coroutine keywords are recognized consistently in ordinary source and inside quote token streams while prefixed spellings remain identifiers.
    TEST_F(TokenizerTest, CoroutineKeywordsAndIdentifierBoundaries)
    {
        expectKinds(lex("async await generator yield asyncJob await2 generator2"), {TokenKind::KwAsync, TokenKind::KwAwait, TokenKind::KwGenerator, TokenKind::KwYield, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        expectKinds(lex("quote { async await generator yield asyncJob await2 generator2 }"), {TokenKind::KwQuote, TokenKind::LBrace, TokenKind::KwAsync, TokenKind::KwAwait, TokenKind::KwGenerator, TokenKind::KwYield, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::RBrace});
    }

    // Compound '!in' and '!is' symbols match only when not immediately followed by a Unicode XID_Continue scalar.
    TEST_F(TokenizerTest, NegatedMembershipAndTypeTestOperatorBoundaries)
    {
        expectKinds(lex("!in !is !in [1] !is T !in(x) !is(T)"), {TokenKind::BangIn, TokenKind::BangIs, TokenKind::BangIn, TokenKind::LBracket, TokenKind::IntegerLiteral, TokenKind::RBracket, TokenKind::BangIs, TokenKind::Identifier, TokenKind::BangIn, TokenKind::LParen, TokenKind::Identifier, TokenKind::RParen, TokenKind::BangIs, TokenKind::LParen, TokenKind::Identifier, TokenKind::RParen});
        expectKinds(lex("!in_set !isEmpty !in2 !is2 !index ! in ! is"), {TokenKind::Bang, TokenKind::Identifier, TokenKind::Bang, TokenKind::Identifier, TokenKind::Bang, TokenKind::Identifier, TokenKind::Bang, TokenKind::Identifier, TokenKind::Bang, TokenKind::Identifier, TokenKind::Bang, TokenKind::KwIn, TokenKind::Bang, TokenKind::KwIs});

        const auto CombiningIn = lex(utf8(u8"!in\u0301"));
        ASSERT_NO_FATAL_FAILURE(expectKinds(CombiningIn, {TokenKind::Bang, TokenKind::Identifier}));
        EXPECT_EQ(CombiningIn.identifierText(CombiningIn.tokens()[1]), utf8(u8"i\u0144"));

        const auto CombiningIs = lex(utf8(u8"!is\u0301"));
        ASSERT_NO_FATAL_FAILURE(expectKinds(CombiningIs, {TokenKind::Bang, TokenKind::Identifier}));
        EXPECT_EQ(CombiningIs.identifierText(CombiningIs.tokens()[1]), utf8(u8"i\u015B"));

        EXPECT_EQ(matchSymbolPrefix("!in"), TokenKind::BangIn);
        EXPECT_EQ(matchSymbolPrefix("!is"), TokenKind::BangIs);
        EXPECT_EQ(matchSymbolPrefix("!in_set"), TokenKind::Bang);
        EXPECT_EQ(matchSymbolPrefix("!isEmpty"), TokenKind::Bang);
        EXPECT_EQ(matchSymbolPrefix("_"), TokenKind::Underscore);
        EXPECT_EQ(matchSymbolPrefix("_foo"), std::nullopt);
        EXPECT_EQ(matchSymbolPrefix(utf8(u8"_\u0301")), std::nullopt);
        EXPECT_STREQ(tokenKindName(TokenKind::BangIn), "BANG_IN");
        EXPECT_STREQ(tokenKindName(TokenKind::BangIs), "BANG_IS");
        EXPECT_EQ(tokenSpelling(TokenKind::BangIn), "!in");
        EXPECT_EQ(tokenSpelling(TokenKind::BangIs), "!is");
    }

    // Builtin type names share ordinary identifier payloads, while stars remain independent symbols.
    TEST_F(TokenizerTest, BuiltinTypeNamesAreIdentifiers)
    {
        for (const char* Spelling : {"void", "i32", "bool", "void_value", "void2", "Void", "VOID"})
        {
            SCOPED_TRACE(Spelling);
            const auto Buffer = lex(Spelling);
            ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::Identifier}));
            EXPECT_FALSE(lookupKeyword(Spelling));
            EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[0]), Spelling);
        }
        expectKinds(lex("*void **void"), {TokenKind::Star, TokenKind::Identifier, TokenKind::Star, TokenKind::Star, TokenKind::Identifier});
    }

    // Identifier boundaries use XID_Start plus underscore and the union of both Clang XID tables.
    TEST_F(TokenizerTest, UnicodeIdentifierBoundaries)
    {
        const auto Buffer = lex(utf8(u8"_ __ _1 a1 a\u0301 \u03B1\u03B2 \u4E2D\u6587 \U0002EBF0"));
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::Underscore, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier}));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[4]), utf8(u8"\u00E1"));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[5]), utf8(u8"\u03B1\u03B2"));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[6]), utf8(u8"\u4E2D\u6587"));
        expectError(utf8(0x0301) + "a", DiagnosticKind::InvalidCharacter);
        expectError(utf8(0x0661), DiagnosticKind::InvalidCharacter);
    }

    // Canonically equivalent names share NFC payloads without applying compatibility folding or changing case.
    TEST_F(TokenizerTest, IdentifierNormalizationAndCase)
    {
        const auto Buffer = lex(utf8(u8"e\u0301 \u00E9 \u212A K k \uFB00 \uFF21"));
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier}));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[0]), Buffer.identifierText(Buffer.tokens()[1]));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[2]), "K");
        EXPECT_NE(Buffer.identifierText(Buffer.tokens()[3]), Buffer.identifierText(Buffer.tokens()[4]));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[5]), utf8(u8"\uFB00"));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[6]), utf8(u8"\uFF21"));
        EXPECT_NE(Buffer.raw(Buffer.tokens()[0]), Buffer.raw(Buffer.tokens()[1]));
    }

    // Removed legacy keywords and prefixed or capitalized forms remain ordinary identifiers.
    TEST_F(TokenizerTest, RemovedKeywordsAreOrdinaryIdentifiers)
    {
        const auto Buffer = lex("assoc match ref unsafe export extern implements property try bool int32 let field class_field extends external asx _as AS Switch yield_");
        ASSERT_TRUE(Buffer.succeeded());
        ASSERT_EQ(Buffer.tokens().size(), 22U);
        for (std::size_t Index = 0; Index + 1 < Buffer.tokens().size(); ++Index)
        {
            EXPECT_EQ(Buffer.tokens()[Index].Kind, TokenKind::Identifier) << Buffer.raw(Buffer.tokens()[Index]);
        }
        for (const char* Removed : {"assoc", "match", "ref", "unsafe", "export", "extern", "implements", "property", "try"})
        {
            EXPECT_FALSE(lookupKeyword(Removed)) << Removed;
        }
        expectKinds(lex("case default do lambda switch yield"), {TokenKind::KwCase, TokenKind::KwDefault, TokenKind::KwDo, TokenKind::KwLambda, TokenKind::KwSwitch, TokenKind::KwYield});
    }

    // Every fixed spelling must lex to its own enum, including when two definitions accidentally share a spelling.
    TEST_F(TokenizerTest, FixedSpellingsRoundTripToTheirDeclaredKinds)
    {
        enum class Category
        {
            Keyword,
            Symbol,
            Directive,
        };
        struct Entry
        {
                TokenKind Kind;
                const char* DisplayName;
                std::string_view Spelling;
                Category Group;
        };
        constexpr Entry Entries[] = {
#define INK_KEYWORD(Name, DisplayName, Spelling) {TokenKind::Name, DisplayName, Spelling, Category::Keyword},
#define INK_SYMBOL(Name, DisplayName, Spelling) {TokenKind::Name, DisplayName, Spelling, Category::Symbol},
#define INK_DIRECTIVE(Name, DisplayName, Spelling) {TokenKind::Name, DisplayName, Spelling, Category::Directive},
#include "ink/frontend/tokenizer/token.def"
#undef INK_DIRECTIVE
#undef INK_SYMBOL
#undef INK_KEYWORD
        };
        for (const auto& Item : Entries)
        {
            SCOPED_TRACE(Item.Spelling);
            const auto Buffer = lex(std::string(Item.Spelling));
            ASSERT_TRUE(Buffer.succeeded());
            ASSERT_EQ(Buffer.tokens().size(), 2U);
            EXPECT_EQ(Buffer.tokens().front().Kind, Item.Kind);
            EXPECT_EQ(Buffer.raw(Buffer.tokens().front()), Item.Spelling);
            EXPECT_STREQ(tokenKindName(Item.Kind), Item.DisplayName);
            EXPECT_EQ(tokenSpelling(Item.Kind), Item.Spelling);
            EXPECT_EQ(isKeyword(Item.Kind), Item.Group == Category::Keyword);
            EXPECT_EQ(isSymbol(Item.Kind), Item.Group == Category::Symbol);
            EXPECT_EQ(isDirective(Item.Kind), Item.Group == Category::Directive);
            const std::optional<TokenKind> Expected = Item.Kind;
            EXPECT_EQ(lookupKeyword(Item.Spelling), Item.Group == Category::Keyword ? Expected : std::nullopt);
            EXPECT_EQ(lookupSymbol(Item.Spelling), Item.Group == Category::Symbol ? Expected : std::nullopt);
            EXPECT_EQ(lookupDirective(Item.Spelling), Item.Group == Category::Directive ? Expected : std::nullopt);
            if (Item.Group == Category::Keyword)
            {
                expectKinds(lex(std::string(Item.Spelling) + "_tail"), {TokenKind::Identifier});
            }
            if (Item.Group == Category::Directive)
            {
                EXPECT_EQ(matchSymbolPrefix(Item.Spelling), TokenKind::Hash);
            }
        }
    }

    // Dynamic tokens and removed spellings do not acquire a fixed token spelling or category.
    TEST_F(TokenizerTest, NonFixedTokensAndRemovedSpellings)
    {
        for (const char* RemovedSymbol : {"++", "--", "::"})
        {
            EXPECT_FALSE(lookupSymbol(RemovedSymbol)) << RemovedSymbol;
        }
        EXPECT_TRUE(tokenSpelling(TokenKind::Identifier).empty());
        EXPECT_FALSE(isKeyword(TokenKind::EndOfFile));
        EXPECT_FALSE(isSymbol(TokenKind::EndOfFile));
        EXPECT_FALSE(isDirective(TokenKind::EndOfFile));
        EXPECT_STREQ(tokenKindName(TokenKind::EndOfFile), "END_OF_FILE");
        EXPECT_STREQ(tokenKindName(TokenKind::CharLiteral), "CHAR_LITERAL");
        EXPECT_EQ(describeTokenKind(TokenKind::EndOfFile), "end of file");
        EXPECT_EQ(describeTokenKind(TokenKind::Identifier), "IDENTIFIER");
        EXPECT_EQ(describeTokenKind(TokenKind::HashIf), "'#if'");
        const auto Unknown = static_cast<TokenKind>(0xFFU);
        EXPECT_EQ(describeTokenKind(Unknown), "UNKNOWN");
        EXPECT_TRUE(tokenSpelling(Unknown).empty());
        EXPECT_FALSE(isKeyword(Unknown));
        EXPECT_FALSE(isSymbol(Unknown));
        EXPECT_FALSE(isDirective(Unknown));
        expectKinds(lex("elif endif"), {TokenKind::KwElif, TokenKind::Identifier});
        EXPECT_FALSE(lookupKeyword("endif"));
    }

    // Prefix matching counts original UTF-8 bytes and stops before malformed bytes without interpreting following tokens.
    TEST(TokenizerUnicodeTest, IdentifierPrefixStopsAtInvalidByteBoundary)
    {
        EXPECT_EQ(identifierPrefixLength(""), 0U);
        EXPECT_EQ(identifierPrefixLength("\xFF"), 0U);
        EXPECT_EQ(identifierPrefixLength("1name"), 0U);
        EXPECT_EQ(identifierPrefixLength("_"), 1U);
        const auto Prefix = utf8(u8"e\u0301\u4E2D");
        EXPECT_EQ(identifierPrefixLength(Prefix + "\xE2\x82"), Prefix.size());
        EXPECT_EQ(identifierPrefixLength(Prefix + ".name"), Prefix.size());
        EXPECT_EQ(identifierPrefixLength(Prefix + "/* comment */"), Prefix.size());
    }

    // Standalone NFC normalization replaces the previous result and honors embedded NULs in length-delimited input.
    TEST(TokenizerUnicodeTest, NormalizationUsesEntireInputAndResetsOutput)
    {
        std::string Normalized = "old";
        ASSERT_TRUE(unicode::normalizeNfc({}, Normalized));
        EXPECT_TRUE(Normalized.empty());
        const std::string Prefix("abc\0", 4U);
        ASSERT_TRUE(unicode::normalizeNfc(Prefix + "tail", Normalized));
        EXPECT_EQ(Normalized, Prefix + "tail");
        ASSERT_TRUE(unicode::normalizeNfc(Prefix + utf8(u8"e\u0301"), Normalized));
        EXPECT_EQ(Normalized, Prefix + utf8(u8"\u00E9"));
    }

    // Invalid UTF-8 supplied to the standalone NFC operation is rejected before identifier classification.
    TEST(TokenizerUnicodeTest, NormalizationRejectsInvalidUtf8)
    {
        std::string Normalized;
        EXPECT_FALSE(unicode::normalizeNfc(std::string_view("\xFF", 1U), Normalized));
    }

    // Hash introduces a preprocessor directive only when immediately followed by XID_Start or underscore, and unknown directive names fail without splitting.
    TEST_F(TokenizerTest, PreprocessorDirectiveBoundariesAndErrors)
    {
        expectKinds(lex("#if(true) #elif(false) #else #endif"), {TokenKind::HashIf, TokenKind::LParen, TokenKind::KwTrue, TokenKind::RParen, TokenKind::HashElif, TokenKind::LParen, TokenKind::KwFalse, TokenKind::RParen, TokenKind::HashElse, TokenKind::HashEndif});
        expectKinds(lex("#if/*comment*/(a) #else//comment\n#endif"), {TokenKind::HashIf, TokenKind::LParen, TokenKind::Identifier, TokenKind::RParen, TokenKind::HashElse, TokenKind::HashEndif});
        expectKinds(lex("#[attr] # [attr] # if #/**/if ## #1 #"), {TokenKind::Hash, TokenKind::LBracket, TokenKind::Identifier, TokenKind::RBracket, TokenKind::Hash, TokenKind::LBracket, TokenKind::Identifier, TokenKind::RBracket, TokenKind::Hash, TokenKind::KwIf, TokenKind::Hash, TokenKind::KwIf, TokenKind::Hash, TokenKind::Hash, TokenKind::Hash, TokenKind::IntegerLiteral, TokenKind::Hash});

        for (const std::string& InvalidDirective : std::initializer_list<std::string>{"#ifdef", "#ifndef", "#define", "#if_", "#if2", "#IF", "#If", "#ELIF", "#ELSE", "#ENDIF", "#_", "#_if", "#r\"x\"", utf8(u8"#if\u0301"), utf8(u8"#e\u0301"), utf8(u8"#\u212A"), utf8(u8"#\u4E2D\u6587")})
        {
            expectError(InvalidDirective, DiagnosticKind::UnknownDirective);
        }

        const auto CombiningAfterHash = lex(utf8(u8"#\u0301"));
        EXPECT_FALSE(CombiningAfterHash.succeeded());
        ASSERT_EQ(CombiningAfterHash.tokens().size(), 1U);
        EXPECT_EQ(CombiningAfterHash.tokens()[0].Kind, TokenKind::Hash);
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::InvalidCharacter);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Span, core::SourceRange::fromByteOffsets(1, 3));

        const auto PartialFailure = lex("var x = 1; #ifdef");
        EXPECT_FALSE(PartialFailure.succeeded());
        ASSERT_EQ(PartialFailure.tokens().size(), 5U);
        EXPECT_EQ(PartialFailure.tokens()[0].Kind, TokenKind::KwVar);
        EXPECT_EQ(PartialFailure.tokens()[4].Kind, TokenKind::Semicolon);
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::UnknownDirective);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Span, core::SourceRange::fromByteOffsets(11, 17));
    }

    // A question mark is legal only as part of an adjacent '?.' operator.
    TEST_F(TokenizerTest, RejectsRemovedTypePrefixesAndCoalescingOperator)
    {
        expectError("?i32", DiagnosticKind::InvalidCharacter);
        expectError("??i32", DiagnosticKind::InvalidCharacter);
        expectError("a ?? b", DiagnosticKind::InvalidCharacter);
        expectError("a? .b", DiagnosticKind::InvalidCharacter);
    }

    // Overlapping operator prefixes always choose the longest supported token, including range, spread, attribute and decorator symbols.
    TEST_F(TokenizerTest, LongestOperatorMatch)
    {
        expectKinds(lex("<<=<< < >>=>> > ... ..= .. . + - ?. => = -> - : # $ @"), {TokenKind::ShiftLeftAssign, TokenKind::ShiftLeft, TokenKind::Less, TokenKind::ShiftRightAssign, TokenKind::ShiftRight, TokenKind::Greater, TokenKind::Ellipsis, TokenKind::DotDotEqual, TokenKind::DotDot, TokenKind::Dot, TokenKind::Plus, TokenKind::Minus, TokenKind::QuestionDot, TokenKind::FatArrow, TokenKind::Assign, TokenKind::Arrow, TokenKind::Minus, TokenKind::Colon, TokenKind::Hash, TokenKind::Dollar, TokenKind::At});
        expectKinds(lex(">>>= ==== &&& ||| +++ --- :: .... ..... ..=."), {TokenKind::ShiftRight, TokenKind::GreaterEqual, TokenKind::EqualEqual, TokenKind::EqualEqual, TokenKind::AmpAmp, TokenKind::Amp, TokenKind::PipePipe, TokenKind::Pipe, TokenKind::Plus, TokenKind::Plus, TokenKind::Plus, TokenKind::Minus, TokenKind::Minus, TokenKind::Minus, TokenKind::Colon, TokenKind::Colon, TokenKind::Ellipsis, TokenKind::Dot, TokenKind::Ellipsis, TokenKind::DotDot, TokenKind::DotDotEqual, TokenKind::Dot});
        expectKinds(lex("from .. import a; from ... import b; #[init] #[LinkImport] #[LinkExport] @dec"), {TokenKind::KwFrom, TokenKind::DotDot, TokenKind::KwImport, TokenKind::Identifier, TokenKind::Semicolon, TokenKind::KwFrom, TokenKind::Ellipsis, TokenKind::KwImport, TokenKind::Identifier, TokenKind::Semicolon, TokenKind::Hash, TokenKind::LBracket, TokenKind::Identifier, TokenKind::RBracket, TokenKind::Hash, TokenKind::LBracket, TokenKind::Identifier, TokenKind::RBracket, TokenKind::Hash, TokenKind::LBracket, TokenKind::Identifier, TokenKind::RBracket, TokenKind::At, TokenKind::Identifier});
    }
} // namespace ink::frontend::tokenizer::test
