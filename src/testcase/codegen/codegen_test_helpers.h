#ifndef INK_TESTCASE_CODEGEN_CODEGEN_TEST_HELPERS_H
#define INK_TESTCASE_CODEGEN_CODEGEN_TEST_HELPERS_H

#include "../diagnostic_coverage.h"
#include "../expected_assertions.h"
#include "../process.h"
#include "../sema/builtin_fixture.h"
#include "host_status.h"
#include "ink/codegen/abi_lowering.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/function_emitter.h"
#include "ink/codegen/global_data_emitter.h"
#include "ink/codegen/package_emitter.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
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

#include <expected>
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
        INK_RETURN_IF(!Entry || !Diff || Entry->size() != 1 || Diff->size() != 1 || Entry == Diff, DiffOperation::Missing);
        const llvm::CallBase* Direct = nullptr;
        for (const auto& Instr : llvm::instructions(Entry))
        {
            if (const auto* Call = llvm::dyn_cast<llvm::CallBase>(&Instr))
            {
                INK_RETURN_IF(Direct || Call->getCalledFunction() != Diff, DiffOperation::Missing);
                Direct = Call;
            }
        }
        const auto* Ret = llvm::dyn_cast<llvm::ReturnInst>(Entry->front().getTerminator());
        const auto* Computed = llvm::dyn_cast<llvm::ReturnInst>(Diff->front().getTerminator());
        INK_RETURN_IF(!Direct || !Ret || Ret->getReturnValue() != Direct || !Computed, DiffOperation::Missing);
        const auto* Binary = llvm::dyn_cast_or_null<llvm::BinaryOperator>(Computed->getReturnValue());
        INK_RETURN_IF(!Binary || !Binary->getType()->isIntegerTy(32), DiffOperation::Missing);
        return Binary->getOpcode() == llvm::Instruction::Sub ? DiffOperation::Sub : (Binary->getOpcode() == llvm::Instruction::Add ? DiffOperation::Add : DiffOperation::Missing);
    }

    inline bool hasSubtractionCall(DiffOperation Operation) noexcept
    {
        return Operation == DiffOperation::Sub;
    }

#if INK_TEST_CAN_RUN_HOST
    inline void expectHostStatus(const std::filesystem::path& Exe, const std::vector<std::string>& Args, int Status)
    {
        SCOPED_TRACE(::testing::PrintToString(Args));
        const auto Run = runProcess(Exe, Args);
        ASSERT_TRUE(Run.Launched);
        ASSERT_FALSE(Run.TimedOut);
        ASSERT_TRUE(Run.Exited);
        ASSERT_EQ(Run.ExitCode, Status);
        ink::test::detail::recordLayer("native");
    }

    inline void expectDifference(const std::filesystem::path& Exe, bool MutatedToAdd)
    {
        // Keep the original expected value even for the mutation, then independently verify the sum.
        expectHostStatus(Exe, {"value", "5"}, MutatedToAdd ? InkHostValueMismatch : InkHostSuccess);
        if (MutatedToAdd)
        {
            expectHostStatus(Exe, {"value", "13"}, InkHostSuccess);
        }
    }

    inline ::testing::AssertionResult linkHostExecutableObjects(std::span<const std::filesystem::path> Objects, const std::filesystem::path& OutExe)
    {
#if defined(_MSC_VER)
        const std::filesystem::path Linker(INK_TEST_HOST_LINKER);
        std::vector<std::string> Args = {
            "/NOLOGO",
            "/SUBSYSTEM:CONSOLE",
            "/OUT:" + pathString(OutExe),
            "/LIBPATH:" + std::string(INK_TEST_MSVC_LIB_DIR),
            "/LIBPATH:" + std::string(INK_TEST_UCRT_LIB_DIR),
            "/LIBPATH:" + std::string(INK_TEST_UM_LIB_DIR),
        };
        for (const auto& Obj : Objects)
        {
            Args.push_back(pathString(Obj));
        }
        Args.push_back("msvcrt.lib");
        Args.push_back("vcruntime.lib");
        Args.push_back("ucrt.lib");
        Args.push_back("kernel32.lib");
        const ProcessResult Res = runProcess(Linker, Args);
#else
        const std::filesystem::path Compiler(INK_TEST_HOST_CXX_COMPILER);
        std::vector<std::string> Args;
        for (const auto& Obj : Objects)
        {
            Args.push_back(pathString(Obj));
        }
        Args.push_back("-o");
        Args.push_back(pathString(OutExe));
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

    inline ::testing::AssertionResult linkHostExecutable(const std::filesystem::path& InkObj, const std::filesystem::path& DriverObj, const std::filesystem::path& OutExe)
    {
        const std::filesystem::path StubObj(INK_TEST_RUNTIME_STUB_OBJ);
        const std::array<std::filesystem::path, 3> Objects = {InkObj, DriverObj, StubObj};
        return linkHostExecutableObjects(Objects, OutExe);
    }
#endif

    inline void expectEmittedObject(const std::filesystem::path& Path)
    {
        std::error_code Error;
        const auto Size = std::filesystem::file_size(Path, Error);
        ASSERT_FALSE(Error) << Path;
        ASSERT_GT(Size, 0U);
        ink::test::detail::recordLayer("object");
    }

    struct ObjectEmission
    {
            std::string PreOptIr;
            std::string PostOptIr;
            std::string DiffSymbol;
            DiffOperation Operation = DiffOperation::Missing;
            std::vector<inkmeta::CompilerSupportRef> Support;
    };

    struct SourceCodegenFixture
    {
            std::vector<sema::CompactSymbol> ExtraSymbols;
            bool (*BindSourceModule)(sema::SemaSession&, sema::SemaDriver&, sema::ModuleId) = nullptr;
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

            explicit SourceCodegenFixture(toolchain::driver::ResolvedTargetSpec Spec, std::optional<sema::SemaSessionOptions> CustomOpts = std::nullopt, bool BindTestBuiltins = true)
                : Diagnostics(Sources),
                  Subscription(Diagnostics, Collector),
                  Frontend(Sources, Diagnostics),
                  HostSpec(std::move(Spec)),
                  Context(Frontend, core::SemaConfigLimits{})
            {
                sema::SemaSessionOptions Opts = CustomOpts ? std::move(*CustomOpts) : sema::SemaSessionOptions{};
                if (Opts.CurrentPackageName.empty())
                {
                    Opts.CurrentPackageName = "app";
                }
                Session = std::make_unique<sema::SemaSession>(Context, HostSpec.Target, std::move(Opts));
                if (BindTestBuiltins)
                {
                    sema::bindTestBuiltins(*Session);
                }
                Driver = std::make_unique<sema::SemaDriver>(*Session);
            }

        private:
            core::Diagnostic fixtureError(std::string Stage) const
            {
                if (!Collector.diagnostics().empty())
                {
                    Stage.append(": ");
                    for (const auto& Diag : Collector.diagnostics())
                    {
                        Stage.append(core::diagnosticCode(Diag.Kind));
                        Stage.append(" ");
                        Stage.append(core::formatDiagnosticMessage(Diag).Message);
                        Stage.append("; ");
                    }
                }
                return core::makeDiagnostic<core::DiagnosticKind::CodeGenTargetInitFailed>({}, "fixture", std::move(Stage));
            }

        public:
            std::expected<sema::SemaCompileOutput, core::Diagnostic> checkModules(const std::vector<std::pair<std::string, std::string>>& ModuleSources, std::string_view PackageName = "app")
            {
                INK_RETURN_UNEXPECTED_IF(!Driver, fixtureError("driver unavailable"));
                frontend::preprocessor::PreprocessorStandardOptions PPOpts;
                PPOpts.Target = HostSpec.Target;
                const auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PPOpts);
                INK_RETURN_UNEXPECTED_IF(!Env, fixtureError("preprocessor initialization"));
                for (const auto& [ModPath, SourceText] : ModuleSources)
                {
                    const bool IsDir = std::ranges::any_of(ModuleSources, [&](const auto& Other)
                                                           {
                                                               return Other.first.size() > ModPath.size() + 1U && Other.first.starts_with(ModPath) && Other.first[ModPath.size()] == '.';
                                                           });
                    const std::string FileName = ModPath + ".ink";
                    const auto SrcId = Sources.tryAddSource(FileName, SourceText);
                    INK_RETURN_UNEXPECTED_IF(!SrcId, fixtureError("source registration"));
                    const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, *SrcId);
                    INK_RETURN_UNEXPECTED_IF(Collector.hasErrors(), fixtureError("tokenization"));
                    const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, *Env);
                    INK_RETURN_UNEXPECTED_IF(Collector.hasErrors(), fixtureError("preprocessing"));
                    auto Unit = frontend::parser::parse(Frontend, Preproc);
                    INK_RETURN_UNEXPECTED_IF(Collector.hasErrors() || !Unit.Root, fixtureError("parsing"));
                    Units.push_back(std::move(Unit));
                    const std::string EffectivePkg = ModPath == "std.builtin" ? std::string("std.builtin") : ((ModPath == "std.core" || ModPath.starts_with("std.core.")) ? std::string("std.core") : std::string(PackageName));
                    INK_TRY_ASSIGN(const auto ModId, Session->registerSourceModule(EffectivePkg, ModPath, FileName, IsDir, *SrcId, Units.back().Root));
                    INK_RETURN_UNEXPECTED_IF(BindSourceModule && !BindSourceModule(*Session, *Driver, ModId), fixtureError("module prebinding"));
                    Modules.push_back(ModId);
                }
                auto Output = Driver->compilePackage(Modules);
                INK_RETURN_UNEXPECTED_IF(!Output.Succeeded || !Output.Reachability || Collector.hasErrors(), fixtureError("semantic analysis"));
                Output.CompactSymbols.insert(Output.CompactSymbols.end(), ExtraSymbols.begin(), ExtraSymbols.end());
                return Output;
            }

            std::expected<BackendEmitResult, core::Diagnostic> compileModulesAndEmitPackage(const std::vector<std::pair<std::string, std::string>>& ModuleSources, CodeGenOptLevel OptLevel, const BackendOutputPaths& OutPaths, std::string_view PackageName = "app")
            {
                INK_TRY_ASSIGN(auto SemaOut, checkModules(ModuleSources, PackageName));
                Driver.reset();
                return emitCheckedPackage(PackageName, *Session, SemaOut, backendOptions(OptLevel), OutPaths, &Diagnostics);
            }

            std::expected<sema::SemaCompileOutput, core::Diagnostic> checkSource(std::string SourceText)
            {
                INK_RETURN_UNEXPECTED_IF(!Driver, fixtureError("driver unavailable"));
                const auto SrcId = Sources.tryAddSource("app.ink", std::move(SourceText));
                INK_RETURN_UNEXPECTED_IF(!SrcId, fixtureError("source registration"));
                const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, *SrcId);
                INK_RETURN_UNEXPECTED_IF(Collector.hasErrors(), fixtureError("tokenization"));
                frontend::preprocessor::PreprocessorStandardOptions PPOpts;
                PPOpts.Target = HostSpec.Target;
                const auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PPOpts);
                INK_RETURN_UNEXPECTED_IF(!Env, fixtureError("preprocessor initialization"));
                const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, *Env);
                INK_RETURN_UNEXPECTED_IF(Collector.hasErrors(), fixtureError("preprocessing"));
                auto Unit = frontend::parser::parse(Frontend, Preproc);
                INK_RETURN_UNEXPECTED_IF(Collector.hasErrors() || !Unit.Root, fixtureError("parsing"));
                Units.push_back(std::move(Unit));
                INK_TRY_ASSIGN(const auto ModId, Session->registerSourceModule("app", "app", "app.ink", false, *SrcId, Units.back().Root));
                INK_RETURN_UNEXPECTED_IF(BindSourceModule && !BindSourceModule(*Session, *Driver, ModId), fixtureError("module prebinding"));
                Modules.push_back(ModId);
                auto Output = Driver->compilePackage(Modules);
                INK_RETURN_UNEXPECTED_IF(!Output.Succeeded || !Output.Reachability || Collector.hasErrors(), fixtureError("semantic analysis"));
                Output.CompactSymbols.insert(Output.CompactSymbols.end(), ExtraSymbols.begin(), ExtraSymbols.end());
                return Output;
            }

            BackendOptions backendOptions(CodeGenOptLevel Level) const
            {
                BackendOptions Options;
                Options.Target = HostSpec.Target;
                Options.NormalizedTriple = HostSpec.NormalizedTriple;
                Options.OptLevel = Level;
                return Options;
            }

            std::expected<BackendEmitResult, core::Diagnostic> compileSourceAndEmitPackage(std::string SourceText, const BackendOptions& Options, const BackendOutputPaths& OutPaths)
            {
                INK_TRY_ASSIGN(auto SemaOut, checkSource(std::move(SourceText)));
                // The package path must not borrow the driver after sealing.
                Driver.reset();
                return emitCheckedPackage("app", *Session, SemaOut, Options, OutPaths, &Diagnostics);
            }

            std::expected<BackendEmitResult, core::Diagnostic> compileSourceAndEmitPackage(std::string SourceText, CodeGenOptLevel OptLevel, const BackendOutputPaths& OutPaths, std::optional<std::string> CompilerVersion = std::nullopt)
            {
                auto Options = backendOptions(OptLevel);
                Options.CompilerVersion = std::move(CompilerVersion);
                return compileSourceAndEmitPackage(std::move(SourceText), Options, OutPaths);
            }

            std::expected<ObjectEmission, core::Diagnostic> compileModulesAndEmitObj(const std::vector<std::pair<std::string, std::string>>& ModuleSources, CodeGenOptLevel OptLevel = CodeGenOptLevel::O0, const std::filesystem::path& OutObj = {}, std::string_view PackageName = "app")
            {
                INK_TRY_ASSIGN(const auto SemaOut, checkModules(ModuleSources, PackageName));
                ObjectEmission Output;
                const auto& Mangler = Driver->mangler();
                INK_TRY_ASSIGN(const auto Backend, BackendEmitter::create(backendOptions(OptLevel)));
                llvm::LLVMContext LlvmCtx;
                llvm::Module LlvmMod(std::string(PackageName), LlvmCtx);
                Backend->configureModule(LlvmMod);
                INK_TRY(emitCheckedModules(LlvmMod, *Session, Mangler, SemaOut));

                Output.PreOptIr = BackendEmitter::printModuleIr(LlvmMod);
                const BackendOutputPaths OutPaths{.ObjectFilePath = OutObj, .CaptureLlvmIr = true};
                const PackageSymbols Symbols{*Session, SemaOut};
                INK_TRY_ASSIGN(auto Emitted, Backend->emitAotObjectFile(LlvmMod, OutPaths, &Diagnostics, &Symbols));
                INK_RETURN_UNEXPECTED_IF(!Emitted.Succeeded, fixtureError("object emission"));
                Output.PostOptIr = std::move(Emitted.EmittedLlvmIr);
                Output.Support = std::move(Emitted.RequiredCompilerSupport);
                return Output;
            }

            std::expected<ObjectEmission, core::Diagnostic> compileSourceAndEmitObj(std::string SourceText, CodeGenOptLevel OptLevel = CodeGenOptLevel::O0, const std::filesystem::path& OutObj = {})
            {
                INK_TRY_ASSIGN(const auto SemaOut, checkSource(std::move(SourceText)));
                ObjectEmission Output;
                const auto& Mangler = Driver->mangler();
                const core::Name DiffName = core::NamePool::instance().intern("diff");
                for (const sema::SemDeclHeader& H : Session->declHeadersInModule(Modules.back()))
                {
                    if (H.Name == DiffName)
                    {
                        Output.DiffSymbol = Mangler.mangleFunction(H.Def, nullptr);
                    }
                }

                INK_TRY_ASSIGN(const auto Backend, BackendEmitter::create(backendOptions(OptLevel)));
                llvm::LLVMContext LlvmCtx;
                llvm::Module LlvmMod("app", LlvmCtx);
                Backend->configureModule(LlvmMod);
                INK_TRY(emitCheckedModules(LlvmMod, *Session, Mangler, SemaOut));

                Output.Operation = inspectDiff(LlvmMod, Output.DiffSymbol);
                Output.PreOptIr = BackendEmitter::printModuleIr(LlvmMod);
                const BackendOutputPaths OutPaths{.ObjectFilePath = OutObj, .CaptureLlvmIr = true};
                const PackageSymbols Symbols{*Session, SemaOut};
                INK_TRY_ASSIGN(auto Emitted, Backend->emitAotObjectFile(LlvmMod, OutPaths, &Diagnostics, &Symbols));
                INK_RETURN_UNEXPECTED_IF(!Emitted.Succeeded, fixtureError("object emission"));
                Output.PostOptIr = std::move(Emitted.EmittedLlvmIr);
                Output.Support = std::move(Emitted.RequiredCompilerSupport);
                return Output;
            }
    };
} // namespace ink::codegen::test

#endif
