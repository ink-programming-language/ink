#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include <array>
#include <type_traits>

#include <gtest/gtest.h>

namespace ink::toolchain::inspect::test
{
    // Verify an independent client linking only ink::inspect (with zero codegen closure) can print frozen HIR modules and individual function bodies identically and deterministically.
    TEST(InspectClientTest, PrintModuleMatchesPrintFunctionBodyWithoutCodeGen)
    {
        std::string FirstDump;
        for (unsigned Pass = 0; Pass < 2U; ++Pass)
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            Diagnostics.addConsumer(Collector);
            frontend::FrontendContext Frontend(Sources, Diagnostics);

            const std::string SourceText = R"ink(func diff(a: i32, b: i32) -> i32
{
    return a - b;
}
public func runSub(a: i32, b: i32) -> i32
{
    return diff(a, b);
}
public func reversed(a: i32, b: i32) -> i32
{
    return diff(b = a, a = b);
}
public func firstValue() -> f64
{
    return 1.0000001;
}
public func secondValue() -> f64
{
    return 1.0000002;
}
)ink";
            const auto SrcId = Sources.tryAddSource("inspect_sample.ink", SourceText);
            ASSERT_TRUE(SrcId.has_value());

            const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, *SrcId);
            ASSERT_TRUE(Tokens.succeeded());
            const target::TargetContext Target = target::TargetContext::native();
            frontend::preprocessor::PreprocessorStandardOptions PreprocessorOptions;
            PreprocessorOptions.Target = Target;
            const auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PreprocessorOptions);
            ASSERT_TRUE(Env.has_value());
            const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, *Env);
            ASSERT_TRUE(Preproc.succeeded());
            const auto Parsed = frontend::parser::parse(Frontend, Preproc);
            ASSERT_TRUE(Parsed.Succeeded);

            sema::SemaContext SemaCtx(Frontend, core::SemaConfigLimits{});
            sema::SemaSessionOptions Opts;
            Opts.CurrentPackageName = "inspect_sample";
            static_assert(std::is_constructible_v<sema::SemaSession, sema::SemaContext&, const target::TargetContext&, sema::SemaSessionOptions>);
            static_assert(!std::is_constructible_v<sema::SemaSession, sema::SemaContext&, target::TargetContext&&, sema::SemaSessionOptions>);
            sema::SemaSession Session(SemaCtx, Target, std::move(Opts));
            sema::SemaDriver Driver(Session);

            const auto ModId = Session.registerSourceModule("inspect_sample", "inspect_sample", "inspect_sample.ink", false, *SrcId, Parsed.Root);
            ASSERT_TRUE(ModId.has_value());
            const std::array<sema::ModuleId, 1> Mods = {*ModId};
            const sema::SemaCompileOutput Out = Driver.compilePackage(Mods);
            Diagnostics.removeConsumer(Collector);
            ASSERT_TRUE(Out.Succeeded);
            ASSERT_EQ(Out.HirModules.size(), 1U);

            const hir::HirModule& HirMod = *Out.HirModules.front();
            ASSERT_EQ(HirMod.functions().size(), 5U);

            const std::string FullModuleDump = HirTextPrinter::printModule(Session, HirMod);
            const std::string FullModuleDumpRepeat = HirTextPrinter::printModule(Session, HirMod);
            EXPECT_EQ(FullModuleDump, FullModuleDumpRepeat);
            if (Pass == 0U)
            {
                FirstDump = FullModuleDump;
            }
            else
            {
                EXPECT_EQ(FullModuleDump, FirstDump);
            }

            auto CheckOrigin = [&](hir::HirOriginId Origin, core::SourceId Source, core::SourceRange Span)
            {
                const auto* Record = Session.findHirOrigin(Origin);
                ASSERT_NE(Record, nullptr);
                EXPECT_EQ(Record->Source, Source);
                EXPECT_EQ(Record->Span, Span);
            };

            for (const hir::HirFuncBody* Body : HirMod.functions())
            {
                ASSERT_NE(Body, nullptr);
                CheckOrigin(Body->Origin, Body->Source, Body->Span);
                for (const auto& Slot : Body->LocalSlots)
                {
                    CheckOrigin(Slot.Origin, Slot.Source, Slot.Span);
                }
                ASSERT_NE(Body->RootBlock, nullptr);
                CheckOrigin(Body->RootBlock->origin(), Body->RootBlock->source(), Body->RootBlock->span());
                ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
                const auto* Return = Body->RootBlock->Statements.front();
                ASSERT_EQ(Return->kind(), hir::HirStmtKind::Return);
                CheckOrigin(Return->origin(), Return->source(), Return->span());
                const auto* Value = static_cast<const hir::HirReturnStmt*>(Return)->Value;
                ASSERT_NE(Value, nullptr);
                CheckOrigin(Value->origin(), Value->source(), Value->span());
                if (Value->kind() == hir::HirExprKind::BinaryArith)
                {
                    const auto* Sub = static_cast<const hir::HirBinaryArithExpr*>(Value);
                    CheckOrigin(Sub->Lhs->origin(), Sub->Lhs->source(), Sub->Lhs->span());
                    CheckOrigin(Sub->Rhs->origin(), Sub->Rhs->source(), Sub->Rhs->span());
                    EXPECT_NE(Sub->Lhs->origin(), Sub->Rhs->origin());
                }
                const std::string FuncDump = HirTextPrinter::printFunctionBody(Session, *Body);
                EXPECT_NE(FullModuleDump.find(FuncDump), std::string::npos);
            }
            EXPECT_NE(FullModuleDump.find("func diff(i32, i32) -> i32"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("func runSub(i32, i32) -> i32"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("return call diff(%1, %2) : i32 target=inspect_sample.diff@0.0"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("return call diff(%1, %2) map=[1,0] : i32 target=inspect_sample.diff@0.0"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("return const(1.0000001 : f64)"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("return const(1.0000002 : f64)"), std::string::npos);
        }
    }
} // namespace ink::toolchain::inspect::test
