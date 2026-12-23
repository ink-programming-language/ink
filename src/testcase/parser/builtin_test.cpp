#include "parser_test_support.h"

#include <fstream>
#include <iterator>
#include <unordered_map>

namespace ink::frontend::parser::test
{
    namespace
    {
        std::string readInkSource(const char* Path)
        {
            std::ifstream Input(Path, std::ios::binary);
            EXPECT_TRUE(Input.is_open()) << Path;
            return std::string(std::istreambuf_iterator<char>(Input), std::istreambuf_iterator<char>());
        }

        std::size_t countEnumVariants(const ast::CompositeTypeDecl& EnumDecl)
        {
            std::size_t Total = 0;
            for (const ast::Decl* Member : EnumDecl.Members)
            {
                if (const auto* CaseDecl = ast::dynCast<ast::EnumCaseDecl>(Member))
                {
                    Total += CaseDecl->Variants.size();
                }
            }
            return Total;
        }
    } // namespace

    // Parse the full shipped std.builtin bootstrap source including slice, mut_slice, string, optional, compile-time enums, reflection/decorator structs, and runtime reflection handles.
    TEST_F(ParserTest, ParsesCompleteBuiltinBootstrapModule)
    {
        const auto Unit = parseSource(readInkSource(INK_BUILTIN_PATH));
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);

        std::unordered_map<std::string_view, const ast::CompositeTypeDecl*> DeclsByName;
        for (const ast::Decl* Item : Unit.Root->Items)
        {
            const auto* TypeDecl = ast::dynCast<ast::CompositeTypeDecl>(Item);
            ASSERT_NE(TypeDecl, nullptr);
            ASSERT_EQ(TypeDecl->Name.Kind, ast::DeclNameKind::Identifier);
            DeclsByName.emplace(Unit.Context.nameText(TypeDecl->Name.Identifier), TypeDecl);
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
            EXPECT_TRUE(DeclsByName.contains(ExpectedName)) << "Missing std.builtin declaration: " << ExpectedName;
        }

        EXPECT_EQ(countEnumVariants(*DeclsByName.at("CodeKind")), 9U);
        EXPECT_EQ(countEnumVariants(*DeclsByName.at("AttrRetention")), 2U);
        EXPECT_EQ(countEnumVariants(*DeclsByName.at("MetaTarget")), 29U);
        EXPECT_EQ(countEnumVariants(*DeclsByName.at("DecoratorRole")), 4U);
        EXPECT_EQ(countEnumVariants(*DeclsByName.at("DeclScope")), 3U);
        EXPECT_EQ(countEnumVariants(*DeclsByName.at("TypeKind")), 25U);

        // Verify optional[T] updated layout/methods and placeholder empty bodies on reflection intrinsic methods.
        const std::string Dump = ast::dumpAst(*Unit.Root);
        EXPECT_NE(Dump.find("public optional "), std::string::npos);
        EXPECT_NE(Dump.find("(Bind engaged : (NamedType bool))"), std::string::npos);
        EXPECT_NE(Dump.find("__move_assign__"), std::string::npos);
        EXPECT_NE(Dump.find("(Expand (Forward (Id args)))"), std::string::npos);
        EXPECT_NE(Dump.find("(FuncDecl public size (Self const ref) (Params) -> (NamedType usize) (Block))"), std::string::npos);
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
        const auto Unit = parseSource(readInkSource(INK_OPTIONAL_TEST_PATH));
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_FALSE(Unit.Root->Items.empty());
        EXPECT_TRUE(ast::isa<ast::ComptimeBlockDecl>(Unit.Root->Items.back()));
    }
} // namespace ink::frontend::parser::test
