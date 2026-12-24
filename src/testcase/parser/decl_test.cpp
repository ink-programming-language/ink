#include "parser_test_support.h"

namespace ink::frontend::parser::test
{
    // Direct and relative from-imports parse dotted paths, aliases, wildcards, leading attributes, trailing commas, and multi-dot relative prefixes.
    TEST_F(ParserTest, ParsesDirectAndRelativeImports)
    {
        const std::string Dump = dumpSource("#[allow(unused_import)] import sys.win32 as w32, std.io,;\nfrom . import a,;\nfrom ..pkg.sub import *;\nfrom ....deep.mod import x as y, z,;\n");
        EXPECT_EQ(Dump, "(TranslationUnit (DirectImport (Attr (Item (MetaPath allow) (Args (Id unused_import)))) sys.win32 as w32 std.io) (FromImport rel=1 a) (FromImport rel=2 (Module pkg.sub) *) (FromImport rel=4 (Module deep.mod) x as y z))");
    }

    // A relative module segment must remain distinguishable from the first imported name in the AST and its dump.
    TEST_F(ParserTest, DistinguishesRelativeModulesFromImportedNames)
    {
        const auto Unit = parseSource("from . import a, b as c; from .a import b as c;");
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 2U);
        const auto* Local = ast::dynCast<ast::FromImportDecl>(Unit.Root->Items[0]);
        const auto* Nested = ast::dynCast<ast::FromImportDecl>(Unit.Root->Items[1]);
        ASSERT_NE(Local, nullptr);
        ASSERT_NE(Nested, nullptr);
        EXPECT_TRUE(Local->ModulePath.Segments.empty());
        ASSERT_EQ(Local->Items.size(), 2U);
        ASSERT_EQ(Nested->ModulePath.Segments.size(), 1U);
        ASSERT_EQ(Nested->Items.size(), 1U);
        EXPECT_EQ(Unit.Context.nameText(Local->Items[0].Name), "a");
        EXPECT_EQ(Nested->ModulePath.Segments.front(), Local->Items[0].Name);
        EXPECT_EQ(Nested->Items[0].Name, Local->Items[1].Name);
        EXPECT_EQ(Nested->Items[0].Alias, Local->Items[1].Alias);
        EXPECT_EQ(ast::dumpDecl(*Local), "(FromImport rel=1 a b as c)");
        EXPECT_EQ(ast::dumpDecl(*Nested), "(FromImport rel=1 (Module a) b as c)");
    }

    // Relative import prefixes reject separated dots when whitespace or comments break physical adjacency.
    TEST_F(ParserTest, RejectsNonAdjacentRelativeImportDots)
    {
        expectHasDiagnostic("from . . import a;", DiagnosticKind::ParserAdjacencyRequired);
        expectHasDiagnostic("from ../*gap*/. import a;", DiagnosticKind::ParserAdjacencyRequired);
    }

    // Incomplete imports recover as import nodes in a file and as errors in a declaration slot, preserving the next function in both modes.
    TEST_F(ParserTest, RecoversIncompleteImportsAtTheFollowingDeclaration)
    {
        struct InvalidImport
        {
                const char* Text;
                DiagnosticKind Kind;
                const char* Highlight;
        };
        constexpr InvalidImport Cases[] = {
            {"import;", DiagnosticKind::ParserInvalidSyntax, "import"},
            {"from m import;", DiagnosticKind::ParserInvalidSyntax, "from m import"},
            {"import m.;", DiagnosticKind::ParserExpectedToken, ";"},
            {"from import x;", DiagnosticKind::ParserExpectedToken, "import"},
            {"import m as ;", DiagnosticKind::ParserExpectedToken, ";"},
            {"from . import x as ;", DiagnosticKind::ParserExpectedToken, ";"},
            {"import , m;", DiagnosticKind::ParserExpectedToken, ","},
            {"from m import , x;", DiagnosticKind::ParserExpectedToken, ","},
            {"import m", DiagnosticKind::ParserExpectedToken, "func"},
            {"from m import x", DiagnosticKind::ParserExpectedToken, "func"},
        };
        for (const auto& [Text, Kind, Highlight] : Cases)
        {
            SCOPED_TRACE(Text);
            const std::string Source = std::string(Text) + " func ok() -> void {}";
            const auto Unit = parseSource(Source);
            ASSERT_FALSE(Unit.Succeeded);
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            const auto& Entry = Diagnostics.diagnostics().front();
            ::ink::test::expectDiagnostic(Entry, Kind);
            EXPECT_EQ(Entry.Source, Unit.Source);
            EXPECT_EQ(core::sourceTextInRange(Source, Entry.Span), Highlight);
            ASSERT_NE(Unit.Root, nullptr);
            ASSERT_EQ(Unit.Root->Items.size(), 2U);
            const bool Direct = Source.starts_with("import");
            ASSERT_NE(Unit.Root->Items.front(), nullptr);
            EXPECT_EQ(Unit.Root->Items.front()->getKind(), Direct ? ast::DeclKind::DirectImport : ast::DeclKind::FromImport);
            EXPECT_EQ(core::sourceTextInRange(Source, Unit.Root->Items.front()->getSourceRange()), Text);
            const auto* Func = ast::dynCast<ast::FuncDecl>(Unit.Root->Items.back());
            ASSERT_NE(Func, nullptr);
            EXPECT_EQ(Unit.Context.nameText(Func->Name.identifier()), "ok");

            // Imports are permitted only in a translation unit, so replay rejects the introducer itself.
            const auto [Quoted, Slot] = replayQuoteBody(ast::CodeSlotKind::Decl, Source);
            ASSERT_TRUE(Quoted.Succeeded);
            ASSERT_FALSE(Slot.Succeeded);
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            const auto& Rejected = Diagnostics.diagnostics().front();
            ::ink::test::expectDiagnostic(Rejected, DiagnosticKind::ParserUnexpectedToken);
            EXPECT_EQ(Rejected.Source, Quoted.Source);
            ASSERT_NE(Quoted.SourceBuffer, nullptr);
            EXPECT_EQ(core::sourceTextInRange(Quoted.SourceBuffer->text(), Rejected.Span), Direct ? "import" : "from");
            ASSERT_GE(Slot.Decls.size(), 2U);
            for (const auto* Failed : Slot.Decls.first(Slot.Decls.size() - 1))
            {
                EXPECT_TRUE(ast::isa<ast::ErrorDecl>(Failed));
            }
            const auto* Recovered = ast::dynCast<ast::FuncDecl>(Slot.Decls.back());
            ASSERT_NE(Recovered, nullptr);
            EXPECT_EQ(ast::dumpDecl(*Recovered), ast::dumpDecl(*Func));
        }
    }

    // Top-level functions, templates, strict prefix order (template -> @decorator -> #[attr] -> visibility), where pack expansion, dynamic names, parameter packs, and C variadics parse cleanly.
    TEST_F(ParserTest, ParsesTopLevelVariablesFunctionsAndTemplates)
    {
        const std::string Dump = dumpSource("template[T: type, N: usize = 4, Ts: type..., $(extraParams)...] where (T is Comparable, C[Ts]...) @trace(prefix = \"fn\") #[LinkExport(\"sym\"), inline,] public comptime func $#(\"make_\" + name)(a: &const T, b: &i32, args: Ts..., c: i32 = 1,) -> *T { return nullptr; }\n#[abi(\"C\")] func printf(fmt: *const i8, ...) -> i32;\npublic comptime const X: i32 = 42;\npublic const $#(fieldName): bool = true;\n");
        EXPECT_EQ(Dump, "(TranslationUnit (FuncDecl (Template (TParam T (NamedType type)) (TParam N (NamedType usize) = (Int 4)) (TParam Ts (NamedType type) ...) (TParamSplicePack (Splice (Id extraParams))) (Where (TypeTest is (Id T) (NamedType Comparable)) (Expand (Index (Id C) [(Id Ts)])))) (Deco (MetaPath trace) (Args (NamedArg prefix (Str \"fn\")))) (Attr (Item (MetaPath LinkExport) (Args (Str \"sym\"))) (Item (MetaPath inline))) public comptime (DynIdent (Bin + (Str \"make_\") (Id name))) (Params (Param a (Reference const (NamedType T))) (Param b (Reference (NamedType i32))) (Param args (NamedType Ts) ...) (Param c (NamedType i32) = (Int 1))) -> (Pointer (NamedType T)) (Block (Return nullptr))) (FuncDecl (Attr (Item (MetaPath abi) (Args (Str \"C\")))) printf (Params (Param fmt (Pointer const (NamedType i8))) ...) -> (NamedType i32) ;) (VarDecl public comptime const (Bind X : (NamedType i32) = (Int 42))) (VarDecl public const (Bind (DynIdent (Id fieldName)) : (NamedType bool) = true)))");
    }

    // Declaration prefixes enforce strict TemplateHeader? Decorator* Attribute* Visibility? order and reject swapped '@decorator' / '#[attr]' or misplaced 'template' headers.
    TEST_F(ParserTest, EnforcesStrictDeclarationPrefixOrdering)
    {
        const std::string Ordered = "template[T: type] where (T is Copy) @dec #[attr] public func f(x: T) -> T { return x; }";
        const std::string Swapped = "template[T: type] where (T is Copy) #[attr] @dec public func f(x: T) -> T { return x; }";
        ASSERT_TRUE(parseSource(Ordered).Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        expectHasDiagnostic(Swapped, DiagnosticKind::ParserInvalidModifier);
        EXPECT_TRUE(replayQuoteBody(ast::CodeSlotKind::Decl, Ordered).second.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        EXPECT_FALSE(replayQuoteBody(ast::CodeSlotKind::Decl, Swapped).second.Succeeded);
        expectContainsDiagnostic(DiagnosticKind::ParserInvalidModifier);

        expectHasDiagnostic("#[attr] @dec func swappedNoTemplate() -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("#[attr] template[T: type] func attrBeforeTemplate(x: T) -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("@dec template[T: type] func decoBeforeTemplate(x: T) -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("public #[attr] func visBeforeAttr() -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("public @dec func visBeforeDeco() -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("func outer() -> void { #[attr] @dec func swappedLocal() -> void {} }", DiagnosticKind::ParserInvalidModifier);
    }

    // Top-level and member variable declarations enforce single TypedVarBinding and reject omitted ': Type', multiple bindings, tuple destructuring, and '_' discard bindings.
    TEST_F(ParserTest, RejectsOmittedTypesMultiBindingsAndTupleOrDiscardInTopLevelAndMemberVarDecls)
    {
        expectHasDiagnostic("const A = B;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("var A = 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("comptime const A = 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const (a, b) = pair();", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const _: i32 = 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const A: i32 = 1, B: i32 = 2;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("struct S { static const A = B; }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { var x = 1; }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { var _: i32 = 1; }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { var a: i32 = 1, b: i32 = 2; }", DiagnosticKind::ParserInvalidSyntax);

        const std::string TypedExprDump = dumpSource("const A: (typeof(B)) = 1;\nconst B: (typeof(A)) = 2;\n");
        EXPECT_EQ(TypedExprDump, "(TranslationUnit (VarDecl const (Bind A : (ParenType (Call (Id typeof) (Id B))) = (Int 1))) (VarDecl const (Bind B : (ParenType (Call (Id typeof) (Id A))) = (Int 2))))");
    }

    // Union storage fields, '&self'/'&const self' receivers, forward parameters (including packs), and rejecting defaults on forward parameters work cleanly.
    TEST_F(ParserTest, ParsesUnionStorageAndForwardParameters)
    {
        const auto Unit = parseSource("template[T: type] union Storage { var empty: u8; var value: T; func set(&self, forward v: T) -> void { new[&self.value] T(forward(v)); } func get(&const self) -> &const T { return self.value; } }");
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 1U);
        const auto* Storage = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[0]);
        ASSERT_NE(Storage, nullptr);
        EXPECT_EQ(Storage->TypeKind, ast::CompositeTypeKind::Union);
        ASSERT_TRUE(Storage->Members.has_value());
        ASSERT_EQ(Storage->Members->size(), 4U);
        const auto* Setter = ast::dynCast<ast::FuncDecl>((*Storage->Members)[2]);
        const auto* Getter = ast::dynCast<ast::FuncDecl>((*Storage->Members)[3]);
        ASSERT_NE(Setter, nullptr);
        ASSERT_NE(Getter, nullptr);
        ASSERT_TRUE(Setter->Receiver.has_value());
        ASSERT_TRUE(Getter->Receiver.has_value());
        EXPECT_EQ(Setter->Receiver->Modifier, ast::RefModifierKind::Ref);
        EXPECT_EQ(Getter->Receiver->Modifier, ast::RefModifierKind::ConstRef);
        ASSERT_EQ(Setter->Params.Params.size(), 1U);
        ASSERT_NE(Setter->Params.Params[0].normal(), nullptr);
        EXPECT_TRUE(Setter->Params.Params[0].normal()->IsForward);
        EXPECT_EQ(dumpSource("func make(forward args: Ts...) -> void;"), "(TranslationUnit (FuncDecl make (Params (Param forward args (NamedType Ts) ...)) -> (NamedType void) ;))");
        expectHasDiagnostic("func make(forward v: T = 0) -> void;", DiagnosticKind::ParserInvalidSyntax);
    }

    // Composite types support top-level bodyless struct/union prototypes, ComptimeBaseIf with elif/else, trailing commas in BaseClause, enum variants without payloads, and reject bodyless class/enum/interface/member/local types.
    TEST_F(ParserTest, ParsesCompositeTypesBaseClausesAndEnforcesBracedTypeRules)
    {
        const std::string Source = "#[LinkImport] struct FILE;\n#[LinkImport] union RawBits;\ntemplate[Ts: type...] public struct Box : Base, comptime if (A) Mixins... elif (B) ${ I1, I2, } else Fallback, {\n    public static comptime const TAG: i32 = 1;\n    private var value: i32 = 0;\n    func __init__(&self, v: i32) -> void { self.value = v; }\n    static func create(v: i32) -> Self { return Self(v); }\n    func get(&const self,) -> i32 { return self.value; }\n    using Alias = slice[i32];\n}\nenum Command {\n    #[deprecated] case Red, Green = 1, $#(dynVariant) = 2,;\n}\nclass Node {}\nunion Bits { var raw: u64; }\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 6U);

        const auto* FileStruct = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[0]);
        ASSERT_NE(FileStruct, nullptr);
        EXPECT_EQ(FileStruct->TypeKind, ast::CompositeTypeKind::Struct);
        EXPECT_FALSE(FileStruct->Members.has_value());

        const auto* RawUnion = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[1]);
        ASSERT_NE(RawUnion, nullptr);
        EXPECT_EQ(RawUnion->TypeKind, ast::CompositeTypeKind::Union);
        EXPECT_FALSE(RawUnion->Members.has_value());

        const auto* BoxStruct = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[2]);
        ASSERT_NE(BoxStruct, nullptr);
        ASSERT_TRUE(BoxStruct->Members.has_value());
        ASSERT_EQ(BoxStruct->Bases.size(), 2U);
        EXPECT_NE(BoxStruct->Bases[0].base(), nullptr);
        const auto* BoxBaseIf = BoxStruct->Bases[1].comptimeIf();
        ASSERT_NE(BoxBaseIf, nullptr);
        ASSERT_NE(BoxBaseIf->ThenBranch.singleBase(), nullptr);
        EXPECT_TRUE(BoxBaseIf->ThenBranch.singleBase()->IsPackExpansion);
        EXPECT_NE(BoxBaseIf->ThenBranch.singleBase()->EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_EQ(BoxBaseIf->ElifBranches.size(), 1U);
        EXPECT_TRUE(BoxBaseIf->ElifBranches[0].Branch.isSpliceBlock());
        EXPECT_EQ(BoxBaseIf->ElifBranches[0].Branch.items().size(), 2U);
        EXPECT_TRUE(BoxBaseIf->ElseBranch.has_value());
        ASSERT_EQ(BoxStruct->Members->size(), 6U);

        const auto* EnumDecl = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[3]);
        ASSERT_NE(EnumDecl, nullptr);
        EXPECT_EQ(EnumDecl->TypeKind, ast::CompositeTypeKind::Enum);
        ASSERT_TRUE(EnumDecl->Members.has_value());
        ASSERT_EQ(EnumDecl->Members->size(), 1U);
        const auto* CaseDecl = ast::dynCast<ast::EnumCaseDecl>((*EnumDecl->Members)[0]);
        ASSERT_NE(CaseDecl, nullptr);
        ASSERT_EQ(CaseDecl->Variants.size(), 3U);
        EXPECT_EQ(CaseDecl->Variants[2].Name.kind(), ast::DeclNameKind::DynamicIdent);

        // Bodyless class/enum/interface and member/local struct/union are rejected, as is else comptime if in BaseClause.
        expectHasDiagnostic("class C;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("enum E;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("interface I;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct Outer { struct Inner; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("struct Outer { union Inner; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { struct Local; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("struct Bad : comptime if (A) B else comptime if (C) D {}", DiagnosticKind::ParserInvalidSyntax);
    }

    // InstanceMethodName separates explicit interface qualifiers (NamedType and ParenType) from method DeclName and rejects invalid splice/generic/paren forms cleanly.
    TEST_F(ParserTest, ParsesExplicitInterfaceInstanceMethodNamesAndRejectsInvalidForms)
    {
        const std::string Source = "struct Impl : M.I[i32], J {\n    func M.I[T].f(&self) -> void {}\n    func (I).g(&const self, x: i32) -> i32 { return x; }\n    func M.I[T].$#(name)(&self) -> void {}\n    func $(BaseT).h(&self) -> void {}\n    func plain(&self) -> void {}\n}\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* ImplStruct = ast::cast<ast::CompositeTypeDecl>(Unit.Root->Items[0]);
        ASSERT_TRUE(ImplStruct->Members.has_value());
        ASSERT_EQ(ImplStruct->Members->size(), 5U);

        const auto* Qualified = ast::cast<ast::FuncDecl>((*ImplStruct->Members)[0]);
        ASSERT_NE(Qualified->ExplicitInterfaceQualifier, nullptr);
        EXPECT_EQ(ast::dumpType(*Qualified->ExplicitInterfaceQualifier), "(NamedType M I[(Id T)])");
        EXPECT_EQ(Unit.Context.nameText(Qualified->Name.identifier()), "f");

        const auto* ParenQualified = ast::cast<ast::FuncDecl>((*ImplStruct->Members)[1]);
        ASSERT_NE(ParenQualified->ExplicitInterfaceQualifier, nullptr);
        EXPECT_EQ(ast::dumpType(*ParenQualified->ExplicitInterfaceQualifier), "(ParenType (Id I))");
        EXPECT_EQ(Unit.Context.nameText(ParenQualified->Name.identifier()), "g");

        const auto* DynQualified = ast::cast<ast::FuncDecl>((*ImplStruct->Members)[2]);
        ASSERT_NE(DynQualified->ExplicitInterfaceQualifier, nullptr);
        EXPECT_EQ(DynQualified->Name.kind(), ast::DeclNameKind::DynamicIdent);

        const auto* SpliceHeadQualified = ast::cast<ast::FuncDecl>((*ImplStruct->Members)[3]);
        ASSERT_NE(SpliceHeadQualified->ExplicitInterfaceQualifier, nullptr);
        EXPECT_EQ(ast::dumpType(*SpliceHeadQualified->ExplicitInterfaceQualifier), "(NamedType (Splice (Id BaseT)))");
        EXPECT_EQ(Unit.Context.nameText(SpliceHeadQualified->Name.identifier()), "h");

        const auto* Plain = ast::cast<ast::FuncDecl>((*ImplStruct->Members)[4]);
        EXPECT_EQ(Plain->ExplicitInterfaceQualifier, nullptr);
        EXPECT_EQ(Unit.Context.nameText(Plain->Name.identifier()), "plain");

        // Three canonical invalid InstanceMethodName headers plus non-instance slots rejecting explicit interface qualification.
        expectHasDiagnostic("struct S { func $(x)(&self) -> void {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { func f[T](&self) -> void {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { func (I)(&self) -> void {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func M.I.f() -> void {}", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { static func M.I.f() -> void {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("interface I { func M.J.f(&self) -> void; }", DiagnosticKind::ParserExpectedToken);
    }

    // Interfaces, extend blocks, attribute declarations, decorator declarations, and MetaPath enforce exact grammar and modifier restrictions.
    TEST_F(ParserTest, ParsesInterfacesExtendsAttributesDecoratorsAndMetaPaths)
    {
        const std::string Source = "public interface Iterator : Iterable {\n    func next(&self) -> i32;\n    func reset(&self,) -> void {}\n}\ntemplate[T: type] @tag #[allow(unused)] extend *T {\n    func unwrapOr(&const self, fallback: *T) -> *T { return self orelse fallback; }\n}\npublic attribute[target = MetaTarget.Field] jsonIgnore;\ntemplate[Codec: type] #[allow(unused)] public attribute[target = [MetaTarget.Field, MetaTarget.EnumVariant], repeatable = true,] customCodec(strict: bool = false);\npublic decorator[target = MetaTarget.FuncDecl, role = DecoratorRole.Wrap] trace(info: WrapFuncInfo, prefix: string = \"\") -> FuncWrap { return FuncWrap(); }\n@Dec.Wrap[i32](a = 1)\n#[M.Tag[T](1), Empty[]]\nfunc annotated() -> void {}\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_EQ(Unit.Root->Items.size(), 6U);

        const auto* AnnFn = ast::cast<ast::FuncDecl>(Unit.Root->Items[5]);
        ASSERT_EQ(AnnFn->modifiers().Attributes.size(), 1U);
        ASSERT_EQ(AnnFn->modifiers().Attributes[0].Items.size(), 2U);
        EXPECT_TRUE(AnnFn->modifiers().Attributes[0].Items[0].Path.GenericArgs.has_value());
        EXPECT_EQ(AnnFn->modifiers().Attributes[0].Items[0].Path.Segments.size(), 2U);
        ASSERT_TRUE(AnnFn->modifiers().Attributes[0].Items[1].Path.GenericArgs.has_value());
        EXPECT_TRUE(AnnFn->modifiers().Attributes[0].Items[1].Path.GenericArgs->empty());
        ASSERT_EQ(AnnFn->modifiers().Decorators.size(), 1U);
        EXPECT_NE(AnnFn->modifiers().Decorators[0].AtTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        // Restricted MetaPath rejects multi-segment suffix generics and expression splices.
        expectHasDiagnostic("#[A[T][U]] func bad() -> void {}", DiagnosticKind::ParserUnclosedDelimiter);
        expectHasDiagnostic("#[A[T].B] func bad() -> void {}", DiagnosticKind::ParserUnclosedDelimiter);
        expectHasDiagnostic("@A[T][U] func bad() -> void {}", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("#[$(x)] func bad() -> void {}", DiagnosticKind::ParserExpectedToken);

        // Slot-specific modifier and parameter validations across interface, extend, attribute, decorator, and local var declarations.
        expectHasDiagnostic("public extend i32 {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("extend i32 : Show {}", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("@dec attribute[target = MetaTarget.Field] badAttr;", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("#[allow(unused)] decorator[target = MetaTarget.FuncDecl] badDeco(info: FuncDeclInfo) -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("@dec decorator[target = MetaTarget.FuncDecl] badDeco(info: FuncDeclInfo) -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("decorator[target = MetaTarget.FuncDecl] emptyDeco() -> void {}", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("attribute[target = MetaTarget.Field] badVararg(a: i32, ...);", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("decorator[target = MetaTarget.FuncDecl] badVararg(a: i32, ...) -> void {}", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f(...) -> void;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { #[allow(unused)] var x = 1; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("func f() -> void { @dec var x = 1; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("func f() -> void { func local(a: i32, ...) -> void {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { func bodyless() -> void; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("struct S { func bodyless(&self) -> void; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("struct S { static func bodyless() -> void; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("struct S { comptime var x: i32 = 1; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("struct S { comptime const X: i32 = 1; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("interface I { template[T: type] func bad(&self) -> void; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("interface I { public func bad(&self) -> void; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("interface I { static func bad() -> void; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("interface I { comptime func bad(&self) -> void; }", DiagnosticKind::ParserInvalidModifier);
    }

    // Declaration-level comptime if (with elif/else), labeled comptime for (with leading attributes and DynamicIdent labels), comptime blocks, and splice/pack declarations work across all declaration slots.
    TEST_F(ParserTest, ParsesComptimeDeclsAndSplicesAcrossAllDeclSlots)
    {
        const std::string Source = "#[allow(unused)] $(genTopDecls());\n#[allow(unused)] $(genMany)...;\n#[allow(unused)] comptime { checkInvariant(); }\n#[allow(unused)] comptime if (A) ${ var a: i32 = 1; } elif (B) $(genB()); else ${ var c: i32 = 3; }\n#[allow(unused)] $#(loopLabel): comptime for (f in fields) ${ var $#(f.name): i32; comptime continue $#(loopLabel); }\nstruct S {\n    #[allow(unused)] $(genMembers())...;\n    #[allow(unused)] comptime if (FLAG) ${ var x: i32; } elif (OTHER) ${ var y: i32; }\n    #[allow(unused)] fields: comptime for (i in 0..3) ${ comptime break fields; }\n    #[allow(unused)] comptime { checkLayout(); }\n}\ninterface I {\n    $(genIfaceMembers())...;\n    comptime if (FLAG) ${ func a(&self) -> void; }\n    ifaceLoop: comptime for (m in methods) ${ func $#(m)(&self) -> void; comptime break ifaceLoop; }\n    comptime { checkIface(); }\n}\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_EQ(Unit.Root->Items.size(), 7U);

        const auto* SingleSplice = ast::cast<ast::SpliceDecl>(Unit.Root->Items[0]);
        EXPECT_FALSE(SingleSplice->IsPackExpansion);
        EXPECT_EQ(SingleSplice->Attributes.size(), 1U);

        const auto* PackSplice = ast::cast<ast::SpliceDecl>(Unit.Root->Items[1]);
        EXPECT_TRUE(PackSplice->IsPackExpansion);
        EXPECT_NE(PackSplice->EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_EQ(PackSplice->Attributes.size(), 1U);

        const auto* CtBlock = ast::cast<ast::ComptimeBlockDecl>(Unit.Root->Items[2]);
        EXPECT_EQ(CtBlock->Attributes.size(), 1U);

        const auto* CtIf = ast::cast<ast::ComptimeDeclIf>(Unit.Root->Items[3]);
        EXPECT_EQ(CtIf->Attributes.size(), 1U);
        ASSERT_EQ(CtIf->ElifBranches.size(), 1U);
        EXPECT_TRUE(CtIf->ElseBranch.has_value());

        const auto* CtFor = ast::cast<ast::ComptimeDeclFor>(Unit.Root->Items[4]);
        EXPECT_EQ(CtFor->Attributes.size(), 1U);
        EXPECT_EQ(CtFor->Label.kind(), ast::DeclNameKind::DynamicIdent);
        EXPECT_NE(CtFor->ForTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        // Reject deprecated else comptime if, modified comptime break/continue, and $(expr) as declaration label.
        expectHasDiagnostic("comptime if (A) ${} else comptime if (B) ${}", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("#[allow(unused)] comptime break;", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("public comptime continue;", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("$(badLabel): comptime for (i in 0..2) ${}", DiagnosticKind::ParserExpectedToken);
    }

    // Declaration introducer TokenOrigin and ellipsis/decorator/keyword ordinals are recorded accurately across declarations, multi-bindings, enum variants, and parameters.
    TEST_F(ParserTest, RecordsDeclIntroducerOriginsAndPrePruneOrdinals)
    {
        const std::string Source = "template[T: type, Ts: type...] where (C[Ts]...) @dec public func f(a: i32, args: Ts...) -> void {\n    var x = 1, (y, z...) = pair();\n}\nenum E { case A, B = 2; }\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_EQ(Unit.Root->Items.size(), 2U);

        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        EXPECT_EQ(Fn->Introducer.Source, Unit.Source);
        EXPECT_TRUE(Fn->Introducer.Span.isValid());
        EXPECT_NE(Fn->Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_NE(Fn->modifiers().Template, nullptr);
        ASSERT_EQ(Fn->modifiers().Template->Params.size(), 2U);
        EXPECT_EQ(Fn->modifiers().Template->Params[0].Introducer.Source, Unit.Source);
        EXPECT_NE(Fn->modifiers().Template->Params[0].Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_NE(Fn->modifiers().Template->Params[0].normal(), nullptr);
        EXPECT_EQ(Fn->modifiers().Template->Params[0].normal()->EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_NE(Fn->modifiers().Template->Params[1].Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_NE(Fn->modifiers().Template->Params[1].normal(), nullptr);
        EXPECT_NE(Fn->modifiers().Template->Params[1].normal()->EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_LT(Fn->modifiers().Template->Params[1].Introducer.PrePruneOrdinal, Fn->modifiers().Template->Params[1].normal()->EllipsisTokenOrdinal);
        ASSERT_NE(Fn->modifiers().Template->Where, nullptr);
        ASSERT_EQ(Fn->modifiers().Template->Where->Items.size(), 1U);
        ASSERT_TRUE(Fn->modifiers().Template->Where->Items[0].PackExpansion.has_value());
        EXPECT_EQ(Fn->modifiers().Template->Where->Items[0].PackExpansion->Source, Unit.Source);
        EXPECT_NE(Fn->modifiers().Template->Where->Items[0].PackExpansion->PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_EQ(Fn->modifiers().Decorators.size(), 1U);
        EXPECT_NE(Fn->modifiers().Decorators[0].AtTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        ASSERT_EQ(Fn->Params.Params.size(), 2U);
        EXPECT_NE(Fn->Params.Params[0].Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_NE(Fn->Params.Params[1].Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_NE(Fn->Params.Params[1].normal(), nullptr);
        EXPECT_NE(Fn->Params.Params[1].normal()->EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_LT(Fn->Params.Params[1].Introducer.PrePruneOrdinal, Fn->Params.Params[1].normal()->EllipsisTokenOrdinal);

        const auto* LocalVarStmt = ast::cast<ast::DeclStmt>(Fn->Body->Statements[0]);
        const auto* LocalVar = ast::cast<ast::VarDecl>(LocalVarStmt->Declaration);
        EXPECT_EQ(LocalVar->ModifiersPtr, nullptr);
        EXPECT_EQ(LocalVar->Introducer.Source, Unit.Source);
        EXPECT_NE(LocalVar->Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_EQ(LocalVar->Bindings.size(), 2U);
        EXPECT_NE(LocalVar->Bindings[0].introducer().PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_LT(LocalVar->Introducer.PrePruneOrdinal, LocalVar->Bindings[0].introducer().PrePruneOrdinal);
        ASSERT_TRUE(LocalVar->Bindings[1].Target->isTuple());
        const auto TupleElems = LocalVar->Bindings[1].Target->elements();
        ASSERT_EQ(TupleElems.size(), 2U);
        EXPECT_LT(LocalVar->Bindings[0].introducer().PrePruneOrdinal, TupleElems[0].introducer().PrePruneOrdinal);
        EXPECT_LT(TupleElems[0].introducer().PrePruneOrdinal, TupleElems[1].introducer().PrePruneOrdinal);

        const auto* EnumDecl = ast::cast<ast::CompositeTypeDecl>(Unit.Root->Items[1]);
        EXPECT_NE(EnumDecl->Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_TRUE(EnumDecl->Members.has_value());
        const auto* CaseDecl = ast::cast<ast::EnumCaseDecl>((*EnumDecl->Members)[0]);
        EXPECT_NE(CaseDecl->Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_EQ(CaseDecl->Variants.size(), 2U);
        EXPECT_LT(CaseDecl->Introducer.PrePruneOrdinal, CaseDecl->Variants[0].Introducer.PrePruneOrdinal);
        EXPECT_LT(CaseDecl->Variants[0].Introducer.PrePruneOrdinal, CaseDecl->Variants[1].Introducer.PrePruneOrdinal);
    }
} // namespace ink::frontend::parser::test
