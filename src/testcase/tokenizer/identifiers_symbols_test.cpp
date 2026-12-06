#include "tokenizer_test_support.h"

#include <cctype>
#include <fstream>
#include <set>
#include <string>

namespace ink::frontend::tokenizer::test
{
    namespace
    {
        bool isLowerAlphaWord(std::string_view Text) noexcept
        {
            if (Text.empty())
            {
                return false;
            }
            for (const unsigned char Character : Text)
            {
                if (Character < 'a' || Character > 'z')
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

    // Newly added language keywords are reserved only as exact lowercase spellings.
    TEST_F(TokenizerTest, RedesignedGrammarKeywordsAreReserved)
    {
        expectKinds(lex("assoc case deinit extend false init is lambda null quote ref self static struct super template true try union using where"), {TokenKind::KwAssoc, TokenKind::KwCase, TokenKind::KwDeinit, TokenKind::KwExtend, TokenKind::KwFalse, TokenKind::KwInit, TokenKind::KwIs, TokenKind::KwLambda, TokenKind::KwNull, TokenKind::KwQuote, TokenKind::KwRef, TokenKind::KwSelf, TokenKind::KwStatic, TokenKind::KwStruct, TokenKind::KwSuper, TokenKind::KwTemplate, TokenKind::KwTrue, TokenKind::KwTry, TokenKind::KwUnion, TokenKind::KwUsing, TokenKind::KwWhere});
        expectKinds(lex("Self True False Try Struct struct_name template2 using_ inout ref_ Case Lambda"), {TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        EXPECT_FALSE(lookupKeyword("inout"));
        EXPECT_EQ(tokenSpelling(TokenKind::KwCase), "case");
        EXPECT_STREQ(tokenKindName(TokenKind::KwCase), "KW_CASE");
        EXPECT_EQ(tokenSpelling(TokenKind::KwLambda), "lambda");
        EXPECT_STREQ(tokenKindName(TokenKind::KwLambda), "KW_LAMBDA");
        EXPECT_EQ(tokenSpelling(TokenKind::KwRef), "ref");
        EXPECT_STREQ(tokenKindName(TokenKind::KwRef), "KW_REF");
        EXPECT_EQ(tokenSpelling(TokenKind::KwTemplate), "template");
        EXPECT_STREQ(tokenKindName(TokenKind::KwTemplate), "KW_TEMPLATE");
        EXPECT_EQ(tokenSpelling(TokenKind::KwTry), "try");
        EXPECT_STREQ(tokenKindName(TokenKind::KwTry), "KW_TRY");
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
        const auto Buffer = lex("default export extern implements property switch bool int32 let field class_field extends external asx _as AS Match yield_");
        ASSERT_TRUE(Buffer.succeeded());
        ASSERT_EQ(Buffer.tokens().size(), 19U);
        for (std::size_t Index = 0; Index + 1 < Buffer.tokens().size(); ++Index)
        {
            EXPECT_EQ(Buffer.tokens()[Index].Kind, TokenKind::Identifier) << Buffer.raw(Buffer.tokens()[Index]);
        }
        for (const char* Removed : {"default", "export", "extern", "implements", "property", "switch"})
        {
            EXPECT_FALSE(lookupKeyword(Removed)) << Removed;
        }
        expectKinds(lex("case do lambda match yield"), {TokenKind::KwCase, TokenKind::KwDo, TokenKind::KwLambda, TokenKind::KwMatch, TokenKind::KwYield});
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
                if (isLowerAlphaWord(Spelling))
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
        EXPECT_EQ(GrammarKeywords.size(), 45U);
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
            EXPECT_EQ(lookupKeyword(Spelling), Kind);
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
            EXPECT_EQ(lookupSymbol(Spelling), Kind);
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
        EXPECT_STREQ(tokenKindName(TokenKind::EndOfFile), "END_OF_FILE");
        EXPECT_STREQ(tokenKindName(TokenKind::CharLiteral), "CHAR_LITERAL");
    }

    // Overlapping operator prefixes always choose the longest supported token, including range, spread, attribute and decorator symbols.
    TEST_F(TokenizerTest, LongestOperatorMatch)
    {
        expectKinds(lex("<<=<< < >>=>> > ... ..= .. . + - ?? ?. ? => = -> - : # $ @"), {TokenKind::ShiftLeftAssign, TokenKind::ShiftLeft, TokenKind::Less, TokenKind::ShiftRightAssign, TokenKind::ShiftRight, TokenKind::Greater, TokenKind::Ellipsis, TokenKind::DotDotEqual, TokenKind::DotDot, TokenKind::Dot, TokenKind::Plus, TokenKind::Minus, TokenKind::NullCoalesce, TokenKind::QuestionDot, TokenKind::Question, TokenKind::FatArrow, TokenKind::Assign, TokenKind::Arrow, TokenKind::Minus, TokenKind::Colon, TokenKind::Hash, TokenKind::Dollar, TokenKind::At});
        expectKinds(lex(">>>= ==== &&& ||| +++ --- :: .... ..... ..=."), {TokenKind::ShiftRight, TokenKind::GreaterEqual, TokenKind::EqualEqual, TokenKind::EqualEqual, TokenKind::AmpAmp, TokenKind::Amp, TokenKind::PipePipe, TokenKind::Pipe, TokenKind::Plus, TokenKind::Plus, TokenKind::Plus, TokenKind::Minus, TokenKind::Minus, TokenKind::Minus, TokenKind::Colon, TokenKind::Colon, TokenKind::Ellipsis, TokenKind::Dot, TokenKind::Ellipsis, TokenKind::DotDot, TokenKind::DotDotEqual, TokenKind::Dot});
        expectKinds(lex("from .. import a; from ... import b; #[attr] @dec"), {TokenKind::KwFrom, TokenKind::DotDot, TokenKind::KwImport, TokenKind::Identifier, TokenKind::Semicolon, TokenKind::KwFrom, TokenKind::Ellipsis, TokenKind::KwImport, TokenKind::Identifier, TokenKind::Semicolon, TokenKind::Hash, TokenKind::LBracket, TokenKind::Identifier, TokenKind::RBracket, TokenKind::At, TokenKind::Identifier});
    }
} // namespace ink::frontend::tokenizer::test
