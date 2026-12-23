#include "tokenizer_test_support.h"

#include <cctype>
#include <fstream>
#include <set>
#include <string>

namespace ink::frontend::tokenizer::test
{
    namespace
    {
        bool isKeywordSpelling(std::string_view Text) noexcept
        {
            if (Text.empty() || Text.front() == '_')
            {
                return false;
            }
            for (const unsigned char Character : Text)
            {
                if (Character != '_' && (Character < 'a' || Character > 'z'))
                {
                    return false;
                }
            }
            return true;
        }
    } // namespace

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
        EXPECT_EQ(tokenSpelling(TokenKind::KwAsync), "async");
        EXPECT_STREQ(tokenKindName(TokenKind::KwAsync), "KW_ASYNC");
        EXPECT_EQ(tokenSpelling(TokenKind::KwAwait), "await");
        EXPECT_STREQ(tokenKindName(TokenKind::KwAwait), "KW_AWAIT");
        EXPECT_EQ(tokenSpelling(TokenKind::KwDefault), "default");
        EXPECT_STREQ(tokenKindName(TokenKind::KwDefault), "KW_DEFAULT");
        EXPECT_EQ(tokenSpelling(TokenKind::KwDelete), "delete");
        EXPECT_STREQ(tokenKindName(TokenKind::KwDelete), "KW_DELETE");
        EXPECT_EQ(tokenSpelling(TokenKind::KwElif), "elif");
        EXPECT_STREQ(tokenKindName(TokenKind::KwElif), "KW_ELIF");
        EXPECT_EQ(tokenSpelling(TokenKind::KwGenerator), "generator");
        EXPECT_STREQ(tokenKindName(TokenKind::KwGenerator), "KW_GENERATOR");
        EXPECT_EQ(tokenSpelling(TokenKind::KwSwitch), "switch");
        EXPECT_STREQ(tokenKindName(TokenKind::KwSwitch), "KW_SWITCH");
        EXPECT_EQ(tokenSpelling(TokenKind::KwAttribute), "attribute");
        EXPECT_STREQ(tokenKindName(TokenKind::KwAttribute), "KW_ATTRIBUTE");
        EXPECT_EQ(tokenSpelling(TokenKind::KwCase), "case");
        EXPECT_STREQ(tokenKindName(TokenKind::KwCase), "KW_CASE");
        EXPECT_EQ(tokenSpelling(TokenKind::KwDecorator), "decorator");
        EXPECT_STREQ(tokenKindName(TokenKind::KwDecorator), "KW_DECORATOR");
        EXPECT_EQ(tokenSpelling(TokenKind::KwLambda), "lambda");
        EXPECT_STREQ(tokenKindName(TokenKind::KwLambda), "KW_LAMBDA");
        EXPECT_EQ(tokenSpelling(TokenKind::KwTemplate), "template");
        EXPECT_STREQ(tokenKindName(TokenKind::KwTemplate), "KW_TEMPLATE");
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
        expectKinds(CombiningIn, {TokenKind::Bang, TokenKind::Identifier});
        EXPECT_EQ(std::get<IdentifierInfo>(CombiningIn.tokens()[1].Payload).Name, utf8(u8"i\u0144"));

        const auto CombiningIs = lex(utf8(u8"!is\u0301"));
        expectKinds(CombiningIs, {TokenKind::Bang, TokenKind::Identifier});
        EXPECT_EQ(std::get<IdentifierInfo>(CombiningIs.tokens()[1].Payload).Name, utf8(u8"i\u015B"));

        EXPECT_EQ(matchSymbolPrefix("!in"), TokenKind::BangIn);
        EXPECT_EQ(matchSymbolPrefix("!is"), TokenKind::BangIs);
        EXPECT_EQ(matchSymbolPrefix("!in_set"), TokenKind::Bang);
        EXPECT_EQ(matchSymbolPrefix("!isEmpty"), TokenKind::Bang);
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
            expectKinds(Buffer, {TokenKind::Identifier});
            EXPECT_FALSE(lookupKeyword(Spelling));
            ASSERT_TRUE(std::holds_alternative<IdentifierInfo>(Buffer.tokens()[0].Payload));
            EXPECT_EQ(std::get<IdentifierInfo>(Buffer.tokens()[0].Payload).Name, Spelling);
        }
        expectKinds(lex("*void **void"), {TokenKind::Star, TokenKind::Identifier, TokenKind::Star, TokenKind::Star, TokenKind::Identifier});
    }

    // Identifier boundaries use XID_Start plus underscore and the union of both Clang XID tables.
    TEST_F(TokenizerTest, UnicodeIdentifierBoundaries)
    {
        const auto Buffer = lex(utf8(u8"_ __ _1 a1 a\u0301 \u03B1\u03B2 \u4E2D\u6587 \U0002EBF0"));
        expectKinds(Buffer, {TokenKind::Underscore, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        EXPECT_EQ(std::get<IdentifierInfo>(Buffer.tokens()[4].Payload).Name, utf8(u8"\u00E1"));
        EXPECT_EQ(std::get<IdentifierInfo>(Buffer.tokens()[5].Payload).Name, utf8(u8"\u03B1\u03B2"));
        EXPECT_EQ(std::get<IdentifierInfo>(Buffer.tokens()[6].Payload).Name, utf8(u8"\u4E2D\u6587"));
        expectError(utf8(0x0301) + "a", DiagnosticKind::InvalidCharacter);
        expectError(utf8(0x0661), DiagnosticKind::InvalidCharacter);
    }

    // Canonically equivalent names share NFC payloads without applying compatibility folding or changing case.
    TEST_F(TokenizerTest, IdentifierNormalizationAndCase)
    {
        const auto Buffer = lex(utf8(u8"e\u0301 \u00E9 \u212A K k \uFB00 \uFF21"));
        expectKinds(Buffer, {TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        EXPECT_EQ(std::get<IdentifierInfo>(Buffer.tokens()[0].Payload).Name, std::get<IdentifierInfo>(Buffer.tokens()[1].Payload).Name);
        EXPECT_EQ(std::get<IdentifierInfo>(Buffer.tokens()[2].Payload).Name, "K");
        EXPECT_NE(std::get<IdentifierInfo>(Buffer.tokens()[3].Payload).Name, std::get<IdentifierInfo>(Buffer.tokens()[4].Payload).Name);
        EXPECT_EQ(std::get<IdentifierInfo>(Buffer.tokens()[5].Payload).Name, utf8(u8"\uFB00"));
        EXPECT_EQ(std::get<IdentifierInfo>(Buffer.tokens()[6].Payload).Name, utf8(u8"\uFF21"));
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

    // Every keyword and symbol terminal in docs/Ink-grammar-Rules.bnf matches token.def bijectively.
    TEST_F(TokenizerTest, SpellingsMatchGrammarDocument)
    {
        std::ifstream Input(INK_GRAMMAR_RULES_PATH, std::ios::binary);
        ASSERT_TRUE(Input);
        std::string Line;
        std::set<std::string> GrammarKeywords;
        std::set<std::string> GrammarSymbols;
        while (std::getline(Input, Line))
        {
            const std::size_t Comment = Line.find("//");
            if (Comment != std::string::npos)
            {
                Line.erase(Comment);
            }
            for (std::size_t Cursor = 0; Cursor < Line.size();)
            {
                const std::size_t Open = Line.find('\'', Cursor);
                if (Open == std::string::npos)
                {
                    break;
                }
                const std::size_t Close = Line.find('\'', Open + 1);
                ASSERT_NE(Close, std::string::npos);
                const std::string Spelling = Line.substr(Open + 1, Close - Open - 1);
                if (isKeywordSpelling(Spelling))
                {
                    GrammarKeywords.insert(Spelling);
                }
                else
                {
                    GrammarSymbols.insert(Spelling);
                }
                Cursor = Close + 1;
            }
        }
        EXPECT_EQ(GrammarKeywords.size(), 52U);
        EXPECT_EQ(GrammarSymbols.size(), 53U);

        for (const std::string& Spelling : GrammarKeywords)
        {
            SCOPED_TRACE(Spelling);
            const auto Buffer = lex(Spelling);
            ASSERT_TRUE(Buffer.succeeded());
            ASSERT_EQ(Buffer.tokens().size(), 2U);
            const TokenKind Kind = Buffer.tokens()[0].Kind;
            EXPECT_TRUE(isKeyword(Kind));
            EXPECT_FALSE(isSymbol(Kind));
            EXPECT_FALSE(isDirective(Kind));
            EXPECT_EQ(lookupKeyword(Spelling), Kind);
            EXPECT_FALSE(lookupDirective(Spelling));
            EXPECT_EQ(tokenSpelling(Kind), Spelling);
            EXPECT_EQ(Buffer.raw(Buffer.tokens()[0]), Spelling);
            expectKinds(lex(Spelling + "_tail"), {TokenKind::Identifier});
        }
        for (const std::string& Spelling : GrammarSymbols)
        {
            SCOPED_TRACE(Spelling);
            const auto Buffer = lex(Spelling);
            ASSERT_TRUE(Buffer.succeeded());
            ASSERT_EQ(Buffer.tokens().size(), 2U);
            const TokenKind Kind = Buffer.tokens()[0].Kind;
            EXPECT_TRUE(isSymbol(Kind));
            EXPECT_FALSE(isKeyword(Kind));
            EXPECT_FALSE(isDirective(Kind));
            EXPECT_EQ(lookupSymbol(Spelling), Kind);
            EXPECT_FALSE(lookupDirective(Spelling));
            EXPECT_EQ(tokenSpelling(Kind), Spelling);
            EXPECT_EQ(Buffer.raw(Buffer.tokens()[0]), Spelling);
        }

        std::set<std::string> DefinedKeywords;
        std::set<std::string> DefinedSymbols;
#define INK_KEYWORD(Name, DisplayName, Spelling) DefinedKeywords.insert(Spelling);
#define INK_SYMBOL(Name, DisplayName, Spelling) DefinedSymbols.insert(Spelling);
#include "ink/frontend/tokenizer/token.def"
#undef INK_SYMBOL
#undef INK_KEYWORD
        EXPECT_EQ(DefinedKeywords, GrammarKeywords);
        EXPECT_EQ(DefinedSymbols, GrammarSymbols);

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
    }

    // Every Layer 1 directive in docs/Ink-Preprocessor-Rules.bnf matches INK_DIRECTIVE bijectively and stays disjoint from keywords and symbols.
    TEST_F(TokenizerTest, SpellingsMatchPreprocessorDocument)
    {
        std::ifstream Input(INK_PREPROCESSOR_RULES_PATH, std::ios::binary);
        ASSERT_TRUE(Input);
        std::string Line;
        std::set<std::string> PreprocessorDirectives;
        std::set<std::string> PreprocessorKeywords;
        std::set<std::string> PreprocessorSymbols;
        while (std::getline(Input, Line))
        {
            const std::size_t Comment = Line.find("//");
            if (Comment != std::string::npos)
            {
                Line.erase(Comment);
            }
            for (std::size_t Cursor = 0; Cursor < Line.size();)
            {
                const std::size_t Open = Line.find('\'', Cursor);
                if (Open == std::string::npos)
                {
                    break;
                }
                const std::size_t Close = Line.find('\'', Open + 1);
                ASSERT_NE(Close, std::string::npos);
                const std::string Spelling = Line.substr(Open + 1, Close - Open - 1);
                if (Spelling.size() > 1 && Spelling[0] == '#' && isKeywordSpelling(std::string_view(Spelling).substr(1)))
                {
                    PreprocessorDirectives.insert(Spelling);
                }
                else if (isKeywordSpelling(Spelling))
                {
                    PreprocessorKeywords.insert(Spelling);
                }
                else
                {
                    PreprocessorSymbols.insert(Spelling);
                }
                Cursor = Close + 1;
            }
        }
        EXPECT_EQ(PreprocessorDirectives.size(), 4U);
        EXPECT_EQ(PreprocessorKeywords.size(), 3U);
        EXPECT_EQ(PreprocessorSymbols.size(), 18U);

        for (const std::string& Spelling : PreprocessorDirectives)
        {
            SCOPED_TRACE(Spelling);
            const auto Buffer = lex(Spelling);
            ASSERT_TRUE(Buffer.succeeded());
            ASSERT_EQ(Buffer.tokens().size(), 2U);
            const TokenKind Kind = Buffer.tokens()[0].Kind;
            EXPECT_TRUE(isDirective(Kind));
            EXPECT_FALSE(isKeyword(Kind));
            EXPECT_FALSE(isSymbol(Kind));
            EXPECT_EQ(lookupDirective(Spelling), Kind);
            EXPECT_FALSE(lookupKeyword(Spelling));
            EXPECT_FALSE(lookupSymbol(Spelling));
            EXPECT_EQ(tokenSpelling(Kind), Spelling);
            EXPECT_EQ(Buffer.raw(Buffer.tokens()[0]), Spelling);
            EXPECT_EQ(matchSymbolPrefix(Spelling), TokenKind::Hash);
        }

        std::set<std::string> DefinedDirectives;
        std::set<std::string> DefinedKeywords;
        std::set<std::string> DefinedSymbols;
#define INK_DIRECTIVE(Name, DisplayName, Spelling) DefinedDirectives.insert(Spelling);
#define INK_KEYWORD(Name, DisplayName, Spelling) DefinedKeywords.insert(Spelling);
#define INK_SYMBOL(Name, DisplayName, Spelling) DefinedSymbols.insert(Spelling);
#include "ink/frontend/tokenizer/token.def"
#undef INK_SYMBOL
#undef INK_KEYWORD
#undef INK_DIRECTIVE
        EXPECT_EQ(DefinedDirectives, PreprocessorDirectives);
        for (const std::string& Spelling : PreprocessorKeywords)
        {
            EXPECT_TRUE(DefinedKeywords.contains(Spelling)) << Spelling;
        }
        for (const std::string& Spelling : PreprocessorSymbols)
        {
            EXPECT_TRUE(DefinedSymbols.contains(Spelling)) << Spelling;
        }

        expectKinds(lex("elif endif"), {TokenKind::KwElif, TokenKind::Identifier});
        EXPECT_EQ(lookupKeyword("elif"), TokenKind::KwElif);
        EXPECT_FALSE(lookupKeyword("endif"));
        EXPECT_STREQ(tokenKindName(TokenKind::HashIf), "HASH_IF");
        EXPECT_STREQ(tokenKindName(TokenKind::HashElif), "HASH_ELIF");
        EXPECT_STREQ(tokenKindName(TokenKind::HashElse), "HASH_ELSE");
        EXPECT_STREQ(tokenKindName(TokenKind::HashEndif), "HASH_ENDIF");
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
