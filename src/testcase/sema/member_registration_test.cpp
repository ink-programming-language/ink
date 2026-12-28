#include "sema_test_helpers.h"

#include "ink/sema/query/query_engine.h"

#include <algorithm>
#include <string>
#include <variant>

namespace ink::sema::test
{
    // basic-namespace-single: point to both direct field declarations, including a collision with a static field.
    TEST(MemberRegistrationTest, DuplicateFieldIdentifiesBothDeclarations)
    {
        for (const auto* Second : {"var n: u8;", "static const n: i32 = 0;"})
        {
            const auto Source = std::string("struct Pair { var n: i32; ") + Second + " }";
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            const auto Result = Harness.compile();
            EXPECT_FALSE(Result.Succeeded);
            EXPECT_TRUE(Result.HirModules.empty());
            INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaDuplicateFieldName));
            EXPECT_STREQ(Error->code(), "INK-S0211");
            EXPECT_EQ(Error->Span.getBegin().getByteOffset(), Source.rfind("n:"));
            EXPECT_EQ(core::sourceTextInRange(Source, Error->Span), "n");
            ASSERT_EQ(Error->Related.size(), 1U);
            EXPECT_EQ(Error->Related.front().Kind, core::DiagnosticRelatedKind::PreviousDeclaration);
            EXPECT_EQ(Error->Related.front().Span.getBegin().getByteOffset(), Source.find("n:"));
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
        }
    }

    // basic-decl-context: only fields share the field-specific diagnostic, and enum cases are host-restricted.
    TEST(MemberRegistrationTest, MemberNamespaceAndDeclarationContext)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct S { var n: u8; func n(&self) -> void {} }", SemaDuplicateDeclaration);
        expectSourceDiagnostic("struct S { using T = u8; struct T {} }", SemaDuplicateDeclaration);
        expectSourceDiagnostic("enum E { case A, B; case A; }", SemaDuplicateDeclaration);
        expectSourceDiagnostic("enum E { var x: i32; }", SemaEnumInstanceFieldForbidden);
        expectSourceDiagnostic("struct S { case A; }", SemaEnumCaseOutsideEnum);
        expectSourceDiagnostic("struct S { static var count: i32; }", SemaRuntimeGlobalMissingInit);
        expectSourceDiagnostic("struct S { static comptime const count: i32; }", SemaComptimeConstMissingInit);
        expectSourceDiagnostic("struct S { var Self: u8; }", SemaInvalidSelfTypeUse);
        expectSourceDiagnostic("struct S { var n: i32; func read(&const self) -> i32 { return n; } }", SemaInstanceMemberRequiresSelf);
    }

    // basic-contextual-self: nested scopes get their own identity, while an unqualified instance name permits an outer match.
    TEST(MemberRegistrationTest, NestedScopesAndUnqualifiedMembers)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
const outer: i32 = 7;
struct Box {
    var outer: u32;
    var hidden: bool;
    struct Node { var next: *Self; }
    func read(&self) -> i32 { return outer; }
    func read(&self, x: i32) -> i32 { return x; }
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto Box = Harness.findDecl(*Mod, "Box");
        const auto Node = Harness.findDecl(*Mod, "Node");
        ASSERT_TRUE(Box && Node);
        const auto* Top = Session.findExpandedContainer(*Box, nullptr);
        const auto* Inner = Session.findExpandedContainer(*Node, nullptr);
        ASSERT_NE(Top, nullptr);
        ASSERT_NE(Inner, nullptr);
        ASSERT_EQ(Top->OrderedDecls.size(), 5U);
        ASSERT_EQ(Inner->OrderedDecls.size(), 1U);
        auto& Names = Session.nameResolver();
        const auto& Scope = Names.scope(Top->ContainerScope);
        EXPECT_EQ(Names.scope(Inner->ContainerScope).Parent, Scope.Id);
        EXPECT_EQ(Names.scope(Inner->ContainerScope).BoundSelfType, Session.typeTable().findNominal(*Node));
        EXPECT_NE(Scope.BoundSelfType, Names.scope(Inner->ContainerScope).BoundSelfType);
        const auto Methods = Scope.Symbols.find(core::NamePool::instance().intern("read"));
        ASSERT_NE(Methods, Scope.Symbols.end());
        ASSERT_EQ(Methods->second.size(), 2U);
        for (std::size_t Index = 0; Index < Top->OrderedDecls.size(); ++Index)
        {
            const auto* Decl = Session.findLoadedDeclHeader(Top->OrderedDecls[Index]);
            ASSERT_NE(Decl, nullptr);
            EXPECT_EQ(Decl->OwnerDef, *Box);
            EXPECT_EQ(Decl->ExpandedOrder, Index);
            EXPECT_EQ(Decl->LexicalScope, Scope.Id);
        }
        const auto Lookup = [&](std::string_view Name)
        {
            return Names.lookupUnqualified(Scope.Id, core::NamePool::instance().intern(Name), {}, Scope.CurrentOrder);
        };
        const auto Outer = Lookup("outer");
        ASSERT_TRUE(Outer && Outer->Decls.size() == 1U);
        EXPECT_EQ(Session.findLoadedDeclHeader(Outer->Decls.front())->Kind, SemDeclKind::GlobalVar);
        const auto Hidden = Lookup("hidden");
        ASSERT_TRUE(Hidden);
        EXPECT_EQ(Hidden->Kind, LookupOutcomeKind::HiddenInstanceMemberRequiresSelf);
        EXPECT_EQ(Hidden->BlockedOrHintDecl, Top->OrderedDecls[1]);
    }

    // attr-model: a single EnumCaseDecl produces independent mount targets, origin tokens and predecessor links.
    TEST(MemberRegistrationTest, EachEnumVariantOwnsItsAttributes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(public enum Shade { #[deprecated("old")] case A = 3, B; case C; })ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Shade = Harness.findDecl(*Mod, "Shade");
        ASSERT_TRUE(Shade);
        const auto* Record = Harness.Session->findExpandedContainer(*Shade, nullptr);
        ASSERT_NE(Record, nullptr);
        ASSERT_EQ(Record->OrderedDecls.size(), 3U);
        hir::DefId Previous;
        std::uint32_t PreviousToken = 0U;
        for (const auto Def : Record->OrderedDecls)
        {
            const auto* Header = Harness.Session->findLoadedDeclHeader(Def);
            const auto* Detail = Harness.Session->findEnumVariantDetail(Def);
            ASSERT_TRUE(Header && Detail);
            EXPECT_EQ(Header->Visibility, frontend::ast::VisibilityKind::Public);
            EXPECT_EQ(Header->Kind, SemDeclKind::EnumVariant);
            EXPECT_EQ(Header->OwnerDef, *Shade);
            EXPECT_GT(Header->Origin.KeywordTokenOrdinal, PreviousToken);
            PreviousToken = Header->Origin.KeywordTokenOrdinal;
            EXPECT_EQ(Detail->PreviousVariant, Previous);
            EXPECT_EQ(Detail->HasExplicitValue, !Previous.valid());
            Previous = Def;
            if (Def == Record->OrderedDecls.back())
            {
                EXPECT_TRUE(Header->AppliedAttrs.empty());
                continue;
            }
            ASSERT_EQ(Header->AppliedAttrs.size(), 1U);
            const auto* Target = std::get_if<InstantiatedDeclKey>(&Header->AppliedAttrs.front().Target);
            ASSERT_NE(Target, nullptr);
            EXPECT_EQ(Target->Def, Def);
            ASSERT_NE(Header->DecodedAttrs, nullptr);
            EXPECT_EQ(Header->DecodedAttrs->DeprecatedMessage, "old");
        }
    }

    // attr-model and ffi-link-symbol: forward constants feed typed arithmetic, casts and concatenation through ordinary queries.
    TEST(MemberRegistrationTest, AttributeConstantReadsAndInvalidation)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
#[abi(name = Calling), linkExport(symbol = Prefix + "run")]
func entry() -> i32 { return 2; }
#[init(priority = Order * 2 - 1)] func setup() -> void {}
#[align(alignment = Width * 2)] var slot: i32 = 1;
comptime const Calling: string = "C";
comptime const Prefix: string = "ink_";
comptime const Width: usize = cast[usize](4);
comptime const Order: i64 = -3;
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto Entry = Harness.findDecl(*Mod, "entry");
        const auto Setup = Harness.findDecl(*Mod, "setup");
        const auto Slot = Harness.findDecl(*Mod, "slot");
        const auto Width = Harness.findDecl(*Mod, "Width");
        ASSERT_TRUE(Entry && Setup && Slot && Width);
        const auto* Link = Session.findDecodedHeaderAttrs(*Entry);
        const auto* Init = Session.findDecodedHeaderAttrs(*Setup);
        const auto* Storage = Session.findDecodedHeaderAttrs(*Slot);
        ASSERT_TRUE(Link && Init && Storage);
        EXPECT_EQ(Link->ExplicitAbi, hir::AbiKind::C);
        EXPECT_EQ(Link->ExplicitLinkSymbol, "ink_run");
        EXPECT_EQ(Init->InitPriority, -7);
        EXPECT_EQ(Storage->ExplicitAlign, 8U);
        auto& Queries = Session.queryEngine();
        const auto Decode = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, *Slot);
        const auto Constant = QueryKey::makeDecl(QueryKind::ComptimeConstEval, *Width);
        EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(Decode), Constant, &QueryEdge::Callee));
        Queries.invalidateSubgraph(Constant);
        EXPECT_EQ(Queries.statusOf(Decode), QueryStatus::NotStarted);
        EXPECT_EQ(Session.findDecodedHeaderAttrs(*Slot), nullptr);
        EXPECT_EQ(Session.findDecodedHeaderAttrs(*Entry), Link);
        auto Services = Harness.Driver->passes();
        const auto& Header = *Session.findLoadedDeclHeader(*Slot);
        const auto* Rebuilt = Services.Types.readDeclarationAttributes(Header);
        ASSERT_NE(Rebuilt, nullptr);
        EXPECT_EQ(Rebuilt->ExplicitAlign, 8U);
        EXPECT_EQ(Services.Types.readDeclarationAttributes(Header), Rebuilt);
        EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(Decode), Constant, &QueryEdge::Callee));
    }

    // attr-model and layout-align: validate the selected target, packed host, field kind and linkage independently.
    TEST(MemberRegistrationTest, AlignmentAndMemberAttributeConstraints)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("#[align(0)] struct S {}", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("#[align(3)] struct S {}", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("#[align(16384)] struct S {}", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("#[packed, align(1)] struct S {}", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("#[packed] struct S { #[align(1)] var x: i32; }", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("#[linkImport, align(8)] var x: i32;", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("#[align(8)] comptime const x: i32 = 4;", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("struct S { #[mutable] const n: u8; }", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("struct S { #[mutable] static var n: u8 = 1; }", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("struct S { #[abi(\"C\")] func m(&self) -> void {} }", SemaBuiltinAttrInvalidArgOrConflict);
        expectSourceDiagnostic("struct S { #[packed] var n: u8; }", SemaAttributeTargetOrScopeMismatch);
        expectSourceDiagnostic("#[linkImport] struct S {}", SemaInvalidFfiLinkTarget);
        expectSourceDiagnostic("#[linkImport(\"other\")] struct S;", SemaInvalidFfiLinkTarget);
        expectSourceDiagnostic("struct S;", SemaInvalidFfiLinkTarget);
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86_64, target::TargetOS::Linux, "gnu"));
        bindTestBuiltins(*Harness.Session);
        const auto Module = Harness.addSourceModule("app", "#[align(16384)] struct S { #[mutable] var n: i32; }");
        ASSERT_TRUE(Module && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "S");
        ASSERT_TRUE(Def);
        const auto* Summary = Harness.Session->findDecodedHeaderAttrs(*Def);
        ASSERT_NE(Summary, nullptr);
        EXPECT_EQ(Summary->ExplicitAlign, 16384U);
    }
} // namespace ink::sema::test
