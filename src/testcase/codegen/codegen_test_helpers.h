#ifndef INK_TESTCASE_CODEGEN_CODEGEN_TEST_HELPERS_H
#define INK_TESTCASE_CODEGEN_CODEGEN_TEST_HELPERS_H

#include "../diagnostic_coverage.h"
#include "../process.h"
#include "../sema/builtin_fixture.h"
#include "ink/codegen/abi_lowering.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/function_emitter.h"
#include "ink/codegen/global_data_emitter.h"
#include "ink/codegen/package_emitter.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/toolchain/driver/driver_options.h"

#include <llvm/IR/InstIterator.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace ink::codegen::test
{
    using ink::test::pathString;
    using ink::test::ProcessResult;
    using ink::test::runProcess;

    enum class DiffOperation
    {
        Missing,
        Sub,
        Add,
    };

    inline DiffOperation inspectDiff(const llvm::Module& Module, const std::string& DiffSymbol)
    {
        const bool Underscore = Module.getDataLayout().getGlobalPrefix() == '_';
        const auto* Entry = Module.getFunction(Underscore ? "\x01_ink_sub" : "\x01ink_sub");
        const auto* Diff = Module.getFunction(DiffSymbol);
        if (!Entry || !Diff || Entry->size() != 1 || Diff->size() != 1 || Entry == Diff)
        {
            return DiffOperation::Missing;
        }
        const llvm::CallBase* Direct = nullptr;
        for (const auto& Instr : llvm::instructions(Entry))
        {
            if (const auto* Call = llvm::dyn_cast<llvm::CallBase>(&Instr))
            {
                if (Direct || Call->getCalledFunction() != Diff)
                {
                    return DiffOperation::Missing;
                }
                Direct = Call;
            }
        }
        const auto* Ret = llvm::dyn_cast<llvm::ReturnInst>(Entry->front().getTerminator());
        const auto* Computed = llvm::dyn_cast<llvm::ReturnInst>(Diff->front().getTerminator());
        if (!Direct || !Ret || Ret->getReturnValue() != Direct || !Computed)
        {
            return DiffOperation::Missing;
        }
        const auto* Binary = llvm::dyn_cast_or_null<llvm::BinaryOperator>(Computed->getReturnValue());
        if (!Binary || !Binary->getType()->isIntegerTy(32))
        {
            return DiffOperation::Missing;
        }
        return Binary->getOpcode() == llvm::Instruction::Sub ? DiffOperation::Sub : (Binary->getOpcode() == llvm::Instruction::Add ? DiffOperation::Add : DiffOperation::Missing);
    }

#if INK_TEST_CAN_RUN_HOST
    inline ::testing::AssertionResult linkHostExecutable(const std::filesystem::path& InkObj, const std::filesystem::path& DriverObj, const std::filesystem::path& OutExe)
    {
        const std::filesystem::path StubObj(INK_TEST_RUNTIME_STUB_OBJ);
#if defined(_MSC_VER)
        const std::filesystem::path Linker(INK_TEST_HOST_LINKER);
        std::vector<std::string> Args = {
            "/NOLOGO",
            "/SUBSYSTEM:CONSOLE",
            "/OUT:" + pathString(OutExe),
            "/LIBPATH:" + std::string(INK_TEST_MSVC_LIB_DIR),
            "/LIBPATH:" + std::string(INK_TEST_UCRT_LIB_DIR),
            "/LIBPATH:" + std::string(INK_TEST_UM_LIB_DIR),
            pathString(InkObj),
            pathString(DriverObj),
            pathString(StubObj),
            "msvcrt.lib",
            "vcruntime.lib",
            "ucrt.lib",
            "kernel32.lib",
        };
        const ProcessResult Res = runProcess(Linker, Args);
#else
        const std::filesystem::path Compiler(INK_TEST_HOST_C_COMPILER);
        std::vector<std::string> Args = {pathString(InkObj), pathString(DriverObj), pathString(StubObj), "-o", pathString(OutExe)};
        const ProcessResult Res = runProcess(Compiler, Args);
#endif
        if (!Res.Exited || Res.ExitCode != 0)
        {
            return ::testing::AssertionFailure() << "linker exit " << Res.ExitCode << "\nstdout\n"
                                                 << Res.Stdout << "\nstderr\n"
                                                 << Res.Stderr;
        }
        return ::testing::AssertionSuccess();
    }
#endif

    struct SourceCodegenFixture
    {
            DiffOperation Operation = DiffOperation::Missing;
            std::optional<core::Diagnostic> EmitError;
            std::vector<sema::CompactSymbol> ExtraSymbols;
            std::vector<inkmeta::CompilerSupportRef> Support;
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics;
            core::ScopedDiagnosticConsumer Subscription;
            frontend::FrontendContext Frontend;
            toolchain::driver::ResolvedTargetSpec HostSpec;
            sema::SemaContext Context;
            // Units owns AST nodes referenced by Session and Driver, so declare it before them.
            std::vector<frontend::parser::ParsedUnit> Units;
            std::vector<sema::ModuleId> Modules;
            std::unique_ptr<sema::SemaSession> Session;
            std::unique_ptr<sema::SemaDriver> Driver;

            static toolchain::driver::ResolvedTargetSpec resolveTarget(const toolchain::driver::TargetSpecInput& TargetIn = {})
            {
                const auto Resolved = toolchain::driver::TargetSpecResolver::resolve(TargetIn);
                EXPECT_TRUE(Resolved.has_value());
                return *Resolved;
            }

            explicit SourceCodegenFixture(toolchain::driver::TargetSpecInput TargetIn = {})
                : Diagnostics(Sources),
                  Subscription(Diagnostics, Collector),
                  Frontend(Sources, Diagnostics),
                  HostSpec(resolveTarget(TargetIn)),
                  Context(Frontend, core::SemaConfigLimits{})
            {
                sema::SemaSessionOptions Opts;
                Opts.CurrentPackageName = "app";
                Session = std::make_unique<sema::SemaSession>(Context, HostSpec.Target, std::move(Opts));
                sema::bindTestBuiltins(*Session);
                Driver = std::make_unique<sema::SemaDriver>(*Session);
            }

            std::expected<BackendEmitResult, core::Diagnostic> compileSourceAndEmitPackage(std::string SourceText, CodeGenOptLevel OptLevel, const BackendOutputPaths& OutPaths, std::optional<std::string> CompilerVersion = std::nullopt)
            {
                const auto SrcId = Sources.tryAddSource("app.ink", std::move(SourceText));
                if (!SrcId.has_value())
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(core::SourceRange{}, "fixture", "failed to register fixture source").build());
                }
                const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, *SrcId);
                frontend::preprocessor::PreprocessorStandardOptions PPOpts;
                PPOpts.Target = HostSpec.Target;
                const auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PPOpts);
                if (!Env.has_value())
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(core::SourceRange{}, "fixture", "failed to initialize preprocessor environment").build());
                }
                const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, *Env);
                frontend::parser::ParsedUnit Unit = frontend::parser::parse(Frontend, Preproc);
                const frontend::ast::TranslationUnit* Root = Unit.Root;
                Units.push_back(std::move(Unit));
                const auto ModId = Session->registerSourceModule("app", "app", "app.ink", false, *SrcId, Root);
                if (!ModId.has_value())
                {
                    return std::unexpected(ModId.error());
                }
                Modules.push_back(*ModId);
                auto SemaOut = Driver->compilePackage(Modules);
                SemaOut.CompactSymbols.insert(SemaOut.CompactSymbols.end(), ExtraSymbols.begin(), ExtraSymbols.end());
                EXPECT_TRUE(SemaOut.Succeeded);
                // Destroy Driver before codegen to verify Backend does not depend on SemaDriver lifetime.
                Driver.reset();

                BackendOptions BackOpts;
                BackOpts.Target = HostSpec.Target;
                BackOpts.NormalizedTriple = HostSpec.NormalizedTriple;
                BackOpts.CompilerVersion = std::move(CompilerVersion);
                BackOpts.OptLevel = OptLevel;
                return emitCheckedPackage("app", *Session, SemaOut, BackOpts, OutPaths, &Diagnostics);
            }

            bool compileSourceAndEmitObj(std::string SourceText, CodeGenOptLevel OptLevel, const std::filesystem::path& OutObj, std::string& OutPreOptIr, std::string& OutPostOptIr, std::string& OutDiffSymbol)
            {
                const auto SrcId = Sources.tryAddSource("app.ink", std::move(SourceText));
                if (!SrcId.has_value())
                {
                    return false;
                }
                const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, *SrcId);
                if (Collector.hasErrors())
                {
                    return false;
                }
                frontend::preprocessor::PreprocessorStandardOptions PPOpts;
                PPOpts.Target = HostSpec.Target;
                const auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PPOpts);
                if (!Env.has_value())
                {
                    return false;
                }
                const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, *Env);
                if (Collector.hasErrors())
                {
                    return false;
                }
                frontend::parser::ParsedUnit Unit = frontend::parser::parse(Frontend, Preproc);
                if (Collector.hasErrors() || Unit.Root == nullptr)
                {
                    return false;
                }
                const frontend::ast::TranslationUnit* Root = Unit.Root;
                Units.push_back(std::move(Unit));

                const auto ModId = Session->registerSourceModule("app", "app", "app.ink", false, *SrcId, Root);
                if (!ModId.has_value())
                {
                    return false;
                }
                Modules.push_back(*ModId);

                auto SemaOut = Driver->compilePackage(Modules);
                SemaOut.CompactSymbols.insert(SemaOut.CompactSymbols.end(), ExtraSymbols.begin(), ExtraSymbols.end());
                if (!SemaOut.Succeeded || SemaOut.Reachability == nullptr)
                {
                    return false;
                }

                const auto& Mangler = Driver->mangler();
                const core::Name DiffName = core::NamePool::instance().intern("diff");
                for (const sema::SemDeclHeader& H : Session->declHeadersInModule(*ModId))
                {
                    if (H.Name == DiffName)
                    {
                        OutDiffSymbol = Mangler.mangleFunction(H.Def, nullptr);
                    }
                }

                BackendOptions BackOpts;
                BackOpts.Target = HostSpec.Target;
                BackOpts.NormalizedTriple = HostSpec.NormalizedTriple;
                BackOpts.OptLevel = OptLevel;

                auto Backend = BackendEmitter::create(BackOpts);
                if (!Backend.has_value())
                {
                    return false;
                }

                llvm::LLVMContext LlvmCtx;
                llvm::Module LlvmMod("app", LlvmCtx);
                (*Backend)->configureModule(LlvmMod);

                if (auto Status = emitCheckedModules(LlvmMod, *Session, Mangler, SemaOut); !Status)
                {
                    EmitError = std::move(Status.error());
                    return false;
                }
                Operation = inspectDiff(LlvmMod, OutDiffSymbol);
                OutPreOptIr = BackendEmitter::printModuleIr(LlvmMod);
                BackendOutputPaths OutPaths;
                OutPaths.ObjectFilePath = OutObj;
                OutPaths.CaptureLlvmIr = true;
                const auto EmitRes = (*Backend)->emitAotObjectFile(LlvmMod, OutPaths, &Diagnostics);
                if (!EmitRes.has_value() || !EmitRes->Succeeded)
                {
                    return false;
                }
                OutPostOptIr = EmitRes->EmittedLlvmIr;
                Support = EmitRes->RequiredCompilerSupport;
                return true;
            }
    };
} // namespace ink::codegen::test

#endif
