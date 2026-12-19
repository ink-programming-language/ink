#include "parser_test_support.h"

namespace ink::frontend::parser::test
{
    // Direct and relative from-imports parse dotted paths, aliases, wildcards, leading attributes, and multi-dot relative prefixes.
    TEST_F(ParserTest, ParsesDirectAndRelativeImports)
    {
        const std::string Dump = dumpSource("#[allow(unused_import)] import sys.win32 as w32, std.io;\nfrom . import a;\nfrom ..pkg.sub import *;\nfrom ....deep.mod import x as y, z;\n");
        EXPECT_EQ(Dump, "(TranslationUnit (DirectImport (Attr (Item (NamedType allow) (Args (Id unused_import)))) sys.win32 as w32 std.io) (FromImport rel=1 a) (FromImport rel=2 pkg.sub *) (FromImport rel=4 deep.mod x as y z))");
    }

    // Relative import prefixes reject separated dots when whitespace or comments break physical adjacency.
    TEST_F(ParserTest, RejectsNonAdjacentRelativeImportDots)
    {
        expectHasDiagnostic("from . . import a;", DiagnosticKind::ParserAdjacencyRequired);
        expectHasDiagnostic("from ../*gap*/. import a;", DiagnosticKind::ParserAdjacencyRequired);
    }

    // Top-level variables, templates, functions, parameter packs, C variadics, and spliced names parse with all modifiers preserved.
    TEST_F(ParserTest, ParsesTopLevelVariablesFunctionsAndTemplates)
    {
        const std::string Dump = dumpSource("#[LinkExport(\"sym\"), inline,] @trace(prefix = \"fn\") template[T: type, N: usize = 4, Ts: type...] where (T is Comparable, N > 0) public comptime func $(\"make_\" + name)(const ref a: T, ref b: i32, args: Ts..., c: i32 = 1,) -> *T { return nullptr; }\n#[abi(\"C\")] func printf(fmt: i8, ...) -> i32;\npublic comptime const X: i32 = 42, $(fieldName): bool;\n");
        EXPECT_EQ(Dump, "(TranslationUnit (FuncDecl (Attr (Item (NamedType LinkExport) (Args (Str \"sym\"))) (Item (NamedType inline))) (Deco (NamedType trace) (Args (NamedArg prefix (Str \"fn\")))) (Template (TParam T (NamedType type)) (TParam N (NamedType usize) = (Int 4)) (TParam Ts (NamedType type) ...) (Where (TypeTest is (Id T) (NamedType Comparable)) (Bin > (Id N) (Int 0)))) public comptime (Splice (Bin + (Str \"make_\") (Id name))) (Params (Param const ref a (NamedType T)) (Param ref b (NamedType i32)) (Param args (NamedType Ts) ...) (Param c (NamedType i32) = (Int 1))) -> (Pointer (NamedType T)) (Block (Return nullptr))) (FuncDecl (Attr (Item (NamedType abi) (Args (Str \"C\")))) printf (Params (Param fmt (NamedType i8)) ...) -> (NamedType i32) ;) (VarDecl public comptime const (Bind X : (NamedType i32) = (Int 42)) (Bind (Splice (Id fieldName)) : (NamedType bool))))");
    }

    // Top-level and member variable declarations enforce TypedVarBinding by rejecting omitted ': Type' annotations, tuple destructuring, and '_' discard bindings while accepting parenthesized compile-time type expressions such as (typeof(...)).
    TEST_F(ParserTest, RejectsOmittedTypesAndTupleOrDiscardInTopLevelAndMemberVarDecls)
    {
        expectHasDiagnostic("const A = B;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("var A = 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("comptime const A = 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const (a, b) = pair();", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const _: i32 = 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { static const A = B; }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { var x = 1; }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { var _: i32 = 1; }", DiagnosticKind::ParserExpectedToken);

        const std::string TypedExprDump = dumpSource("const A: (typeof(B)) = 1;\nconst B: (typeof(A)) = 2;\n");
        EXPECT_EQ(TypedExprDump, "(TranslationUnit (VarDecl const (Bind A : (ParenType (Call (Id typeof) (Id B))) = (Int 1))) (VarDecl const (Bind B : (ParenType (Call (Id typeof) (Id A))) = (Int 2))))");
    }

    // A union storage field can be named directly as a placement target. Forward parameters support packs and reject defaults.
    TEST_F(ParserTest, ParsesUnionStorageAndForwardParameters)
    {
        const auto Unit = parseSource("template[T: type] union Storage { var empty: u8; var value: T; func set(&self, forward v: T) -> void { new[&self.value] T(forward(v)); } func get(&const self) -> &const T { return self.value; } }");
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 1U);
        const auto* Storage = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[0]);
        ASSERT_NE(Storage, nullptr);
        EXPECT_EQ(Storage->TypeKind, ast::CompositeTypeKind::Union);
        ASSERT_EQ(Storage->Members.size(), 4U);
        const auto* Setter = ast::dynCast<ast::FuncDecl>(Storage->Members[2]);
        const auto* Getter = ast::dynCast<ast::FuncDecl>(Storage->Members[3]);
        ASSERT_NE(Setter, nullptr);
        ASSERT_NE(Getter, nullptr);
        EXPECT_EQ(Setter->Receiver.Modifier, ast::ParamModifierKind::Ref);
        EXPECT_EQ(Getter->Receiver.Modifier, ast::ParamModifierKind::ConstRef);
        ASSERT_EQ(Setter->Params.Params.size(), 1U);
        EXPECT_EQ(Setter->Params.Params[0].Modifier, ast::ParamModifierKind::Forward);
        EXPECT_EQ(dumpSource("func make(forward args: Ts...) -> void;"), "(TranslationUnit (FuncDecl make (Params (Param forward args (NamedType Ts) ...)) -> (NamedType void) ;))");
        expectHasDiagnostic("func make(forward v: T = 0) -> void;", DiagnosticKind::ParserInvalidSyntax);
    }

    // Composite types support struct, class, union, enum, FFI bodyless prototypes, base pack expansion, enum payloads, methods, and __init__.
    TEST_F(ParserTest, ParsesCompositeTypesEnumsAndMethods)
    {
        const std::string Source = "#[LinkImport] struct FILE;\ntemplate[Ts: type...] public struct Box : Base, Mixins... {\n    public static comptime const TAG: i32 = 1;\n    private var value: i32 = 0;\n    func __init__(ref self, v: i32) -> void { self.value = v; }\n    static func create(v: i32) -> Self { return Self(v); }\n    func get(const ref self,) -> i32 { return self.value; }\n    assoc Item = i32;\n    using Alias = slice[i32];\n}\nenum Command {\n    #[deprecated] case Red, Green = 1, Invoke(Args...), Point(x: i32, $(yName): i32),\n    ;\n}\nclass Node {}\nunion Bits { var raw: u64; }\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 5U);

        const auto* FileStruct = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[0]);
        ASSERT_NE(FileStruct, nullptr);
        EXPECT_EQ(FileStruct->TypeKind, ast::CompositeTypeKind::Struct);
        EXPECT_FALSE(FileStruct->HasBody);

        const auto* BoxStruct = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[1]);
        ASSERT_NE(BoxStruct, nullptr);
        EXPECT_TRUE(BoxStruct->HasBody);
        ASSERT_EQ(BoxStruct->Bases.size(), 2U);
        EXPECT_FALSE(BoxStruct->Bases[0].IsPackExpansion);
        EXPECT_TRUE(BoxStruct->Bases[1].IsPackExpansion);
        ASSERT_EQ(BoxStruct->Members.size(), 7U);

        const auto* InitMethod = ast::dynCast<ast::FuncDecl>(BoxStruct->Members[2]);
        ASSERT_NE(InitMethod, nullptr);
        EXPECT_TRUE(InitMethod->HasSelfParam);
        EXPECT_EQ(InitMethod->Receiver.Modifier, ast::ParamModifierKind::Ref);
        EXPECT_FALSE(InitMethod->Modifiers.IsStatic);

        const auto* StaticMethod = ast::dynCast<ast::FuncDecl>(BoxStruct->Members[3]);
        ASSERT_NE(StaticMethod, nullptr);
        EXPECT_FALSE(StaticMethod->HasSelfParam);
        EXPECT_TRUE(StaticMethod->Modifiers.IsStatic);

        const auto* EnumDecl = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[2]);
        ASSERT_NE(EnumDecl, nullptr);
        EXPECT_EQ(EnumDecl->TypeKind, ast::CompositeTypeKind::Enum);
        ASSERT_EQ(EnumDecl->Members.size(), 1U);
        const auto* CaseDecl = ast::dynCast<ast::EnumCaseDecl>(EnumDecl->Members[0]);
        ASSERT_NE(CaseDecl, nullptr);
        ASSERT_EQ(CaseDecl->Variants.size(), 4U);
        EXPECT_EQ(CaseDecl->Variants[2].Payload.size(), 1U);
        EXPECT_TRUE(CaseDecl->Variants[2].Payload[0].IsPackExpansion);
        EXPECT_EQ(CaseDecl->Variants[3].Payload.size(), 2U);
        EXPECT_TRUE(CaseDecl->Variants[3].Payload[0].HasName);
        EXPECT_TRUE(CaseDecl->Variants[3].Payload[1].HasName);
        EXPECT_EQ(CaseDecl->Variants[3].Payload[1].Name.Kind, ast::DeclNameKind::Splice);
    }

    // Interfaces, associated types with bounds/where/defaults, and extend blocks parse with their exact allowed member forms.
    TEST_F(ParserTest, ParsesInterfacesAssociatedTypesAndExtends)
    {
        const std::string Source = "public interface Iterator : Iterable {\n    assoc Item : Comparable where (Self.Item is Copy) = i32;\n    template[T: type] assoc Rebind;\n    func next(&self) -> *Self.Item;\n    static func empty() -> Self;\n}\ntemplate[T: type] extend *T : Equatable {\n    assoc Item = T;\n    func unwrapOr(&const self, fallback: *T) -> *T { return self orelse fallback; }\n}\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_EQ(Unit.Root->Items.size(), 2U);

        const auto* InterfaceNode = ast::dynCast<ast::InterfaceDecl>(Unit.Root->Items[0]);
        ASSERT_NE(InterfaceNode, nullptr);
        ASSERT_EQ(InterfaceNode->Members.size(), 4U);
        const auto* AssocItem = ast::dynCast<ast::InterfaceAssocTypeDecl>(InterfaceNode->Members[0]);
        ASSERT_NE(AssocItem, nullptr);
        EXPECT_EQ(AssocItem->Bases.size(), 1U);
        EXPECT_NE(AssocItem->TrailingWhere, nullptr);
        EXPECT_NE(AssocItem->DefaultExpr, nullptr);

        const auto* ExtendNode = ast::dynCast<ast::ExtendDecl>(Unit.Root->Items[1]);
        ASSERT_NE(ExtendNode, nullptr);
        EXPECT_TRUE(ast::isa<ast::PointerType>(ExtendNode->TargetType));
        ASSERT_EQ(ExtendNode->Members.size(), 2U);
        EXPECT_TRUE(ast::isa<ast::AssocTypeBindingDecl>(ExtendNode->Members[0]));
    }

    // Custom attribute and decorator declarations parse metadata option lists with MetaTarget, DecoratorMode, and std.builtin-qualified enum paths, parameter lists, and decorator bodies.
    TEST_F(ParserTest, ParsesAttributeAndDecoratorDeclarations)
    {
        const std::string Dump = dumpSource("public attribute[target = MetaTarget.Field] jsonIgnore;\ntemplate[Codec: type] public attribute[target = [MetaTarget.Field, MetaTarget.EnumCase], repeatable = true,] customCodec(strict: bool = false);\npublic decorator[target = MetaTarget.FuncBody, mode = DecoratorMode.Replace] trace(prefix: string = \"\") -> Code[CodeKind.Stmt] { return quote { return; }; }\npublic decorator[target = std.builtin.MetaTarget.TopLevelFunc, mode = std.builtin.DecoratorMode.Append] gmCmd() -> Code[CodeKind.Decl] { return quote {}; }\n");
        EXPECT_EQ(Dump, "(TranslationUnit (AttributeDecl public (Options (target (Member (Id MetaTarget) Field))) jsonIgnore) (AttributeDecl (Template (TParam Codec (NamedType type))) public (Options (target (Array (Member (Id MetaTarget) Field) (Member (Id MetaTarget) EnumCase))) (repeatable true)) customCodec (Params (Param strict (NamedType bool) = false))) (DecoratorDecl public (Options (target (Member (Id MetaTarget) FuncBody)) (mode (Member (Id DecoratorMode) Replace))) trace (Params (Param prefix (NamedType string) = (Str \"\"))) -> (NamedType Code[(Member (Id CodeKind) Stmt)]) (Block (Return (Quote (QRaw KW_RETURN) (QRaw SEMICOLON))))) (DecoratorDecl public (Options (target (Member (Member (Member (Id std) builtin) MetaTarget) TopLevelFunc)) (mode (Member (Member (Member (Id std) builtin) DecoratorMode) Append))) gmCmd (Params) -> (NamedType Code[(Member (Id CodeKind) Decl)]) (Block (Return (Quote)))))");
    }

    // Attribute retention options accept AttrRetention.Comptime and AttrRetention.Runtime enum member expressions while rejecting the reserved comptime keyword.
    TEST_F(ParserTest, ParsesAttributeRetentionEnumOptionsAndRejectsComptimeKeyword)
    {
        const std::string Dump = dumpSource("attribute[target = MetaTarget.Field] TagDefault;\nattribute[target = MetaTarget.Field, retention = AttrRetention.Comptime] TagComptime;\nattribute[target = MetaTarget.Field, retention = AttrRetention.Runtime] TagRuntime;\n");
        EXPECT_EQ(Dump, "(TranslationUnit (AttributeDecl (Options (target (Member (Id MetaTarget) Field))) TagDefault) (AttributeDecl (Options (target (Member (Id MetaTarget) Field)) (retention (Member (Id AttrRetention) Comptime))) TagComptime) (AttributeDecl (Options (target (Member (Id MetaTarget) Field)) (retention (Member (Id AttrRetention) Runtime))) TagRuntime))");
        expectHasDiagnostic("attribute[target = MetaTarget.Field, retention = comptime] TagBad;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("attribute[target = MetaTarget.Field, retention = AttrRetention.comptime] TagBadMember;", DiagnosticKind::ParserExpectedToken);
    }

    // Template bodies parse syntactically valid comptime if branches while still rejecting syntax errors inside false branches at parse time.
    TEST_F(ParserTest, ParsesTemplateComptimeIfAndRejectsSyntaxErrorInFalseBranch)
    {
        const auto Unit = parseSource("template[T: type] func f() -> void { comptime if (false) { missing(); } }\n");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        expectHasDiagnostic("template[T: type] func h() -> void { comptime if (false) { 1 + ; } }", DiagnosticKind::ParserExpectedToken);
    }

    // Declaration-level comptime if/match/for, comptime blocks, and splice declarations work across top-level, type-member, and interface-member slots.
    TEST_F(ParserTest, ParsesComptimeDeclsAndSplicesAcrossAllDeclSlots)
    {
        const std::string Source = "$(genTopDecls());\ncomptime { checkInvariant(); }\ncomptime if (A) ${ var a: i32 = 1; } else comptime if (B) $(genB()); else ${ var c: i32 = 3; }\ncomptime match (T) { $(armName) => ${ var d: i32 = 4; } $(extraArms); _ => $(fallback()); }\ncomptime for (f in fields) ${ var $(f.name): i32; }\nstruct S {\n    $(genMembers());\n    comptime if (FLAG) ${ var x: i32; }\n    comptime match (K) { 1 => ${ func m(self) -> void {} } $(memberArms); }\n    comptime for (i in 0..3) $(genField(i));\n    comptime { checkLayout(); }\n}\ninterface I {\n    $(genIfaceMembers());\n    comptime if (FLAG) ${ func a(self) -> void; }\n    comptime match (K) { _ => $(genArm()); $(ifaceArms); }\n    comptime for (m in methods) ${ func $(m)(self) -> void; }\n    comptime { checkIface(); }\n}\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_EQ(Unit.Root->Items.size(), 7U);
        EXPECT_TRUE(ast::isa<ast::SpliceDecl>(Unit.Root->Items[0]));
        EXPECT_TRUE(ast::isa<ast::ComptimeBlockDecl>(Unit.Root->Items[1]));
        EXPECT_TRUE(ast::isa<ast::ComptimeDeclIf>(Unit.Root->Items[2]));
        const auto* MatchTop = ast::dynCast<ast::ComptimeDeclMatch>(Unit.Root->Items[3]);
        ASSERT_NE(MatchTop, nullptr);
        ASSERT_EQ(MatchTop->Arms.size(), 3U);
        EXPECT_FALSE(MatchTop->Arms[0].IsSplice);
        EXPECT_TRUE(MatchTop->Arms[1].IsSplice);
        EXPECT_FALSE(MatchTop->Arms[2].IsSplice);
        EXPECT_TRUE(ast::isa<ast::ComptimeDeclFor>(Unit.Root->Items[4]));
    }

    // Zero-arity positional enum payload variants 'case Invoke();' parse distinctly from payloadless unit variants 'case Cancel;' while supporting explicit discriminants.
    TEST_F(ParserTest, ParsesZeroArityEnumPayloadVariantsDistinctFromUnitVariants)
    {
        const std::string Source = "enum Command {\n    case Cancel, Invoke(), Tagged() = 6, Variadic(Args...);\n}\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_EQ(Unit.Root->Items.size(), 1U);
        const auto* EnumDecl = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[0]);
        ASSERT_NE(EnumDecl, nullptr);
        ASSERT_EQ(EnumDecl->Members.size(), 1U);
        const auto* CaseDecl = ast::dynCast<ast::EnumCaseDecl>(EnumDecl->Members[0]);
        ASSERT_NE(CaseDecl, nullptr);
        ASSERT_EQ(CaseDecl->Variants.size(), 4U);

        EXPECT_FALSE(CaseDecl->Variants[0].HasPayload);
        EXPECT_TRUE(CaseDecl->Variants[0].Payload.empty());

        EXPECT_TRUE(CaseDecl->Variants[1].HasPayload);
        EXPECT_TRUE(CaseDecl->Variants[1].Payload.empty());
        EXPECT_EQ(CaseDecl->Variants[1].Discriminant, nullptr);

        EXPECT_TRUE(CaseDecl->Variants[2].HasPayload);
        EXPECT_TRUE(CaseDecl->Variants[2].Payload.empty());
        EXPECT_NE(CaseDecl->Variants[2].Discriminant, nullptr);

        EXPECT_TRUE(CaseDecl->Variants[3].HasPayload);
        ASSERT_EQ(CaseDecl->Variants[3].Payload.size(), 1U);
        EXPECT_TRUE(CaseDecl->Variants[3].Payload[0].IsPackExpansion);

        EXPECT_EQ(ast::dumpDecl(*CaseDecl), "(EnumCase (Variant Cancel) (Variant Invoke (Payload)) (Variant Tagged (Payload) = (Int 6)) (Variant Variadic (Payload (Expand (NamedType Args)))))");
    }

    // Declaration-level comptime for supports optional labels and explicit comptime break/continue across top-level, type-member, extend, and interface slots.
    TEST_F(ParserTest, ParsesLabeledComptimeDeclForAndControlFlowAcrossAllDeclSlots)
    {
        const std::string Source = "outer: comptime for (var i = 0; i < 4; i += 1) ${\n    comptime if (i == 1) ${ comptime continue outer; }\n    comptime if (i == 3) ${ comptime break; }\n    const $(\"TOP_\" + i): i32 = i;\n}\nstruct S {\n    fields: comptime for (f in list) ${\n        comptime match (f) {\n            0 => ${ comptime continue; }\n            _ => ${ comptime break fields; }\n        }\n    }\n}\nextend S {\n    ext: comptime for (m in methods) ${\n        comptime if (m == 0) ${ comptime continue ext; }\n        comptime break ext;\n    }\n}\ninterface I {\n    ifaceLoop: comptime for (k in 0..3) ${\n        comptime if (k == 1) ${ comptime continue ifaceLoop; }\n        comptime if (k == 2) ${ comptime break ifaceLoop; }\n        func $(\"m_\" + k)(self) -> void;\n    }\n}\n";
        const auto Unit = parseSource(Source);
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_EQ(Unit.Root->Items.size(), 4U);

        const auto* TopFor = ast::dynCast<ast::ComptimeDeclFor>(Unit.Root->Items[0]);
        ASSERT_NE(TopFor, nullptr);
        EXPECT_EQ(TopFor->Slot, ast::DeclSlotKind::TopLevel);
        ASSERT_TRUE(TopFor->Label.valid());
        EXPECT_EQ(Unit.Context.nameText(TopFor->Label), "outer");
        ASSERT_EQ(TopFor->Body.Decls.size(), 3U);

        const auto* ContinueIf = ast::dynCast<ast::ComptimeDeclIf>(TopFor->Body.Decls[0]);
        ASSERT_NE(ContinueIf, nullptr);
        ASSERT_EQ(ContinueIf->ThenBranch.Decls.size(), 1U);
        const auto* ContinueDecl = ast::dynCast<ast::ComptimeContinueDecl>(ContinueIf->ThenBranch.Decls[0]);
        ASSERT_NE(ContinueDecl, nullptr);
        EXPECT_EQ(ContinueDecl->Slot, ast::DeclSlotKind::TopLevel);
        ASSERT_TRUE(ContinueDecl->Label.valid());
        EXPECT_EQ(Unit.Context.nameText(ContinueDecl->Label), "outer");
        EXPECT_EQ(ast::dumpDecl(*ContinueDecl), "(ComptimeContinueDecl top-level outer)");

        const auto* BreakIf = ast::dynCast<ast::ComptimeDeclIf>(TopFor->Body.Decls[1]);
        ASSERT_NE(BreakIf, nullptr);
        ASSERT_EQ(BreakIf->ThenBranch.Decls.size(), 1U);
        const auto* BreakDecl = ast::dynCast<ast::ComptimeBreakDecl>(BreakIf->ThenBranch.Decls[0]);
        ASSERT_NE(BreakDecl, nullptr);
        EXPECT_EQ(BreakDecl->Slot, ast::DeclSlotKind::TopLevel);
        EXPECT_FALSE(BreakDecl->Label.valid());
        EXPECT_EQ(ast::dumpDecl(*BreakDecl), "(ComptimeBreakDecl top-level)");

        const auto* StructNode = ast::dynCast<ast::CompositeTypeDecl>(Unit.Root->Items[1]);
        ASSERT_NE(StructNode, nullptr);
        ASSERT_EQ(StructNode->Members.size(), 1U);
        const auto* StructFor = ast::dynCast<ast::ComptimeDeclFor>(StructNode->Members[0]);
        ASSERT_NE(StructFor, nullptr);
        EXPECT_EQ(StructFor->Slot, ast::DeclSlotKind::TypeMember);
        EXPECT_EQ(Unit.Context.nameText(StructFor->Label), "fields");
        EXPECT_EQ(ast::dumpDecl(*StructFor), "(ComptimeDeclFor type-member label fields (ForIn f in (Id list)) (SpliceDecls (ComptimeDeclMatch type-member (Id f) (Arm (LitPat 0) => (SpliceDecls (ComptimeContinueDecl type-member))) (Arm (Wildcard) => (SpliceDecls (ComptimeBreakDecl type-member fields))))))");

        const auto* ExtendNode = ast::dynCast<ast::ExtendDecl>(Unit.Root->Items[2]);
        ASSERT_NE(ExtendNode, nullptr);
        ASSERT_EQ(ExtendNode->Members.size(), 1U);
        const auto* ExtendFor = ast::dynCast<ast::ComptimeDeclFor>(ExtendNode->Members[0]);
        ASSERT_NE(ExtendFor, nullptr);
        EXPECT_EQ(ExtendFor->Slot, ast::DeclSlotKind::TypeMember);
        EXPECT_EQ(Unit.Context.nameText(ExtendFor->Label), "ext");

        const auto* InterfaceNode = ast::dynCast<ast::InterfaceDecl>(Unit.Root->Items[3]);
        ASSERT_NE(InterfaceNode, nullptr);
        ASSERT_EQ(InterfaceNode->Members.size(), 1U);
        const auto* InterfaceFor = ast::dynCast<ast::ComptimeDeclFor>(InterfaceNode->Members[0]);
        ASSERT_NE(InterfaceFor, nullptr);
        EXPECT_EQ(InterfaceFor->Slot, ast::DeclSlotKind::InterfaceMember);
        EXPECT_EQ(Unit.Context.nameText(InterfaceFor->Label), "ifaceLoop");
        ASSERT_EQ(InterfaceFor->Body.Decls.size(), 3U);
        EXPECT_EQ(ast::dumpDecl(*InterfaceFor->Body.Decls[1]), "(ComptimeDeclIf interface-member (Bin == (Id k) (Int 2)) (SpliceDecls (ComptimeBreakDecl interface-member ifaceLoop)))");
    }

    // Quote declaration code slots parse declaration-level comptime break, comptime continue, and labeled comptime for fragments cleanly.
    TEST_F(ParserTest, ParsesDeclLevelBreakContinueAndLabeledForInCodeSlots)
    {
        auto ParseDeclSlot = [&](std::string QuoteSource, ast::CodeSlotKind Slot) -> std::pair<ParsedUnit, ParsedCodeSlot>
        {
            auto Unit = parseSource("const Q: i32 = " + std::move(QuoteSource) + ";");
            EXPECT_TRUE(Unit.Succeeded);
            EXPECT_TRUE(Diagnostics.diagnostics().empty());
            const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
            const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
            ParsedCodeSlot Result = parseCodeSlot(Context, Unit.Context, Slot, Quote->Tokens, Unit.Source, Quote->getSourceRange());
            return {std::move(Unit), Result};
        };

        {
            auto [Unit, Slot] = ParseDeclSlot("quote[CodeKind.Decl] { comptime continue outer; comptime break; }", ast::CodeSlotKind::Decl);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 2U);
            EXPECT_EQ(ast::dumpDecl(*Slot.Decls[0]), "(ComptimeContinueDecl top-level outer)");
            EXPECT_EQ(ast::dumpDecl(*Slot.Decls[1]), "(ComptimeBreakDecl top-level)");
        }
        {
            auto [Unit, Slot] = ParseDeclSlot("quote[CodeKind.TypeMember] { loop: comptime for (i in 0..2) ${ comptime break loop; } }", ast::CodeSlotKind::TypeMember);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 1U);
            EXPECT_EQ(ast::dumpDecl(*Slot.Decls[0]), "(ComptimeDeclFor type-member label loop (ForIn i in (Range .. (Int 0) (Int 2))) (SpliceDecls (ComptimeBreakDecl type-member loop)))");
        }
        {
            auto [Unit, Slot] = ParseDeclSlot("quote[CodeKind.InterfaceMember] { comptime break ifaceLoop; }", ast::CodeSlotKind::InterfaceMember);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 1U);
            EXPECT_EQ(ast::dumpDecl(*Slot.Decls[0]), "(ComptimeBreakDecl interface-member ifaceLoop)");
        }
    }

    // Invalid declaration labels, bare break/continue in declaration slots, missing semicolons, and modifiers on declaration-level comptime break/continue report parser diagnostics and recover subsequent declarations.
    TEST_F(ParserTest, RejectsInvalidDeclLabelsAndModifiedDeclControlStatements)
    {
        expectHasDiagnostic("bad: var x: i32 = 1; const OK: i32 = 2;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("bad: comptime if (true) ${ const X: i32 = 1; }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { bad: func f(self) -> void {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("comptime for (i in 0..2) ${ break; }", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("struct S { comptime for (i in 0..2) ${ continue; } }", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("interface I { comptime for (i in 0..2) ${ break; } }", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("public comptime break;", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("#[inline] comptime continue;", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("comptime for (i in 0..2) ${ comptime break outer const X: i32 = 1; }", DiagnosticKind::ParserExpectedToken);

        const auto Recovered = parseSource("bad: var x: i32 = 1;\nfunc kept() -> void {}\n");
        EXPECT_FALSE(Recovered.Succeeded);
        ASSERT_NE(Recovered.Root, nullptr);
        bool FoundKeptFunc = false;
        for (const ast::Decl* Item : Recovered.Root->Items)
        {
            if (const auto* Fn = ast::dynCast<ast::FuncDecl>(Item))
            {
                if (Fn->Name.Kind == ast::DeclNameKind::Identifier && Recovered.Context.nameText(Fn->Name.Identifier) == "kept")
                {
                    FoundKeptFunc = true;
                }
            }
        }
        EXPECT_TRUE(FoundKeptFunc);
    }

    // Unsafe modifier is accepted on top-level, member, interface, and local functions, while being rejected on non-function declarations and when combined with comptime.
    TEST_F(ParserTest, ParsesUnsafeFunctionsAndRejectsInvalidUnsafeModifiers)
    {
        const std::string Dump = dumpSource("public unsafe func rawRead(p: const_ptr[u8]) -> u8 { return unsafe(*p); }\nstruct Buf {\n    public static unsafe func alloc(n: usize) -> ptr[u8] { return rawAlloc(n); }\n    public unsafe func getUnchecked(const ref self, i: usize) -> u8 { return unsafe(*self.data); }\n}\ninterface RawAccess {\n    unsafe func rawPtr(const ref self) -> const_ptr[u8];\n}\n");
        EXPECT_EQ(Dump, "(TranslationUnit (FuncDecl public unsafe rawRead (Params (Param p (NamedType const_ptr[(Id u8)]))) -> (NamedType u8) (Block (Return (Unsafe (Unary * (Id p)))))) (struct Buf (Members (FuncDecl public static unsafe alloc (Params (Param n (NamedType usize))) -> (NamedType ptr[(Id u8)]) (Block (Return (Call (Id rawAlloc) (Id n))))) (FuncDecl public unsafe getUnchecked (Self const ref) (Params (Param i (NamedType usize))) -> (NamedType u8) (Block (Return (Unsafe (Unary * (Member (Self) data)))))))) (Interface RawAccess (Members (FuncDecl unsafe rawPtr (Self const ref) (Params) -> (NamedType const_ptr[(Id u8)]) ;))))");

        expectHasDiagnostic("unsafe var x: i32 = 1;", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("unsafe struct S {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("comptime unsafe func f() -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("unsafe comptime func f() -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("struct S { static comptime unsafe func f() -> void {} }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("func outer() -> void { comptime unsafe func inner() -> void {} }", DiagnosticKind::ParserInvalidModifier);
    }
} // namespace ink::frontend::parser::test
