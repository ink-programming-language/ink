#include "parser_test_support.h"

#include "../../lib/frontend/parser/token_cursor.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>

namespace ink::frontend::parser::test
{
    // Flat erroneous else-if chains must not grow the host stack or leak the final branch into the surrounding list.
    TEST_F(ParserTest, RecoversLongComptimeElseIfChainsInAllSlots)
    {
        constexpr std::size_t Count = 4096U;
        const auto makeChain = [](std::string Branch)
        {
            std::string Source = "comptime if (true) " + Branch;
            for (std::size_t Index = 0; Index < Count; ++Index)
            {
                Source += Index < Count / 2U ? " else if (true) " : " else comptime if (true) ";
                Source += Branch;
            }
            return Source + " elif (false) " + Branch + " else " + Branch;
        };
        const auto checkChain = [&](std::string Source)
        {
            const auto Unit = parseSource(Source);
            ASSERT_FALSE(Unit.Succeeded);
            ASSERT_NE(Unit.Root, nullptr);
            ASSERT_EQ(Unit.Root->Items.size(), 2U);
            EXPECT_TRUE(ast::isa<ast::FuncDecl>(Unit.Root->Items.back()));
            ASSERT_EQ(Diagnostics.diagnostics().size(), Count);
            EXPECT_TRUE(std::ranges::all_of(Diagnostics.diagnostics(), [](const core::Diagnostic& Entry)
                                            {
                                                return Entry.Kind == DiagnosticKind::ParserInvalidSyntax;
                                            }));
            const auto [Quoted, Slot] = replayQuoteBody(ast::CodeSlotKind::Decl, std::move(Source));
            ASSERT_TRUE(Quoted.Succeeded);
            EXPECT_FALSE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 2U);
            EXPECT_TRUE(ast::isa<ast::FuncDecl>(Slot.Decls.back()));
            EXPECT_EQ(Diagnostics.diagnostics().size(), Count);
        };
        checkChain(makeChain("${}") + " func ok() -> void {}");
        checkChain("func f() -> void { " + makeChain("{}") + " return; } func ok() -> void {}");
        checkChain("struct S : " + makeChain("Base") + ", Other {} func ok() -> void {}");
    }

    // Every unterminated condition starts a fresh statement. Repeated lookahead must still recover the following declaration.
    TEST_F(ParserTest, RecoversRepeatedUnterminatedConditions)
    {
        constexpr std::size_t Count = 10000U;
        std::string Source = "func f() -> void { ";
        for (std::size_t Index = 0; Index < Count; ++Index)
        {
            Source += "if (x ";
        }
        Source += "} func ok() -> void {}";
        const auto Unit = parseSource(std::move(Source));
        ASSERT_FALSE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 2U);
        const auto* Func = ast::dynCast<ast::FuncDecl>(Unit.Root->Items.front());
        ASSERT_NE(Func, nullptr);
        ASSERT_NE(Func->Body, nullptr);
        EXPECT_EQ(Func->Body->Statements.size(), Count);
        EXPECT_TRUE(ast::isa<ast::FuncDecl>(Unit.Root->Items.back()));
        EXPECT_EQ(Diagnostics.diagnostics().size(), 2U * Count);
    }

    // Caching nested mismatches must leave balanced groups and the main cursor untouched, including at implicit EOF.
    TEST_F(ParserTest, FailedLookaheadPreservesBalancedSiblings)
    {
        const auto Tokens = frontend::test::tokenizeMemory(Context, "([()]({} ] ()");
        ASSERT_TRUE(Tokens.succeeded());
        const auto checkScan = [](const TokenCursor& Cursor)
        {
            EXPECT_FALSE(Cursor.lookahead().skipBalancedDelimiter());
            EXPECT_TRUE(Cursor.lookahead(1).skipBalancedDelimiter());
            EXPECT_FALSE(Cursor.lookahead(5).skipBalancedDelimiter());
            EXPECT_TRUE(Cursor.lookahead(6).skipBalancedDelimiter());
            EXPECT_EQ(Cursor.progressStamp(), 0U);
        };
        const TokenCursor Full(Tokens);
        checkScan(Full);
        EXPECT_TRUE(Full.lookahead(9).skipBalancedDelimiter());
        const TokenCursor Slice(std::span(Tokens.tokens()).first(8), Tokens.source());
        checkScan(Slice);
    }

    // A missing semicolon must preserve the next dynamic label and splice in both source and quote replay.
    TEST_F(ParserTest, RecoveryStopsAtCompleteInterpolatedStatements)
    {
        const std::string Body = "var x = 1 $#(lbl): while (ok) {} var y = 2 $(item); return;";
        const auto checkStatements = [&](std::span<const ast::Stmt* const> Statements)
        {
            ASSERT_EQ(Statements.size(), 5U);
            EXPECT_TRUE(ast::isa<ast::LabeledStmt>(Statements[1]));
            EXPECT_TRUE(ast::isa<ast::ExprStmt>(Statements[3]));
            EXPECT_TRUE(ast::isa<ast::ReturnStmt>(Statements.back()));
            ASSERT_EQ(Diagnostics.diagnostics().size(), 2U);
            for (const auto& Entry : Diagnostics.diagnostics())
            {
                EXPECT_EQ(Entry.Kind, DiagnosticKind::ParserExpectedToken);
            }
        };
        const auto Unit = parseSource("func f() -> void { " + Body + " }");
        ASSERT_FALSE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 1U);
        const auto* Func = ast::dynCast<ast::FuncDecl>(Unit.Root->Items.front());
        ASSERT_NE(Func, nullptr);
        ASSERT_NE(Func->Body, nullptr);
        checkStatements(Func->Body->Statements);
        const auto [Quoted, Slot] = replayQuoteBody(ast::CodeSlotKind::Stmt, Body);
        ASSERT_TRUE(Quoted.Succeeded);
        EXPECT_FALSE(Slot.Succeeded);
        checkStatements(Slot.Statements);
    }

    // An invalid dynamic declaration name is discarded atomically, and a subsequent valid splice remains a declaration.
    TEST_F(ParserTest, DeclarationRecoveryNeverSplitsAnInterpolation)
    {
        const std::string Body = "const a: T = x $#(name); const b: T = y $(item); func ok() -> void {}";
        const auto checkDecls = [&](std::span<const ast::Decl* const> Decls)
        {
            ASSERT_EQ(Decls.size(), 4U);
            EXPECT_TRUE(ast::isa<ast::SpliceDecl>(Decls[2]));
            EXPECT_TRUE(ast::isa<ast::FuncDecl>(Decls.back()));
            EXPECT_EQ(Diagnostics.diagnostics().size(), 2U);
        };
        const auto Unit = parseSource(Body);
        ASSERT_FALSE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        checkDecls(Unit.Root->Items);
        const auto [Quoted, Slot] = replayQuoteBody(ast::CodeSlotKind::Decl, Body);
        ASSERT_TRUE(Quoted.Succeeded);
        EXPECT_FALSE(Slot.Succeeded);
        checkDecls(Slot.Decls);
    }

    // Invalid interpolations, outer substitutions and overflowing dollar runs fail before consuming an owner.
    TEST_F(ParserTest, RejectsMalformedReplayPayloadsBeforeAllocatingAnOwner)
    {
        ast::ASTContext Replay;
        const auto reject = [&](const ast::QuoteToken& Item)
        {
            Diagnostics.clear();
            const auto Slot = parseCodeSlot(Context, Replay, ast::CodeSlotKind::Expr, {&Item, 1U}, {});
            EXPECT_FALSE(Slot.Succeeded);
            EXPECT_EQ(Slot.SubstitutionOwner, ast::QuoteSubstitution::InvalidOwner);
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::ParserInvalidSyntax);
        };
        using enum ast::QuoteTokenKind;
        reject(ast::QuoteToken::makeRaw({}, ast::QuoteRawToken{static_cast<tokenizer::TokenKind>(255U)}));
        reject(ast::QuoteToken::makeRaw({}, ast::QuoteRawToken{tokenizer::TokenKind::Identifier, tokenizer::Token::InvalidPrePruneOrdinal, core::NAME_None}));
        reject(ast::QuoteToken::makePlaceholder(Splice, {}, {}));
        reject(ast::QuoteToken::makePlaceholder(DynamicIdent, {}, {}));
        reject(ast::QuoteToken::makePlaceholder(Substitution, {}, {}));
        const ast::IntegerLiteralExpr Literal("1", core::NumericBase::Decimal, {});
        const ast::SpliceExpr Bound(&Literal, {}, 1U, {9U, 0U});
        const ast::SpliceExpr Unbound(&Literal, {});
        const ast::DynamicIdentExpr Missing(nullptr, {}, 1U, {9U, 0U});
        reject(ast::QuoteToken::makePlaceholder(Substitution, {}, {&Literal, {}}));
        reject(ast::QuoteToken::makePlaceholder(Substitution, {}, {&Bound, {}, 1U, true}));
        reject(ast::QuoteToken::makePlaceholder(Substitution, {}, {&Unbound, {}}));
        reject(ast::QuoteToken::makePlaceholder(Substitution, {}, {&Missing, {}, 1U, true}));
        ast::QuoteGroupPayload Group;
        Group.Delimiter = static_cast<ast::QuoteDelimiterKind>(255U);
        reject(ast::QuoteToken::makeGroup(DelimitedGroup, {}, Group));
        Group.Delimiter = ast::QuoteDelimiterKind::Brace;
        Group.DollarCount = 2U;
        const auto Escaped = ast::QuoteToken::makeGroup(EscapedSpliceGroup, {}, Group);
        ASSERT_NE(Escaped.group(), nullptr);
        EXPECT_EQ(Escaped.group()->Delimiter, ast::QuoteDelimiterKind::Paren);
        for (const auto Count : {0U, 1U, std::numeric_limits<std::uint32_t>::max()})
        {
            Group.DollarCount = Count;
            reject(ast::QuoteToken::makeGroup(EscapedSpliceGroup, {}, Group));
        }
        Diagnostics.clear();
        const auto Outer = ast::QuoteToken::makePlaceholder(Substitution, {}, {&Bound, {}});
        const auto Slot = parseCodeSlot(Context, Replay, ast::CodeSlotKind::Expr, {&Outer, 1U}, {});
        ASSERT_TRUE(Slot.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Slot.SubstitutionOwner, 1U);
        const auto* Expr = ast::dynCast<ast::SpliceExpr>(Slot.Expression);
        ASSERT_NE(Expr, nullptr);
        EXPECT_EQ(Expr->Inner, &Literal);
        EXPECT_TRUE(Expr->Substitution.belongsTo(9U));
        EXPECT_EQ(Expr->Substitution.Index, 0U);
    }
} // namespace ink::frontend::parser::test
