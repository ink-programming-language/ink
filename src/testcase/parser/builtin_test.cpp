#include "parser_test_support.h"

#include "ink/core/support/macro_utils.h"

#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::frontend::parser::test
{
    namespace
    {
        std::optional<std::string> readInkSource(const char* Path)
        {
            std::ifstream Input(Path, std::ios::binary);
            INK_RETURN_IF(!Input.is_open(), std::nullopt);
            return std::string(std::istreambuf_iterator<char>(Input), std::istreambuf_iterator<char>());
        }

        void expectEnumVariants(const ast::ASTContext& Context, const ast::CompositeTypeDecl& EnumDecl, std::initializer_list<std::string_view> Expected)
        {
            SCOPED_TRACE(Context.nameText(EnumDecl.Name.identifier()));
            ASSERT_EQ(EnumDecl.TypeKind, ast::CompositeTypeKind::Enum);
            ASSERT_TRUE(EnumDecl.Members.has_value());
            std::vector<std::string_view> Names;
            for (const ast::Decl* Member : *EnumDecl.Members)
            {
                const auto* CaseDecl = ast::dynCast<ast::EnumCaseDecl>(Member);
                ASSERT_NE(CaseDecl, nullptr);
                for (const ast::EnumVariant& Variant : CaseDecl->Variants)
                {
                    ASSERT_EQ(Variant.Name.kind(), ast::DeclNameKind::Identifier);
                    EXPECT_EQ(Variant.Discriminant, nullptr);
                    Names.push_back(Context.nameText(Variant.Name.identifier()));
                }
            }
            EXPECT_EQ(Names, std::vector<std::string_view>(Expected));
        }
    } // namespace

    // Parse the full shipped std.builtin bootstrap source including slice, mut_slice, string, optional, compile-time enums, reflection/decorator structs, and runtime reflection handles.
    TEST_F(ParserTest, ParsesCompleteBuiltinBootstrapModule)
    {
        const auto Source = readInkSource(INK_BUILTIN_PATH);
        ASSERT_TRUE(Source.has_value()) << INK_BUILTIN_PATH;
        const auto Unit = parseSource(*Source);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);

        std::unordered_map<std::string_view, const ast::CompositeTypeDecl*> DeclsByName;
        for (const ast::Decl* Item : Unit.Root->Items)
        {
            const auto* TypeDecl = ast::dynCast<ast::CompositeTypeDecl>(Item);
            ASSERT_NE(TypeDecl, nullptr);
            ASSERT_EQ(TypeDecl->Name.kind(), ast::DeclNameKind::Identifier);
            const auto Name = Unit.Context.nameText(TypeDecl->Name.identifier());
            ASSERT_TRUE(DeclsByName.emplace(Name, TypeDecl).second) << Name;
        }

        for (const char* ExpectedName : {
                 "slice",
                 "mut_slice",
                 "string",
                 "OptionalStorage",
                 "optional",
                 "CodeKind",
                 "AttrRetention",
                 "MetaTarget",
                 "DecoratorRole",
                 "DeclScope",
                 "TypeKind",
                 "DiscriminantValue",
                 "AttrInfo",
                 "TemplateParamInfo",
                 "ParamInfo",
                 "FieldInfo",
                 "MethodInfo",
                 "VariantInfo",
                 "TypeInfo",
                 "FuncInfo",
                 "ParamDeclInfo",
                 "FieldDeclInfo",
                 "VariantDeclInfo",
                 "FuncDeclInfo",
                 "VarDeclInfo",
                 "TypeDeclInfo",
                 "WrapFuncInfo",
                 "DeclInfo",
                 "TypeAugment",
                 "InterfaceAugment",
                 "FuncWrap",
                 "RuntimeTypeInfo",
                 "RuntimeFieldInfo",
                 "RuntimeMethodInfo",
                 "RuntimeVariantInfo",
                 "RuntimeTagInfo",
             })
        {
            ASSERT_TRUE(DeclsByName.contains(ExpectedName)) << "Missing std.builtin declaration: " << ExpectedName;
        }

        expectEnumVariants(Unit.Context, *DeclsByName.find("CodeKind")->second, {"Expr", "Stmt", "Decl", "TypeMember", "InterfaceMember", "Param", "TemplateParam", "Type", "Base"});
        expectEnumVariants(Unit.Context, *DeclsByName.find("AttrRetention")->second, {"Comptime", "Runtime"});
        expectEnumVariants(Unit.Context, *DeclsByName.find("MetaTarget")->second, {"Struct", "Class", "Union", "Enum", "Interface", "TypeAlias", "Extend", "Attribute", "Decorator", "TopLevelVar", "TopLevelFunc", "Field", "MemberFunc", "InterfaceFunc", "LocalFunc", "EnumCase", "MemberType", "MemberTypeAlias", "LocalType", "LocalTypeAlias", "Import", "FuncType", "Lambda", "FuncBody", "TopLevelDecl", "TypeMember", "InterfaceMember", "AnyFunc", "LocalDecl"});
        expectEnumVariants(Unit.Context, *DeclsByName.find("DecoratorRole")->second, {"Member", "Augment", "TopLevel", "Wrap"});
        expectEnumVariants(Unit.Context, *DeclsByName.find("DeclScope")->second, {"TopLevel", "Member", "Local"});
        expectEnumVariants(Unit.Context, *DeclsByName.find("TypeKind")->second, {"Int", "UInt", "Float", "Bool", "Char", "String", "Struct", "Class", "Union", "Enum", "Interface", "Array", "Slice", "MutSlice", "Tuple", "Ptr", "ConstPtr", "Ref", "ConstRef", "Func", "Closure", "Opaque", "Void", "MetaType", "Code"});
        const std::string Dump = ast::dumpDecl(*DeclsByName.find("optional")->second);
        EXPECT_NE(Dump.find("public optional "), std::string::npos);
        EXPECT_NE(Dump.find("(Bind engaged : (NamedType bool))"), std::string::npos);
        EXPECT_NE(Dump.find("__move_assign__"), std::string::npos);
        EXPECT_NE(Dump.find("(Expand (Forward (Id args)))"), std::string::npos);

        auto ExpectAccessor = [&](std::string_view Owner, std::string_view Name, ast::RefModifierKind Receiver, std::string_view ReturnType)
        {
            SCOPED_TRACE(Owner);
            SCOPED_TRACE(Name);
            const auto* Type = DeclsByName.find(Owner)->second;
            ASSERT_TRUE(Type->Members.has_value());
            std::size_t Matches = 0;
            for (const ast::Decl* Member : *Type->Members)
            {
                const auto* Method = ast::dynCast<ast::FuncDecl>(Member);
                if (!Method || Method->Name.kind() != ast::DeclNameKind::Identifier || Unit.Context.nameText(Method->Name.identifier()) != Name)
                {
                    continue;
                }
                ++Matches;
                EXPECT_EQ(Method->modifiers().Visibility, ast::VisibilityKind::Public);
                ASSERT_TRUE(Method->Receiver.has_value());
                EXPECT_EQ(Method->Receiver->Modifier, Receiver);
                EXPECT_TRUE(Method->Params.Params.empty());
                EXPECT_FALSE(Method->Params.HasCVariadic);
                ASSERT_NE(Method->ReturnType, nullptr);
                EXPECT_EQ(ast::dumpType(*Method->ReturnType), ReturnType);
            }
            EXPECT_EQ(Matches, 1U);
        };
        for (const char* Owner : {"slice", "mut_slice", "string"})
        {
            ExpectAccessor(Owner, "len", ast::RefModifierKind::ConstRef, "(NamedType usize)");
        }
        ExpectAccessor("slice", "asPtr", ast::RefModifierKind::None, "(Pointer const (NamedType T))");
        ExpectAccessor("mut_slice", "asPtr", ast::RefModifierKind::None, "(Pointer const (NamedType T))");
        ExpectAccessor("mut_slice", "asMutPtr", ast::RefModifierKind::None, "(Pointer (NamedType T))");
        ExpectAccessor("string", "bytes", ast::RefModifierKind::ConstRef, "(NamedType slice[(Id u8)])");

        for (std::string_view Owner : {"RuntimeTypeInfo", "RuntimeFieldInfo", "RuntimeMethodInfo", "RuntimeVariantInfo", "RuntimeTagInfo"})
        {
            SCOPED_TRACE(Owner);
            const auto* Handle = DeclsByName.find(Owner)->second;
            ASSERT_TRUE(Handle->Members.has_value());
            ExpectAccessor(Owner, "name", ast::RefModifierKind::ConstRef, "(NamedType string)");
            if (Owner == "RuntimeTypeInfo" || Owner == "RuntimeFieldInfo")
            {
                ExpectAccessor(Owner, "size", ast::RefModifierKind::ConstRef, "(NamedType usize)");
            }
            for (const ast::Decl* Member : *Handle->Members)
            {
                const auto* Method = ast::dynCast<ast::FuncDecl>(Member);
                ASSERT_NE(Method, nullptr);
                ASSERT_TRUE(Method->Receiver.has_value());
                EXPECT_EQ(Method->Receiver->Modifier, ast::RefModifierKind::ConstRef);
                ASSERT_NE(Method->Body, nullptr);
                EXPECT_TRUE(Method->Body->Statements.empty());
            }
        }
    }

    // Builtin reflection handle methods use empty block placeholder bodies in std.builtin source while semicolon prototypes in struct bodies are rejected at parse stage.
    TEST_F(ParserTest, AcceptsEmptyBlockPlaceholderBodyAndRejectsSemicolonMethodInStruct)
    {
        EXPECT_EQ(dumpSource("public struct RuntimeTypeInfo { public func size(&const self) -> usize {} }"), "(TranslationUnit (struct public RuntimeTypeInfo (Members (FuncDecl public size (Self const ref) (Params) -> (NamedType usize) (Block)))))");
        expectHasDiagnostic("public struct RuntimeTypeInfo { public func size(&const self) -> usize; }", DiagnosticKind::ParserInvalidSyntax);
    }

    // Check syntax only on the shipped optional comptime test file. Evaluating the assertions requires the Ink semantic and compile-time execution stages.
    TEST_F(ParserTest, ParsesOptionalComptimeChecks)
    {
        const auto Source = readInkSource(INK_OPTIONAL_TEST_PATH);
        ASSERT_TRUE(Source.has_value()) << INK_OPTIONAL_TEST_PATH;
        const auto Unit = parseSource(*Source);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_FALSE(Unit.Root->Items.empty());
        EXPECT_TRUE(ast::isa<ast::ComptimeBlockDecl>(Unit.Root->Items.back()));
    }
} // namespace ink::frontend::parser::test
