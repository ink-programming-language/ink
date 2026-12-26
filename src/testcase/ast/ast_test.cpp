#include "../parser/parser_test_support.h"
#include "ink/frontend/ast/ast_arena.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/frontend/ast/ast_visitor.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ink::frontend::ast::test
{
    // A published tree stays read-only through casts, nested lists, variants and borrowed quote payloads.
    static_assert(std::is_same_v<decltype(parser::ParsedUnit::Root), const TranslationUnit*>);
    static_assert(std::is_same_v<decltype(TranslationUnit::Items), std::span<const Decl* const>>);
    static_assert(std::is_same_v<decltype(cast<FuncDecl>(std::declval<TranslationUnit>().Items.front())), const FuncDecl*>);
    static_assert(std::is_same_v<decltype(FuncDecl::Body), const BlockStmt*>);
    static_assert(std::is_same_v<decltype(BlockStmt::Statements), std::span<const Stmt* const>>);
    static_assert(std::is_same_v<decltype(BinaryExpr::Left), const Expr*>);
    static_assert(std::is_same_v<decltype(VarBinding::Type), const TypeNode*>);
    static_assert(std::is_same_v<decltype(StmtInit{}.decl()), const Decl*>);
    static_assert(std::is_same_v<decltype(QuotePlaceholderPayload::Inner), const Expr*>);
    static_assert(std::is_same_v<decltype(parser::ParsedCodeSlot::Expression), const Expr*>);
    static_assert(std::is_same_v<decltype(parser::ParsedCodeSlot::Decls), std::span<const Decl* const>>);
    static_assert(std::is_same_v<decltype(parser::ParsedCodeSlot::Statements), std::span<const Stmt* const>>);
    static_assert(std::is_same_v<decltype(parser::ParsedCodeSlot::Type), const TypeNode*>);

    // Every AST kind-name and enum-name helper returns a non-empty canonical label for every defined enumerator.
    TEST(ASTCommonTest, AllKindAndEnumNameHelpersReturnCanonicalLabels)
    {
        EXPECT_EQ(visibilityKindName(VisibilityKind::Default), "default");
        EXPECT_EQ(visibilityKindName(VisibilityKind::Public), "public");
        EXPECT_EQ(visibilityKindName(VisibilityKind::Private), "private");

        EXPECT_EQ(mutabilityKindName(MutabilityKind::Var), "var");
        EXPECT_EQ(mutabilityKindName(MutabilityKind::Const), "const");

        EXPECT_EQ(refModifierKindName(RefModifierKind::None), "value");
        EXPECT_EQ(refModifierKindName(RefModifierKind::Ref), "ref");
        EXPECT_EQ(refModifierKindName(RefModifierKind::ConstRef), "const ref");

        EXPECT_EQ(forInBindingModeName(ForInBindingMode::Default), "");
        EXPECT_EQ(forInBindingModeName(ForInBindingMode::Var), "var");
        EXPECT_EQ(forInBindingModeName(ForInBindingMode::Const), "const");
        EXPECT_EQ(forInBindingModeName(ForInBindingMode::Ref), "ref");
        EXPECT_EQ(forInBindingModeName(ForInBindingMode::ConstRef), "const ref");

        EXPECT_EQ(memberAccessKindName(MemberAccessKind::Dot), ".");
        EXPECT_EQ(memberAccessKindName(MemberAccessKind::Arrow), "->");
        EXPECT_EQ(memberAccessKindName(MemberAccessKind::QuestionDot), "?.");

        EXPECT_EQ(compositeTypeKindName(CompositeTypeKind::Struct), "struct");
        EXPECT_EQ(compositeTypeKindName(CompositeTypeKind::Class), "class");
        EXPECT_EQ(compositeTypeKindName(CompositeTypeKind::Union), "union");
        EXPECT_EQ(compositeTypeKindName(CompositeTypeKind::Enum), "enum");

        EXPECT_EQ(declSlotKindName(DeclSlotKind::TopLevel), "top-level");
        EXPECT_EQ(declSlotKindName(DeclSlotKind::TypeMember), "type-member");
        EXPECT_EQ(declSlotKindName(DeclSlotKind::InterfaceMember), "interface-member");
        EXPECT_EQ(declSlotKindName(DeclSlotKind::Local), "local");

        EXPECT_EQ(unaryOpKindName(UnaryOpKind::Plus), "+");
        EXPECT_EQ(unaryOpKindName(UnaryOpKind::Minus), "-");
        EXPECT_EQ(unaryOpKindName(UnaryOpKind::LogicalNot), "!");
        EXPECT_EQ(unaryOpKindName(UnaryOpKind::BitNot), "~");
        EXPECT_EQ(unaryOpKindName(UnaryOpKind::Delete), "delete");
        EXPECT_EQ(unaryOpKindName(UnaryOpKind::AddressOf), "&");
        EXPECT_EQ(unaryOpKindName(UnaryOpKind::Deref), "*");
        EXPECT_EQ(unaryOpKindName(UnaryOpKind::ConstPointer), "*const");
        EXPECT_EQ(unaryOpKindName(UnaryOpKind::ConstReference), "&const");

        EXPECT_EQ(binaryOpKindName(BinaryOpKind::OrElse), "orelse");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::LogicalOr), "||");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::LogicalAnd), "&&");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::Equal), "==");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::NotEqual), "!=");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::Less), "<");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::LessEqual), "<=");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::Greater), ">");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::GreaterEqual), ">=");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::In), "in");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::NotIn), "!in");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::BitOr), "|");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::BitXor), "^");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::BitAnd), "&");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::ShiftLeft), "<<");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::ShiftRight), ">>");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::Add), "+");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::Sub), "-");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::Mul), "*");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::Div), "/");
        EXPECT_EQ(binaryOpKindName(BinaryOpKind::Mod), "%");

        EXPECT_EQ(assignOpKindName(AssignOpKind::Assign), "=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::PlusAssign), "+=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::MinusAssign), "-=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::StarAssign), "*=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::SlashAssign), "/=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::PercentAssign), "%=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::AmpAssign), "&=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::PipeAssign), "|=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::CaretAssign), "^=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::ShiftLeftAssign), "<<=");
        EXPECT_EQ(assignOpKindName(AssignOpKind::ShiftRightAssign), ">>=");

        EXPECT_EQ(codeSlotKindName(CodeSlotKind::Expr), "Expr");
        EXPECT_EQ(codeSlotKindName(CodeSlotKind::Base), "Base");
        EXPECT_EQ(quoteDelimiterKindName(QuoteDelimiterKind::Brace), "{}");
        EXPECT_EQ(quoteDelimiterKindName(QuoteDelimiterKind::Paren), "()");
        EXPECT_EQ(quoteDelimiterKindName(QuoteDelimiterKind::Bracket), "[]");

#define INK_AST_DECL(KindValue, ClassName) EXPECT_EQ(declKindName(DeclKind::KindValue), #ClassName);
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL

#define INK_AST_STMT(KindValue, ClassName) EXPECT_EQ(stmtKindName(StmtKind::KindValue), #ClassName);
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT

#define INK_AST_EXPR(KindValue, ClassName) EXPECT_EQ(exprKindName(ExprKind::KindValue), #ClassName);
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR

#define INK_AST_TYPE(KindValue, ClassName) EXPECT_EQ(typeKindName(TypeKind::KindValue), #ClassName);
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
    }

    // Unrepresentable alignment and padded sizes are rejected cleanly, extreme configs clamp to MaximumCapacity, and moving an ASTArena preserves all previously allocated addresses.
    TEST(ASTArenaTest, ClampsLimitsRejectsUnrepresentableAllocationsAndPreservesPointersAcrossMoves)
    {
        constexpr ASTArenaConfig Defaults{};
        static_assert(Defaults.InitialSlabBytes == core::MonotonicByteArenaConfig::DefaultInitialSlabBytes);
        static_assert(Defaults.MaxSlabBytes == core::MonotonicByteArenaConfig::DefaultMaxSlabBytes);
        static_assert(Defaults.SlabGrowthFactor == core::MonotonicByteArenaConfig::DefaultSlabGrowthFactor);
        ASTArena Arena;
        const auto Saved = Arena.allocateString("before");
        constexpr auto Maximum = std::numeric_limits<std::size_t>::max();
        EXPECT_EQ(Arena.allocateRaw(1, Maximum), nullptr);
        EXPECT_EQ(Arena.allocateRaw(Maximum, 64), nullptr);
        EXPECT_EQ(Arena.allocateRaw(std::numeric_limits<std::ptrdiff_t>::max(), 128), nullptr);
        EXPECT_NE(Arena.allocateRaw(0, 0), nullptr);
        EXPECT_EQ(Arena.allocateString("after"), "after");
        EXPECT_EQ(Saved, "before");

        // Zero initial slab and extreme MaxSlabBytes configs clamp cleanly without losing slab space on oversized requests.
        ASTArena ExtremeArena(ASTArenaConfig{0U, Maximum, 2U});
        const std::string_view First = ExtremeArena.allocateString("ok");
        EXPECT_EQ(First, "ok");
        void* Oversized = ExtremeArena.allocateRaw(256U, 16U);
        ASSERT_NE(Oversized, nullptr);
        EXPECT_EQ(ExtremeArena.allocateString("tail"), "tail");
        EXPECT_EQ(First, "ok");

        // Moving an arena transfers slab ownership without invalidating existing pointers or views.
        ASTArena MovedArena(std::move(ExtremeArena));
        EXPECT_EQ(First, "ok");
        EXPECT_EQ(MovedArena.allocateString("after-move"), "after-move");
        EXPECT_EQ(First, "ok");

        // Read-only spans follow the same copy path as arrays, mutable spans and vectors.
        ASTContext Context;
        const std::array<std::uint32_t, 3> Arr = {10U, 20U, 30U};
        std::uint32_t RawArr[2] = {40U, 50U};
        std::vector<std::uint32_t> Vec = {60U, 70U};
        const auto FromArray = Context.copySpan(Arr);
        const auto FromRaw = Context.copySpan(RawArr);
        const auto FromMutSpan = Context.copySpan(std::span<std::uint32_t>(RawArr));
        const auto FromConstSpan = Context.copySpan(FromMutSpan);
        static_assert(std::is_same_v<decltype(FromConstSpan), const std::span<const std::uint32_t>>);
        RawArr[1] = 99U;
        const auto FromVec = Context.copySpan(Vec);
        ASSERT_EQ(FromArray.size(), 3U);
        EXPECT_EQ(FromArray[1], 20U);
        ASSERT_EQ(FromRaw.size(), 2U);
        EXPECT_EQ(FromRaw[0], 40U);
        ASSERT_EQ(FromMutSpan.size(), 2U);
        EXPECT_EQ(FromMutSpan[1], 50U);
        ASSERT_EQ(FromConstSpan.size(), 2U);
        EXPECT_NE(FromConstSpan.data(), FromMutSpan.data());
        EXPECT_EQ(FromConstSpan[1], 50U);
        ASSERT_EQ(FromVec.size(), 2U);
        EXPECT_EQ(FromVec[0], 60U);
    }

    // Oversized requests and rejected requests must both leave the current slab's remaining bytes available for the next allocation.
    TEST(ASTArenaTest, PreservesActiveSlabAcrossOversizedAndRejectedRequests)
    {
        ASTArena Arena(ASTArenaConfig{64U, 64U, 1U});
        auto* First = static_cast<std::byte*>(Arena.allocateRaw(8, 1));
        ASSERT_NE(First, nullptr);
        auto* Large = static_cast<std::byte*>(Arena.allocateRaw(128, 1));
        ASSERT_NE(Large, nullptr);
        Large[0] = std::byte{42};
        EXPECT_EQ(Arena.allocateRaw(std::numeric_limits<std::size_t>::max(), 1), nullptr);
        auto* Tail = static_cast<std::byte*>(Arena.allocateRaw(56, 1));
        ASSERT_EQ(Tail, First + 8);
        Tail[0] = std::byte{7};
        EXPECT_EQ(Large[0], std::byte{42});
    }

    // A growth factor that would exceed the cap still makes the whole capped slab available, including its last byte.
    TEST(ASTArenaTest, CapsSlabGrowthBeforeMultiplication)
    {
        ASTArena Arena(ASTArenaConfig{8U, 12U, std::numeric_limits<std::size_t>::max()});
        ASSERT_NE(Arena.allocateRaw(8, 1), nullptr);
        auto* Start = static_cast<std::byte*>(Arena.allocateRaw(8, 1));
        ASSERT_NE(Start, nullptr);
        EXPECT_EQ(Arena.allocateRaw(4, 1), Start + 8);
    }

    // ASTArena preserves over-aligned pointer alignment across repeated allocations within reused slabs as well as across slab transitions without overlapping memory.
    TEST(ASTArenaTest, AlignsOverAlignedAllocationsAcrossReusedAndNewArenaSlabs)
    {
        struct alignas(64) OverAligned64
        {
                std::uint64_t Words[8];
        };

        struct alignas(128) OverAligned128
        {
                std::uint64_t Words[16];
        };

        ASTArena Arena;
        std::vector<OverAligned64*> Items64;
        std::vector<OverAligned128*> Items128;

        for (std::uint64_t Index = 0; Index < 64; ++Index)
        {
            const std::string_view Tag = Arena.allocateString("x");
            EXPECT_EQ(Tag, "x");

            OverAligned64* Item64 = Arena.allocate<OverAligned64>();
            ASSERT_NE(Item64, nullptr);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Item64) % alignof(OverAligned64), 0U);
            for (std::uint64_t WordIndex = 0; WordIndex < 8; ++WordIndex)
            {
                Item64->Words[WordIndex] = (Index << 8U) | WordIndex;
            }
            Items64.push_back(Item64);

            OverAligned128* Item128 = Arena.allocate<OverAligned128>();
            ASSERT_NE(Item128, nullptr);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Item128) % alignof(OverAligned128), 0U);
            for (std::uint64_t WordIndex = 0; WordIndex < 16; ++WordIndex)
            {
                Item128->Words[WordIndex] = 0xA500000000000000ULL | (Index << 8U) | WordIndex;
            }
            Items128.push_back(Item128);

            const OverAligned64 TemplateArray[2] = {{{Index, 1, 2, 3, 4, 5, 6, 7}}, {{Index + 100, 1, 2, 3, 4, 5, 6, 7}}};
            const std::span<OverAligned64> Copied = Arena.allocateArray(std::span<const OverAligned64>(TemplateArray));
            ASSERT_EQ(Copied.size(), 2U);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Copied.data()) % alignof(OverAligned64), 0U);

            void* RawNonPow2 = Arena.allocateRaw(17, 96);
            ASSERT_NE(RawNonPow2, nullptr);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(RawNonPow2) % 128U, 0U);
        }

        for (std::uint64_t Index = 0; Index < Items64.size(); ++Index)
        {
            for (std::uint64_t WordIndex = 0; WordIndex < 8; ++WordIndex)
            {
                EXPECT_EQ(Items64[Index]->Words[WordIndex], (Index << 8U) | WordIndex);
            }
            for (std::uint64_t WordIndex = 0; WordIndex < 16; ++WordIndex)
            {
                EXPECT_EQ(Items128[Index]->Words[WordIndex], 0xA500000000000000ULL | (Index << 8U) | WordIndex);
            }
        }
    }

    template <typename Family, typename ErrorNode, typename Sibling>
    void expectErrorNodeCasts(auto ExpectedKind)
    {
        constexpr auto Span = core::SourceRange::fromByteOffsets(2, 5);
        ErrorNode Error(Span);
        Family* Mutable = &Error;
        const Family* Published = Mutable;
        const Family* Missing = nullptr;
        static_assert(std::is_same_v<decltype(dynCast<ErrorNode>(Mutable)), ErrorNode*>);
        static_assert(std::is_same_v<decltype(dynCast<ErrorNode>(Published)), const ErrorNode*>);
        EXPECT_EQ(Published->getKind(), ExpectedKind);
        EXPECT_EQ(Published->getSourceRange(), Span);
        EXPECT_TRUE(isa<Family>(Published));
        EXPECT_EQ(dynCast<ErrorNode>(Mutable), &Error);
        EXPECT_EQ(dynCast<ErrorNode>(Published), &Error);
        EXPECT_EQ(dynCast<Sibling>(Published), nullptr);
        EXPECT_FALSE(isa<Family>(Missing));
        EXPECT_EQ(dynCast<ErrorNode>(Missing), nullptr);
    }

    // Each family accepts its tagged error node, rejects siblings and nulls, and preserves constness and the source range.
    TEST(ASTCommonTest, ErrorNodeCastsPreserveFamilyAndSourceRange)
    {
        expectErrorNodeCasts<Decl, ErrorDecl, FuncDecl>(DeclKind::Error);
        expectErrorNodeCasts<Stmt, ErrorStmt, BlockStmt>(StmtKind::Error);
        expectErrorNodeCasts<Expr, ErrorExpr, BinaryExpr>(ExprKind::Error);
        expectErrorNodeCasts<TypeNode, ErrorType, NamedType>(TypeKind::Error);
    }

    // Unspecialized visitors return a default value on either edge, while family-level overrides receive the original node and argument.
    TEST(ASTVisitorTest, FallsBackToTheCorrectFamilyForAllFourErrorKinds)
    {
        struct FamilyVisitor : ASTVisitor<int>
        {
                int visitDecl(const Decl&, int Offset) const
                {
                    return Offset + 1;
                }

                int visitStmt(const Stmt&, int Offset) const
                {
                    return Offset + 2;
                }

                int visitExpr(const Expr&, int Offset) const
                {
                    return Offset + 3;
                }

                int visitTypeNode(const TypeNode&, int Offset) const
                {
                    return Offset + 4;
                }
        };

        ASTVisitor<int> Defaults;
        const FamilyVisitor Visitor;
        const auto check = [&](auto Node, int Tag)
        {
            EXPECT_EQ(Defaults.visit(Node), 0);
            EXPECT_EQ(Defaults.visit(std::as_const(Node)), 0);
            EXPECT_EQ(Visitor.visit(Node, 10), 10 + Tag);
            EXPECT_EQ(Visitor.visit(std::as_const(Node), 20), 20 + Tag);
        };
        check(ErrorDecl({}), 1);
        check(ErrorStmt({}), 2);
        check(ErrorExpr({}), 3);
        check(ErrorType({}), 4);
    }

    // Construction can still edit a newly allocated node, while a const edge selects the read-only overload.
    TEST(ASTVisitorTest, DistinguishesConstructionFromPublishedEdges)
    {
        struct Visitor final : ExprVisitor<bool>
        {
                bool visitCharLiteralExpr(CharLiteralExpr& Literal)
                {
                    Literal.Value = U'b';
                    return true;
                }

                bool visitCharLiteralExpr(const CharLiteralExpr&)
                {
                    return false;
                }
        };
        ASTContext Context;
        auto* Literal = Context.make<CharLiteralExpr>(U'a', false, core::SourceRange{});
        Visitor Visit;
        EXPECT_TRUE(Visit.visit(*Literal));
        const SpliceExpr Splice(Literal, {});
        EXPECT_FALSE(Visit.visit(*Splice.Inner));
        EXPECT_EQ(cast<CharLiteralExpr>(Splice.Inner)->Value, U'b');
    }

    // ASTVisitor (const, mutable, and forwarded extra arguments) and RTTI-free isa/dynCast/cast including base class checks work across all four node families.
    TEST(ASTVisitorTest, SupportsConstMutableForwardedVisitorsAndBaseClassCasting)
    {
        static_assert(!std::is_copy_assignable_v<Expr>);
        static_assert(!std::is_copy_assignable_v<Stmt>);
        static_assert(!std::is_copy_assignable_v<Decl>);
        static_assert(!std::is_copy_assignable_v<TypeNode>);

        core::SourceManager Sources;
        core::DiagnosticEngine DiagEngine;
        FrontendContext Context(Sources, DiagEngine);
        const auto Lexed = frontend::test::tokenizeMemory(Context, "const A: i32 = 1 + 2;\nfunc f() -> void { switch (A) { case 1: { return; } } }\n");
        ASSERT_TRUE(Lexed.succeeded());
        const preprocessor::PreprocessorEnvironment Env;
        const auto Preprocessed = preprocessor::preprocess(Context, Lexed, Env);
        ASSERT_TRUE(Preprocessed.succeeded());
        const auto Unit = parser::parse(Context, Preprocessed);
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 2U);

        struct CombinedVisitor final : public ASTVisitor<int>
        {
                int MutableCount = 0;

                int visitVarDecl(const VarDecl&, int Scale)
                {
                    ++MutableCount;
                    return 1 * Scale;
                }

                int visitFuncDecl(const FuncDecl&, int Scale)
                {
                    ++MutableCount;
                    return 2 * Scale;
                }

                int visitBinaryExpr(const BinaryExpr&, int Scale) const
                {
                    return 3 * Scale;
                }

                int visitSwitchStmt(const SwitchStmt&, int Scale) const
                {
                    return 4 * Scale;
                }

                int visitNamedType(const NamedType&, int Scale) const
                {
                    return 5 * Scale;
                }
        };

        CombinedVisitor Visitor;
        EXPECT_EQ(Visitor.visit(*Unit.Root->Items[0], 10), 10);
        EXPECT_EQ(Visitor.visit(*Unit.Root->Items[1], 10), 20);
        EXPECT_EQ(Visitor.MutableCount, 2);

        const auto* Var = dynCast<VarDecl>(Unit.Root->Items[0]);
        ASSERT_NE(Var, nullptr);
        EXPECT_TRUE(isa<Decl>(Unit.Root->Items[0]));
        EXPECT_EQ(dynCast<FuncDecl>(Unit.Root->Items[0]), nullptr);
        EXPECT_TRUE(isa<FuncDecl>(Unit.Root->Items[1]));
        const auto* Fn = cast<FuncDecl>(Unit.Root->Items[1]);
        ASSERT_FALSE(Var->Bindings.empty());
        ASSERT_NE(Var->Bindings[0].Init, nullptr);
        ASSERT_NE(Var->Bindings[0].Type, nullptr);
        EXPECT_TRUE(isa<Expr>(Var->Bindings[0].Init));
        EXPECT_TRUE(isa<TypeNode>(Var->Bindings[0].Type));
        const CombinedVisitor& ConstVisitor = Visitor;
        EXPECT_EQ(ConstVisitor.visit(*Var->Bindings[0].Init, 2), 6);
        EXPECT_EQ(ConstVisitor.visit(*Var->Bindings[0].Type, 2), 10);
        ASSERT_NE(Fn->Body, nullptr);
        ASSERT_FALSE(Fn->Body->Statements.empty());
        EXPECT_TRUE(isa<Stmt>(Fn->Body->Statements[0]));
        EXPECT_EQ(ConstVisitor.visit(*Fn->Body->Statements[0], 2), 8);
    }
} // namespace ink::frontend::ast::test
