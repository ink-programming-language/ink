#include "../diagnostic_coverage.h"
#include "../process.h"
#include "../sema/builtin_fixture.h"
#include "ink/codegen/abi_lowering.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/function_emitter.h"
#include "ink/codegen/global_data_emitter.h"
#include "ink/core/config/request_config.h"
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
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

namespace ink::codegen::test
{
    namespace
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

        DiffOperation inspectDiff(const llvm::Module& Module, const std::string& DiffSymbol)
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
        ::testing::AssertionResult linkHostExecutable(const std::filesystem::path& InkObj, const std::filesystem::path& DriverObj, const std::filesystem::path& OutExe)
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
                frontend::FrontendContext Frontend;
                toolchain::driver::ResolvedTargetSpec HostSpec;
                sema::SemaContext Context;
                std::unique_ptr<sema::SemaSession> Session;
                std::unique_ptr<sema::SemaDriver> Driver;
                std::vector<frontend::parser::ParsedUnit> Units;
                std::vector<sema::ModuleId> Modules;

                SourceCodegenFixture()
                    : Diagnostics(Sources),
                      Frontend(Sources, Diagnostics),
                      HostSpec(*toolchain::driver::TargetSpecResolver::resolve(toolchain::driver::TargetSpecInput{})),
                      Context(Frontend, core::SemaConfigLimits{})
                {
                    Diagnostics.addConsumer(Collector);
                    sema::SemaSessionOptions Opts;
                    Opts.CurrentPackageName = "app";
                    Session = std::make_unique<sema::SemaSession>(Context, HostSpec.Target, std::move(Opts));
                    sema::bindTestBuiltins(*Session);
                    Driver = std::make_unique<sema::SemaDriver>(*Session);
                }

                ~SourceCodegenFixture()
                {
                    Diagnostics.removeConsumer(Collector);
                }

                bool compileSourceAndEmitObj(std::string SourceText, CodeGenOptLevel OptLevel, const std::filesystem::path& OutObj, std::string& OutPreOptIr, std::string& OutPostOptIr, std::string& OutDiffSymbol)
                {
                    const auto SrcId = Sources.tryAddSource("app.ink", std::move(SourceText));
                    if (!SrcId.has_value())
                    {
                        return false;
                    }
                    const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, *SrcId);
                    frontend::preprocessor::PreprocessorStandardOptions PPOpts;
                    PPOpts.Target = HostSpec.Target;
                    const auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PPOpts);
                    if (!Env.has_value())
                    {
                        return false;
                    }
                    const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, *Env);
                    frontend::parser::ParsedUnit Unit = frontend::parser::parse(Frontend, Preproc);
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

        enum class ManualBody
        {
            Plain,
            StatementExpressions,
            InvalidConstant,
            UnsupportedCast,
            StringSwitch,
        };

        bool buildManualSubAndEmitObj(bool MutateToAdd, CodeGenOptLevel OptLevel, const std::filesystem::path& OutObj, DiffOperation& Operation, ManualBody Form = ManualBody::Plain)
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            Diagnostics.addConsumer(Collector);
            frontend::FrontendContext Frontend(Sources, Diagnostics);
            const auto HostSpec = toolchain::driver::TargetSpecResolver::resolve(toolchain::driver::TargetSpecInput{});
            if (!HostSpec.has_value())
            {
                return false;
            }
            sema::SemaContext Context(Frontend, core::SemaConfigLimits{});
            sema::SemaSessionOptions Opts;
            Opts.CurrentPackageName = "manual";
            sema::SemaSession Session(Context, HostSpec->Target, std::move(Opts));

            const auto SrcId = Sources.tryAddSource("manual.ink", "");
            if (!SrcId.has_value())
            {
                return false;
            }
            const auto ModId = Session.registerSourceModule("manual", "manual", "manual.ink", false, *SrcId, nullptr);
            if (!ModId.has_value())
            {
                return false;
            }

            const hir::TypeId I32 = Session.typeTable().builtinInt(32U, true);
            hir::TypeLayout I32Layout;
            I32Layout.Type = I32;
            I32Layout.ByteSize = 4U;
            I32Layout.ByteAlign = 4U;
            I32Layout.RequiredAlign = 4U;
            Session.layoutTable().storeLayout(I32, I32Layout);

            const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(1U)};
            const std::array<hir::SemFuncParam, 2> TwoI32 = {hir::SemFuncParam{I32}, hir::SemFuncParam{I32}};

            // Declare internal diff(a: i32, b: i32) -> i32.
            sema::SemDeclHeader DiffHdr;
            DiffHdr.Kind = sema::SemDeclKind::Function;
            DiffHdr.Name = core::NamePool::instance().intern("diff");
            DiffHdr.Origin.Source = *SrcId;
            DiffHdr.Origin.Span = Span;
            DiffHdr.Origin.KeywordOriginModule = *ModId;
            DiffHdr.Origin.KeywordTokenOrdinal = 0U;
            const hir::DefId DiffDef = Session.allocateDefId(*ModId, std::move(DiffHdr));

            sema::SemFunctionDetail DiffFn;
            DiffFn.HasBody = true;
            DiffFn.Signature.CanonicalSig.Abi = hir::AbiKind::Ink;
            DiffFn.Signature.CanonicalSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(TwoI32);
            DiffFn.Signature.CanonicalSig.ReturnType = I32;
            Session.storeFunctionDetail(DiffDef, DiffFn);

            // Declare exported #[abi("C")] #[linkExport("ink_sub")] public func runSub(a: i32, b: i32) -> i32.
            sema::DeclAttrSummary ExportAttrs;
            ExportAttrs.HasExplicitAbi = true;
            ExportAttrs.ExplicitAbi = hir::AbiKind::C;
            ExportAttrs.IsLinkExport = true;
            ExportAttrs.ExplicitLinkSymbol = "ink_sub";
            const sema::DeclAttrSummary* StoredExport = Session.storeDeclAttrSummary(ExportAttrs);

            sema::SemDeclHeader RunHdr;
            RunHdr.Kind = sema::SemDeclKind::Function;
            RunHdr.Name = core::NamePool::instance().intern("runSub");
            RunHdr.Visibility = frontend::ast::VisibilityKind::Public;
            RunHdr.DecodedAttrs = StoredExport;
            RunHdr.Origin.Source = *SrcId;
            RunHdr.Origin.Span = Span;
            RunHdr.Origin.KeywordOriginModule = *ModId;
            RunHdr.Origin.KeywordTokenOrdinal = 10U;
            const hir::DefId RunDef = Session.allocateDefId(*ModId, std::move(RunHdr));

            sema::SemFunctionDetail RunFn;
            RunFn.HasBody = true;
            RunFn.IsExternAbi = true;
            RunFn.Signature.CanonicalSig.Abi = hir::AbiKind::C;
            RunFn.Signature.CanonicalSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(TwoI32);
            RunFn.Signature.CanonicalSig.ReturnType = I32;
            Session.storeFunctionDetail(RunDef, RunFn);

            // Manually construct frozen HIR for diff(a, b) = a - b (or mutated a + b).
            hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
            const hir::HirFuncBody* DiffBody = nullptr;
            {
                const hir::CleanupScopeId ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = DiffDef, .Signature = DiffFn.Signature.CanonicalSig, .Source = *SrcId, .Span = Span});
                Builder.setCurrentSource(*SrcId, {});
                const hir::LocalSlotId SlotA = Builder.allocateSlot(hir::LocalSlotKind::Param, core::NamePool::instance().intern("a"), I32, true, false, Span);
                const hir::LocalSlotId SlotB = Builder.allocateSlot(hir::LocalSlotKind::Param, core::NamePool::instance().intern("b"), I32, true, false, Span);
                const hir::CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope, false, false);
                const hir::HirExpr* RefA = Builder.buildSlotRef(SlotA, I32, hir::PlaceCategory::MutablePlace, Span);
                const hir::HirExpr* RefB = Builder.buildSlotRef(SlotB, I32, hir::PlaceCategory::MutablePlace, Span);
                const hir::HirExpr* Op = Builder.buildBinaryArith(MutateToAdd ? hir::HirBinaryOpKind::Add : hir::HirBinaryOpKind::Sub, RefA, RefB, I32, Span);
                std::vector<const hir::HirStmt*> Stmts;
                if (Form == ManualBody::StatementExpressions)
                {
                    const auto DeferWrite = [&](hir::CleanupScopeId Scope, const hir::HirExpr* Target, const hir::HirExpr* Value)
                    {
                        const auto Cleanup = Builder.pushCleanupScope(Scope, false, true);
                        const std::array Writes = {Builder.buildAssign(hir::AssignmentMode::Update, Target, Value, Value->type(), {}, {}, Span)};
                        hir::HirCleanupAction Action;
                        Action.Kind = hir::CleanupActionKind::DeferStmtBlock;
                        Action.DeferBody = Builder.buildBlock(Cleanup, Writes, Span);
                        Builder.registerCleanupAction(Scope, Action);
                        return Builder.buildDeferReg(Scope, 0U, Span);
                    };

                    // Select *p while p still points to a. An early defer would instead overwrite b.
                    const auto Pointer = Session.typeTable().internPointer(I32, false);
                    const auto SlotP = Builder.allocateSlot(hir::LocalSlotKind::LocalVar, {}, Pointer, true, false, Span);
                    const auto* RefP = Builder.buildSlotRef(SlotP, Pointer, hir::PlaceCategory::MutablePlace, Span);
                    Stmts.push_back(Builder.buildSlotInit(SlotP, Builder.buildAddressOf(RefA, Pointer, Span), {}, Span));
                    const auto PlaceScope = Builder.pushCleanupScope(BodyScope, false, false);
                    const std::array PlaceStmts = {DeferWrite(PlaceScope, RefP, Builder.buildAddressOf(RefB, Pointer, Span))};
                    const auto* Place = Builder.buildStmtExpr(Builder.buildBlock(PlaceScope, PlaceStmts, Span), Builder.buildDeref(RefP, I32, hir::PlaceCategory::MutablePlace, Span), Span);
                    Stmts.push_back(Builder.buildAssign(hir::AssignmentMode::Update, Place, RefA, I32, {}, {}, Span));

                    // A nested return must preserve both the computed difference and the enclosing defer.
                    Stmts.push_back(DeferWrite(BodyScope, RefB, RefA));
                    const auto ReturnScope = Builder.pushCleanupScope(BodyScope, false, false);
                    const auto ValueScope = Builder.pushCleanupScope(ReturnScope, false, false);
                    const std::array ValueStmts = {DeferWrite(ValueScope, RefA, RefB)};
                    const auto* Value = Builder.buildStmtExpr(Builder.buildBlock(ValueScope, ValueStmts, Span), Op, Span);
                    const std::array ReturnStmts = {Builder.buildReturn(ReturnScope, Value, {}, Span)};
                    Op = Builder.buildStmtExpr(Builder.buildBlock(ReturnScope, ReturnStmts, Span), RefA, Span);
                }
                if (Form == ManualBody::InvalidConstant)
                {
                    Op = Builder.buildConstVal({}, I32, hir::PlaceCategory::Rvalue, Span);
                }
                if (Form == ManualBody::UnsupportedCast)
                {
                    Op = Builder.buildCast(hir::HirCastKind::ArrayToSliceView, RefA, I32, Span);
                }
                if (Form == ManualBody::StringSwitch)
                {
                    Stmts.push_back(Builder.buildSwitch(BodyScope, {}, BodyScope, RefA, true, false, {}, nullptr, 0U, Span));
                }
                Stmts.push_back(Builder.buildReturn(BodyScope, Op, {}, Span));
                const hir::HirBlockStmt* Root = Builder.buildBlock(BodyScope, Stmts, Span);
                hir::MutableHirFuncBody Mut = Builder.sealBeforeFlow(Root);
                DiffBody = Builder.finalizeAfterFlow(std::move(Mut));
            }

            // Manually construct frozen HIR for runSub(a, b) = diff(a, b).
            const hir::HirFuncBody* RunBody = nullptr;
            {
                const hir::CleanupScopeId ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = RunDef, .Signature = RunFn.Signature.CanonicalSig, .Source = *SrcId, .Span = Span});
                Builder.setCurrentSource(*SrcId, {});
                const hir::LocalSlotId SlotA = Builder.allocateSlot(hir::LocalSlotKind::Param, core::NamePool::instance().intern("a"), I32, false, false, Span);
                const hir::LocalSlotId SlotB = Builder.allocateSlot(hir::LocalSlotKind::Param, core::NamePool::instance().intern("b"), I32, false, false, Span);
                const hir::CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope, false, false);
                const hir::HirExpr* RefA = Builder.buildSlotRef(SlotA, I32, hir::PlaceCategory::ConstPlace, Span);
                const hir::HirExpr* RefB = Builder.buildSlotRef(SlotB, I32, hir::PlaceCategory::ConstPlace, Span);
                const std::array<const hir::HirExpr*, 2> Args = {RefA, RefB};
                const std::array<std::uint32_t, 2> Map = {0U, 1U};
                hir::HirCallDesc CallDesc;
                CallDesc.Target = hir::HirDirectCallTarget{DiffDef};
                CallDesc.OrderedEvalArgs = Args;
                CallDesc.ParamToEvalOrderMap = Map;
                CallDesc.ResultType = I32;
                CallDesc.Span = Span;
                const hir::HirExpr* Call = Builder.buildCall(CallDesc);
                const hir::HirStmt* Ret = Builder.buildReturn(BodyScope, Call, {}, Span);
                const std::array<const hir::HirStmt*, 1> Stmts = {Ret};
                const hir::HirBlockStmt* Root = Builder.buildBlock(BodyScope, Stmts, Span);
                hir::MutableHirFuncBody Mut = Builder.sealBeforeFlow(Root);
                RunBody = Builder.finalizeAfterFlow(std::move(Mut));
            }

            sema::TypeKeyEncoder TypeKeys(Session);
            sema::SymbolMangler Mangler(Session, TypeKeys);
            const auto DiffSymbol = Mangler.mangleFunction(DiffDef, nullptr);

            BackendOptions BackOpts;
            BackOpts.Target = HostSpec->Target;
            BackOpts.NormalizedTriple = HostSpec->NormalizedTriple;

            BackOpts.OptLevel = OptLevel;

            auto Backend = BackendEmitter::create(BackOpts);
            if (!Backend.has_value())
            {
                return false;
            }

            llvm::LLVMContext LlvmCtx;
            llvm::Module LlvmMod("manual", LlvmCtx);
            (*Backend)->configureModule(LlvmMod);

            AbiLowering Abi(LlvmCtx, Session.typeTable(), Session.layoutTable());
            sema::RuntimeReflectPlan EmptyReflect;
            GlobalDataEmitter Globals(LlvmMod, Session, Mangler, Abi, EmptyReflect);
            FunctionEmitter FuncEmit(LlvmMod, Session, Mangler, Abi, Globals);

            if (!FuncEmit.emitFunctionBody(*DiffBody, sema::MachineLinkageKind::LocalInternal))
            {
                if (Form != ManualBody::Plain && Form != ManualBody::StatementExpressions)
                {
                    EXPECT_TRUE(FuncEmit.error());
                    if (FuncEmit.error())
                    {
                        EXPECT_EQ(FuncEmit.error()->Source, *SrcId);
                    }
                }
                return false;
            }
            if (!FuncEmit.emitFunctionBody(*RunBody, sema::MachineLinkageKind::ExternalStrong))
            {
                return false;
            }

            Operation = inspectDiff(LlvmMod, DiffSymbol);
            if (Form == ManualBody::StatementExpressions)
            {
                bool Computed = false;
                unsigned DeferredStores = 0U;
                for (const auto& Instruction : llvm::instructions(LlvmMod.getFunction(DiffSymbol)))
                {
                    Computed |= Instruction.getOpcode() == llvm::Instruction::Sub;
                    if (Computed && llvm::isa<llvm::StoreInst>(Instruction))
                    {
                        ++DeferredStores;
                    }
                }
                EXPECT_EQ(DeferredStores, 2U);
            }
            BackendOutputPaths OutPaths;
            OutPaths.ObjectFilePath = OutObj;
            const auto EmitRes = (*Backend)->emitAotObjectFile(LlvmMod, OutPaths, &Diagnostics);
            Diagnostics.removeConsumer(Collector);
            return EmitRes.has_value() && EmitRes->Succeeded;
        }
    } // namespace

    // Discarding an expression result cannot hide unsupported callback dispatch or a structural string comparison.
    TEST(CodeGenBackendTest, RejectsUnsupportedDispatchAndStringSwitchBeforeEmission)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto* Source : {"public func f(cb: func() -> void) -> i32 { cb(); return 3; }", R"ink(public func f(s: string) -> i32 { switch (s) { case "a": { return 1; } default: { return 2; } } })ink"})
        {
            SourceCodegenFixture Fix;
            std::string Pre;
            std::string Post;
            std::string Symbol;
            const auto Obj = Temp.path() / "unsupported.obj";
            EXPECT_FALSE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Obj, Pre, Post, Symbol));
            ASSERT_TRUE(Fix.EmitError) << Source;
            ink::test::expectDiagnostic(*Fix.EmitError, core::DiagnosticKind::CodeGenTargetInitFailed);
            EXPECT_TRUE(Fix.EmitError->Source.valid());
            std::error_code Ec;
            EXPECT_FALSE(std::filesystem::exists(Obj, Ec));
        }
    }

    // Invalid HIR cannot silently produce a zero, an identity conversion or an integer comparison of a string.
    TEST(CodeGenBackendTest, RejectsMalformedManualHirAndMissingLayouts)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Fault : {ManualBody::InvalidConstant, ManualBody::UnsupportedCast, ManualBody::StringSwitch})
        {
            DiffOperation Operation;
            const auto Obj = Temp.path() / "invalid.obj";
            EXPECT_FALSE(buildManualSubAndEmitObj(false, CodeGenOptLevel::O0, Obj, Operation, Fault));
            std::error_code Ec;
            EXPECT_FALSE(std::filesystem::exists(Obj, Ec));
        }

        SourceCodegenFixture Fix;
        llvm::LLVMContext Context;
        auto& Types = Fix.Session->typeTable();
        auto& Layouts = Fix.Session->layoutTable();
        AbiLowering Abi(Context, Types, Layouts);
        const auto Tuple = Types.internTuple({});
        EXPECT_EQ(Abi.lowerStorageType({}), nullptr);
        EXPECT_EQ(Abi.lowerStorageType(Tuple), nullptr);
        hir::SemFuncSig Signature;
        Signature.ReturnType = Tuple;
        EXPECT_FALSE(Abi.lowerFunctionSignature(Signature));
        hir::TypeLayout Empty;
        Empty.Type = Tuple;
        Layouts.storeLayout(Tuple, Empty);
        ASSERT_NE(Abi.lowerStorageType(Tuple), nullptr);
        EXPECT_EQ(Abi.lowerStorageType(Tuple)->getArrayNumElements(), 0U);
        sema::RuntimeReflectPlan Reflect;
        sema::TypeKeyEncoder Keys(*Fix.Session);
        sema::SymbolMangler Mangler(*Fix.Session, Keys);
        llvm::Module Module("invalid", Context);
        GlobalDataEmitter Globals(Module, *Fix.Session, Mangler, Abi, Reflect);
        const auto I32 = Types.builtinInt(32U, true);
        const auto Large = core::IntegerBits::fromWords(128U, std::array<std::uint64_t, 2>{0U, 1U});
        ASSERT_TRUE(Large);
        auto& Pool = Fix.Session->constValPool();
        EXPECT_EQ(Globals.lowerConstantValue(Pool.intern(sema::ComptimeValue::makeSignedInt(I32, *Large)), I32), nullptr);
        EXPECT_EQ(Globals.lowerConstantValue(hir::ConstValId{Pool.size()}, I32), nullptr);
        const auto Zero = Pool.intern(sema::ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 0)));
        ASSERT_NE(Globals.lowerConstantValue(Zero, I32), nullptr);
        EXPECT_TRUE(Globals.lowerConstantValue(Zero, I32)->isNullValue());

        FunctionEmitter Functions(Module, *Fix.Session, Mangler, Abi, Globals);
        const auto Trap = Fix.Session->target().decorateExternalSymbol("__ink_trap", target::CallingConvention::DefaultC, true);
        auto* WrongType = llvm::FunctionType::get(llvm::Type::getInt32Ty(Context), false);
        llvm::Function::Create(WrongType, llvm::GlobalValue::ExternalLinkage, formatAotLlvmGlobalName(Trap, true), &Module);
        EXPECT_EQ(Functions.getOrDeclareTrapFunction(), nullptr);
        ASSERT_TRUE(Functions.error());
        ink::test::expectDiagnostic(*Functions.error(), core::DiagnosticKind::CodeGenProgramLinkConflict);
    }

    // External linkage propagates through private chains and cycles without duplicating or retaining unrelated definitions.
    TEST(CodeGenBackendTest, PropagatesExternalLinkageThroughPrivateCycle)
    {
        SourceCodegenFixture Fix;
        std::string Pre;
        std::string Post;
        std::string Symbol;
        const auto* Source = R"ink(
func unused(x: i32) -> i32 { return x; }
func h(x: i32) -> i32 { if (x == 0) { return 0; } return g(x - 1); }
func g(x: i32) -> i32 { return h(x); }
public func f(x: i32) -> i32 { return g(x); }
)ink";
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        EXPECT_EQ(Pre.find("define internal"), std::string::npos);
        const auto& Mangler = Fix.Driver->mangler();
        for (const auto& Decl : Fix.Session->declHeadersInModule(Fix.Modules.front()))
        {
            const auto Name = core::NamePool::instance().text(Decl.Name);
            const auto Mangled = Mangler.mangleFunction(Decl.Def, nullptr);
            EXPECT_EQ(Pre.find(Mangled) == std::string::npos, Name == "unused") << Name;
        }
    }

    // Sealed lookup keys retain distinct instances, wrappers and synthesized bodies, and cannot leak into the next package.
    TEST(CodeGenBackendTest, UsesOnlyTheCurrentPackageBodyIndex)
    {
        SourceCodegenFixture Fix;
        const auto Id = Fix.Sources.tryAddSource("index.ink", "");
        ASSERT_TRUE(Id);
        const auto Module = Fix.Session->registerSourceModule("app", "app", "index.ink", false, *Id, nullptr);
        ASSERT_TRUE(Module);
        hir::HirModule Unit(Module->Index, "app");
        const hir::DefId Def{Module->Index, 1U};
        hir::MonomorphKey Instance;
        Instance.TemplateDef = Def;
        hir::HirFuncBody Base;
        Base.OwnerDef = Def;
        auto Wrapper = Base;
        Wrapper.WrapLayerDepth = 1U;
        auto Synthesized = Base;
        Synthesized.SynthTag = hir::SynthLifecycleTag::DropInPlace;
        auto Specialized = Base;
        Specialized.InstanceKey = &Instance;
        for (const auto* Body : {&Base, &Wrapper, &Synthesized, &Specialized})
        {
            Unit.addConcreteFunction(Body);
        }
        const std::array<sema::ModuleId, 1> Modules = {*Module};
        const std::array<const hir::HirModule*, 1> Units = {&Unit};
        sema::ReachabilityCollector Reachability(*Fix.Session);
        ASSERT_TRUE(Reachability.collectPackageReachability(Modules, Units, {}, {}, std::nullopt));
        EXPECT_EQ(Reachability.findBody({Def}), &Base);
        EXPECT_EQ(Reachability.findBody({Def, nullptr, 1U}), &Wrapper);
        EXPECT_EQ(Reachability.findBody({Def, nullptr, 0U, hir::SynthLifecycleTag::DropInPlace}), &Synthesized);
        EXPECT_EQ(Reachability.findBody({Def, &Instance}), &Specialized);
        ASSERT_TRUE(Reachability.collectPackageReachability(Modules, {}, {}, {}, std::nullopt));
        EXPECT_EQ(Reachability.findBody({Def}), nullptr);
        EXPECT_EQ(Reachability.findBody({Def, &Instance}), nullptr);
    }

    // Validate the complete compact payload before declaring any machine symbol, with both conflicting origins attached.
    TEST(CodeGenBackendTest, RejectsCompactSymbolCollisions)
    {
        SourceCodegenFixture Fix;
        Fix.ExtraSymbols.push_back({"_INK_collision", {1U}, {}, {}, {}});
        Fix.ExtraSymbols.push_back({"_INK_collision", {2U}, {}, {}, {}});
        std::string Pre;
        std::string Post;
        std::string Symbol;
        EXPECT_FALSE(Fix.compileSourceAndEmitObj("public func f() -> i32 { return 3; }", CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        ASSERT_TRUE(Fix.EmitError);
        ink::test::expectDiagnostic(*Fix.EmitError, core::DiagnosticKind::CodeGenProgramLinkConflict);
        EXPECT_EQ(Fix.EmitError->Related.size(), 1U);
    }

    // A native export can collide with an ordinary function after literal-prefix processing and target decoration.
    TEST(CodeGenBackendTest, RejectsMachineNameCollisions)
    {
        SourceCodegenFixture First;
        std::string Pre;
        std::string Post;
        std::string Symbol;
        const std::string Source = "public func diff(a: i32, b: i32) -> i32 { return a - b; }";
        ASSERT_TRUE(First.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        ASSERT_FALSE(Symbol.empty());
        SourceCodegenFixture Second;
        const std::string Collision = Source + "\n#[abi(\"C\")] #[linkExport(\"" + Symbol + "\")] public func other() -> i32 { return 0; }";
        EXPECT_FALSE(Second.compileSourceAndEmitObj(Collision, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        ASSERT_TRUE(Second.EmitError);
        ink::test::expectDiagnostic(*Second.EmitError, core::DiagnosticKind::CodeGenProgramLinkConflict);
        EXPECT_EQ(Second.EmitError->Related.size(), 1U);
    }

    // Reject incompatible runtime imports in Sema and reuse compatible trap declarations in generated checks.
    TEST(CodeGenBackendTest, ValidatesReservedImportsAgainstRuntimeAbi)
    {
        std::string Pre;
        std::string Post;
        std::string Symbol;
        for (const auto* Declaration : {R"ink(#[abi("C")] #[linkImport("__ink_trap")] func bad() -> i32;)ink", R"ink(#[abi("C")] #[linkImport("__ink_string_copy")] var bad: i32;)ink"})
        {
            SourceCodegenFixture Fix;
            EXPECT_FALSE(Fix.compileSourceAndEmitObj(Declaration, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
            const auto& Diagnostics = Fix.Collector.diagnostics();
            ASSERT_FALSE(Diagnostics.empty());
            ink::test::expectDiagnostic(Diagnostics.back(), core::DiagnosticKind::SemaRuntimeEntryConflict);
        }
        SourceCodegenFixture Fix;
        const auto* Valid = R"ink(
#[abi("C")] #[linkImport("__ink_trap")] func trap(code: u32) -> void;
public func callTrap(code: u32) -> void { trap(code); }
public func divide(x: i32, y: i32) -> i32 { return x / y; }
)ink";
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Valid, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        EXPECT_NE(Pre.find("__ink_trap"), std::string::npos);
        EXPECT_EQ(Pre.find("__ink_trap.1"), std::string::npos);
        EXPECT_NE(Pre.find("noreturn"), std::string::npos);
    }

    // Deferred nested loops grow the jump table while continue and break still need the original destination.
    TEST(CodeGenHostExecutionTest, PreservesOuterJumpTargetsAcrossNestedDeferredLoops)
    {
        SourceCodegenFixture Fix;
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        std::string Source = R"ink(#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var count: i32 = 0;
    var step: i32 = 0;
    while (step < b) {
        defer {
)ink";
        for (int I = 0; I < 18; ++I)
        {
            Source += "while (a < 0) {";
        }
        Source += std::string(18, '}');
        Source += R"ink(
            count += 1;
        }
        step += 1;
        if (step == 1) { continue; }
        break;
    }
    return count;
})ink";
        std::string Pre;
        std::string Post;
        std::string Symbol;
        const auto Obj = Temp.path() / ("jump" + Fix.HostSpec.ObjectFileExtension);
        const auto Exe = Temp.path() / ("jump" + Fix.HostSpec.ExecutableExtension);
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Obj, Pre, Post, Symbol));
#if INK_TEST_CAN_RUN_HOST
        ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
        const auto Run = runProcess(Exe, {});
        ASSERT_TRUE(Run.Exited);
        EXPECT_EQ(Run.ExitCode, 2);
#endif
    }

    // The disconnected entry still returns five and has a sub instruction, but no longer calls diff.
    TEST(CodeGenHostExecutionTest, SourceGroupSubAndMutationCheckAtO0AndO2)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            for (const auto Expected : {DiffOperation::Sub, DiffOperation::Add, DiffOperation::Missing})
            {
                SourceCodegenFixture Fix;
                const std::string Stem = "source-" + std::string(codeGenOptLevelName(Level)) + "-" + std::to_string(static_cast<unsigned>(Expected));
                const auto Obj = Temp.path() / (Stem + Fix.HostSpec.ObjectFileExtension);
                const auto Exe = Temp.path() / (Stem + Fix.HostSpec.ExecutableExtension);
                std::string Pre;
                std::string Post;
                std::string DiffSym;
                std::string Source = "func diff(a: i32, b: i32) -> i32 { return ";
                Source += Expected == DiffOperation::Add ? "a + b;" : "a - b;";
                Source += R"ink( }
#[abi("C")] #[linkExport("ink_sub")]
public func runSub(a: i32, b: i32) -> i32 { return )ink";
                Source += Expected == DiffOperation::Missing ? "a - b; }" : "diff(a, b); }";
                ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj, Pre, Post, DiffSym));
                EXPECT_EQ(Fix.Operation, Expected);
                ASSERT_FALSE(DiffSym.empty());
                EXPECT_EQ(Pre.find(DiffSym) == std::string::npos, Expected == DiffOperation::Missing);
                EXPECT_EQ(Pre.find("mustprogress"), std::string::npos);
                EXPECT_EQ(Pre.find("unnamed_addr"), std::string::npos);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                const auto Run = runProcess(Exe, {});
                ASSERT_TRUE(Run.Exited);
                EXPECT_EQ(Run.ExitCode, Expected == DiffOperation::Add ? 13 : 5);
#endif
            }
        }
    }

    // Independently built frozen HIR must return the value of its single direct call at both optimization levels.
    TEST(CodeGenHostExecutionTest, ManualHirGroupSubAndMutationCheckAtO0AndO2)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            for (const bool Mutate : {false, true})
            {
                const std::string Stem = "manual-" + std::string(codeGenOptLevelName(Level)) + "-" + std::to_string(static_cast<unsigned>(Mutate));
                const auto Obj = Temp.path() / (Stem + Spec->ObjectFileExtension);
                const auto Exe = Temp.path() / (Stem + Spec->ExecutableExtension);
                DiffOperation Operation;
                ASSERT_TRUE(buildManualSubAndEmitObj(Mutate, Level, Obj, Operation));
                EXPECT_EQ(Operation, Mutate ? DiffOperation::Add : DiffOperation::Sub);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                const auto Run = runProcess(Exe, {});
                ASSERT_TRUE(Run.Exited);
                EXPECT_EQ(Run.ExitCode, Mutate ? 13 : 5);
#endif
            }
        }
    }

    // Block expressions evaluate addresses and values before defer, including returns that leave an enclosing block.
    TEST(CodeGenHostExecutionTest, StatementExpressionsPreserveResultsAndOuterDefers)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem = "stmt-expr-" + std::string(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Spec->ObjectFileExtension);
            DiffOperation Operation;
            ASSERT_TRUE(buildManualSubAndEmitObj(false, Level, Obj, Operation, ManualBody::StatementExpressions));
            EXPECT_EQ(Operation, DiffOperation::Sub);
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / (Stem + Spec->ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            const auto Run = runProcess(Exe, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 5);
#endif
        }
    }

    // Verify alias-sensitive compound updates, a single address evaluation, cleanup order and temporary lifetimes on the host.
    TEST(CodeGenHostExecutionTest, EvaluatesUpdatesReturnsAndReferencesInOrder)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const std::string Source = R"ink(
var n: i32 = 7;
func locate(p: *i32, count: *i32) -> *i32 { *count += 1; return p; }
func set(p: *i32) -> i32 { *p = 20; return 1; }
func put(p: *i32) -> void { *p = 7; }
func pass(p: *i32) -> void { defer { *p += 3; } return put(p); }
func move(value: i32) -> i32 { return value + 1; }
func read(x: &const i32) -> i32 { return x; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var x: i32 = a;
    var count: i32 = 0;
    *locate(&x, &count) += set(&x);
    var y: i32 = b;
    pass(&y);
    const r: &const i32 = a + 1;
    const ch: char = '😀';
    if (cast[i32](ch) != 128512) { return 99; }
    return x + count + y + r + read(7) + checkCast[i32](n) + move(b);
}
)ink";
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            SourceCodegenFixture Fix;
            const auto Stem = "order-" + std::string(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Fix.HostSpec.ObjectFileExtension);
            const auto Exe = Temp.path() / (Stem + Fix.HostSpec.ExecutableExtension);
            std::string Pre;
            std::string Post;
            std::string Symbol;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj, Pre, Post, Symbol));
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            const auto Run = runProcess(Exe, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 21 + 1 + 10 + 10 + 7 + 7 + 5);
#endif
        }
    }

    // Overload probes must not duplicate side effects. Named arguments run in source order before defaults.
    TEST(CodeGenHostExecutionTest, MaterializesConditionalArgumentsOnceInSourceOrder)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const std::string Source = R"ink(
var trace: i32 = 0;
func mark(digit: i32) -> bool { trace = trace * 10 + digit; return true; }
func combine(lhs: &const i32, rhs: i32, suffix: i32 = if (mark(3)) 4 else 0) -> i32 { return lhs + rhs + suffix; }
func combine(lhs: bool, rhs: bool) -> i32 { return 99; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const value = combine(rhs = if (mark(1)) 2 else 0, lhs = if (mark(2)) 1 else 0);
    if (trace != 123) { return 98; }
    return value;
}
)ink";
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            SourceCodegenFixture Fix;
            const auto Stem = "conditional-args-" + std::string(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Fix.HostSpec.ObjectFileExtension);
            const auto Exe = Temp.path() / (Stem + Fix.HostSpec.ExecutableExtension);
            std::string Pre;
            std::string Post;
            std::string Symbol;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj, Pre, Post, Symbol));
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            const auto Run = runProcess(Exe, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 7);
#endif
        }
    }

    // A typed null must trigger CheckCastFailed before the enclosing function can return.
    TEST(CodeGenHostExecutionTest, CheckedPointerTrapsAtO0AndO2)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const std::string Source = R"ink(
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const p: *i32 = nullptr;
    _ = checkCast[*i32](p);
    return a - b;
}
)ink";
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            SourceCodegenFixture Fix;
            const auto Stem = "null-" + std::string(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Fix.HostSpec.ObjectFileExtension);
            const auto Exe = Temp.path() / (Stem + Fix.HostSpec.ExecutableExtension);
            std::string Pre;
            std::string Post;
            std::string Symbol;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj, Pre, Post, Symbol));
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            const auto Run = runProcess(Exe, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 100 + static_cast<int>(hir::HirTrapKind::CheckCastFailed));
#endif
        }
    }

    // Verify integer wrapping arithmetic, MIN/-1 division and remainder, overshift clamping, and runtime traps (DivideByZero and NegativeShift) in executed host binaries.
    TEST(CodeGenHostExecutionTest, IntegerArithmeticLoweringAndRuntimeTraps)
    {
        ink::test::TemporaryDirectory Temp;
        const auto& TempDir = Temp.path();
        ASSERT_FALSE(TempDir.empty());

        const std::string ArithSrc = "#[abi(\"C\")] #[linkExport(\"ink_wrap_add\")]\n"
                                     "public func wrapAdd(a: i32, b: i32) -> i32 { return a + b; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_div\")]\n"
                                     "public func safeDiv(a: i32, b: i32) -> i32 { return a / b; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_mod\")]\n"
                                     "public func safeMod(a: i32, b: i32) -> i32 { return a % b; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_shift_u8_u64\")]\n"
                                     "public func shiftU8(v: u8, s: u64) -> u8 { return v << s; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_shift_i32_i32\")]\n"
                                     "public func shiftI32(v: i32, s: i32) -> i32 { return v >> s; }\n";

        const std::array<CodeGenOptLevel, 2> Levels = {CodeGenOptLevel::O0, CodeGenOptLevel::O2};
        for (const CodeGenOptLevel Level : Levels)
        {
            SourceCodegenFixture Fix;
            const std::string Suffix = std::string(codeGenOptLevelName(Level));
            const std::filesystem::path ObjPath = TempDir / ("arith_" + Suffix + Fix.HostSpec.ObjectFileExtension);
            const std::filesystem::path ExePath = TempDir / ("arith_" + Suffix + Fix.HostSpec.ExecutableExtension);
            std::string PreOptIr;
            std::string PostOptIr;
            std::string DiffSym;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(ArithSrc, Level, ObjPath, PreOptIr, PostOptIr, DiffSym));
            EXPECT_EQ(PreOptIr.find("add nsw"), std::string::npos);

#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, std::filesystem::path(INK_TEST_HOST_ARITH_DRIVER_OBJ), ExePath));

            const ProcessResult Normal = runProcess(ExePath, {"normal"});
            ASSERT_TRUE(Normal.Exited);
            EXPECT_EQ(Normal.ExitCode, 0);

            const ProcessResult DivZero = runProcess(ExePath, {"div0"});
            ASSERT_TRUE(DivZero.Exited);
            EXPECT_EQ(DivZero.ExitCode, static_cast<int>(100U + static_cast<std::uint32_t>(hir::HirTrapKind::DivideByZero)));

            const ProcessResult NegShift = runProcess(ExePath, {"negshift"});
            ASSERT_TRUE(NegShift.Exited);
            EXPECT_EQ(NegShift.ExitCode, static_cast<int>(100U + static_cast<std::uint32_t>(hir::HirTrapKind::NegativeShift)));
#endif
        }
    }

    // Verify strict IEEE-754 single-rounding floating-point execution of (x + 1) - x on f32 (16777216.0) and f64 (9007199254740992.0) yields exact 0.0 at both O0 and O2.
    TEST(CodeGenHostExecutionTest, StrictIeee754FloatPrecisionAtO0AndO2)
    {
        ink::test::TemporaryDirectory Temp;
        const auto& TempDir = Temp.path();
        ASSERT_FALSE(TempDir.empty());

        const std::string FloatSrc = "#[abi(\"C\")] #[linkExport(\"ink_fp32_cancel\")]\n"
                                     "public func fp32Cancel(x: f32) -> f32 { return (x + 1.0) - x; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_fp64_cancel\")]\n"
                                     "public func fp64Cancel(x: f64) -> f64 { return (x + 1.0) - x; }\n";

        const std::array<CodeGenOptLevel, 2> Levels = {CodeGenOptLevel::O0, CodeGenOptLevel::O2};
        for (const CodeGenOptLevel Level : Levels)
        {
            SourceCodegenFixture Fix;
            const std::string Suffix = std::string(codeGenOptLevelName(Level));
            const std::filesystem::path ObjPath = TempDir / ("fp_" + Suffix + Fix.HostSpec.ObjectFileExtension);
            const std::filesystem::path ExePath = TempDir / ("fp_" + Suffix + Fix.HostSpec.ExecutableExtension);
            std::string PreOptIr;
            std::string PostOptIr;
            std::string DiffSym;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(FloatSrc, Level, ObjPath, PreOptIr, PostOptIr, DiffSym));
            if (Fix.HostSpec.Target.os() == target::TargetOS::Windows && Fix.HostSpec.Target.abiEnvironment() == "msvc" && Fix.HostSpec.Target.arch() == target::TargetArch::X86_64)
            {
                ASSERT_EQ(Fix.Support.size(), 1U);
                EXPECT_EQ(Fix.Support.front().HelperName, "_fltused");
                EXPECT_FALSE(Fix.Support.front().PhysicalContract.empty());
            }
            EXPECT_EQ(PreOptIr.find("fmuladd"), std::string::npos);
            EXPECT_EQ(PostOptIr.find("fmuladd"), std::string::npos);
            EXPECT_EQ(PostOptIr.find("contract"), std::string::npos);

#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, std::filesystem::path(INK_TEST_HOST_FLOAT_DRIVER_OBJ), ExePath));
            const ProcessResult Run = runProcess(ExePath, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 0);
#endif
        }
    }

    // The i686 backend must report the exact COFF names of compiler-generated division and remainder calls.
    TEST(CodeGenBackendTest, Win32DivisionContractsMatchCoffReferences)
    {
        toolchain::driver::TargetSpecInput Input;
        Input.Triple = "i686-pc-windows-msvc";
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve(Input);
        ASSERT_TRUE(Spec);
        BackendOptions Options;
        Options.Target = Spec->Target;
        Options.NormalizedTriple = Spec->NormalizedTriple;
        const auto Backend = BackendEmitter::create(Options);
        std::string LookupError;
        if (!Backend && !llvm::TargetRegistry::lookupTarget(llvm::Triple(Options.NormalizedTriple), LookupError))
        {
            GTEST_SKIP() << LookupError;
        }
        ASSERT_TRUE(Backend);
        llvm::LLVMContext Context;
        llvm::Module Module("win32", Context);
        (*Backend)->configureModule(Module);
        llvm::IRBuilder<> Builder(Context);
        auto* I64 = Builder.getInt64Ty();
        auto* Signature = llvm::FunctionType::get(I64, {I64, I64}, false);
        for (const auto Op : {llvm::Instruction::SDiv, llvm::Instruction::UDiv, llvm::Instruction::SRem, llvm::Instruction::URem})
        {
            auto* Function = llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage, llvm::Instruction::getOpcodeName(Op), &Module);
            Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
            Builder.CreateRet(Builder.CreateBinOp(Op, Function->getArg(0), Function->getArg(1)));
        }

        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        BackendOutputPaths Paths;
        Paths.ObjectFilePath = Temp.path() / "win32.obj";
        Paths.AsmPath = Temp.path() / "win32.s";
        const auto Emitted = (*Backend)->emitAotObjectFile(Module, Paths);
        ASSERT_TRUE(Emitted);
        EXPECT_EQ(Emitted->RequiredCompilerSupport, Emitted->AssemblyCompilerSupport);
        auto Object = llvm::object::ObjectFile::createObjectFile(pathString(Paths.ObjectFilePath));
        if (!Object)
        {
            FAIL() << llvm::toString(Object.takeError());
        }
        std::set<std::string> Undefined;
        for (const auto& Symbol : Object->getBinary()->symbols())
        {
            auto Flags = Symbol.getFlags();
            if (!Flags)
            {
                FAIL() << llvm::toString(Flags.takeError());
            }
            if ((*Flags & llvm::object::SymbolRef::SF_Undefined) != 0U)
            {
                auto Name = Symbol.getName();
                if (!Name)
                {
                    FAIL() << llvm::toString(Name.takeError());
                }
                Undefined.insert(Name->str());
            }
        }
        const std::set<std::string> Expected = {"__alldiv", "__aulldiv", "__allrem", "__aullrem"};
        EXPECT_EQ(Undefined, Expected);
        ASSERT_EQ(Emitted->RequiredCompilerSupport.size(), Expected.size());
        for (const auto& Ref : Emitted->RequiredCompilerSupport)
        {
            EXPECT_EQ(Undefined.erase(Ref.HelperName), 1U);
            EXPECT_EQ(Ref.LibraryName, "crt");
            EXPECT_FALSE(Ref.PhysicalContract.empty());
        }
        EXPECT_TRUE(Undefined.empty());
    }

    // Platform-specific runtime contracts include type, argument count, data/function identity and calling convention.
    TEST(CodeGenBackendTest, NativeContractsFollowTargetAndRejectAbiMismatches)
    {
        toolchain::driver::TargetSpecInput Input;
        Input.Triple = "i686-pc-windows-msvc";
        const auto Win32 = toolchain::driver::TargetSpecResolver::resolve(Input);
        ASSERT_TRUE(Win32);
        Input.Triple = "x86_64-pc-windows-msvc";
        const auto Win64 = toolchain::driver::TargetSpecResolver::resolve(Input);
        ASSERT_TRUE(Win64);
        const auto Divide = hir::TargetHelperTable::findHelper(Win32->Target, "__alldiv");
        ASSERT_TRUE(Divide);
        EXPECT_EQ(Divide->SymbolName, "_alldiv");
        EXPECT_FALSE(hir::TargetHelperTable::findHelper(Win32->Target, "_alldiv"));
        EXPECT_TRUE(hir::TargetHelperTable::findHelper(Win32->Target, "_memcpy"));
        EXPECT_TRUE(hir::TargetHelperTable::findHelper(Win32->Target, "__fltused"));
        EXPECT_FALSE(hir::TargetHelperTable::findHelper(Win64->Target, "__alldiv"));
        EXPECT_EQ(Divide->Signature.Abi, hir::AbiKind::StdCall);
        EXPECT_EQ(Divide->Signature.paramCount(), 2U);
        const auto Marker = hir::TargetHelperTable::findHelper(Win64->Target, "_fltused");
        ASSERT_TRUE(Marker);
        EXPECT_TRUE(Marker->Signature.IsData);
        llvm::LLVMContext Context;
        llvm::Module Module("abi", Context);
        const auto& Trap = hir::runtime::Trap;
        auto* Type = AbiLowering::nativeFunctionType(Context, Trap.Signature, 32U);
        auto* Entry = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage, Trap.SymbolName, &Module);
        EXPECT_TRUE(AbiLowering::matchesNativeSignature(*Entry, Trap.Signature, 32U));
        Entry->setCallingConv(llvm::CallingConv::X86_StdCall);
        EXPECT_FALSE(AbiLowering::matchesNativeSignature(*Entry, Trap.Signature, 32U));
        EXPECT_FALSE(AbiLowering::matchesNativeSignature(*Entry, Marker->Signature, 32U));
        auto* Small = AbiLowering::nativeFunctionType(Context, hir::runtime::HeapAlloc.Signature, 32U);
        auto* Wide = AbiLowering::nativeFunctionType(Context, hir::runtime::HeapAlloc.Signature, 64U);
        EXPECT_TRUE(Small->getParamType(0)->isIntegerTy(32U));
        EXPECT_TRUE(Wide->getParamType(0)->isIntegerTy(64U));
    }

    // Each public optimization spelling round-trips. Invalid values and unsupported target modes fail before LLVM initialization.
    TEST(CodeGenBackendTest, RejectsUnsupportedOptionsWithoutTerminating)
    {
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        BackendOptions Options;
        Options.Target = Spec->Target;
        Options.NormalizedTriple = Spec->NormalizedTriple;
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O1, CodeGenOptLevel::O2, CodeGenOptLevel::O3, CodeGenOptLevel::Os, CodeGenOptLevel::Oz})
        {
            EXPECT_EQ(parseCodeGenOptLevel(codeGenOptLevelName(Level)), Level);
            Options.OptLevel = Level;
            const auto Backend = BackendEmitter::create(Options);
            ASSERT_TRUE(Backend);
            EXPECT_EQ((*Backend)->buildKey().OptLevel, Level);
        }
        EXPECT_FALSE(parseCodeGenOptLevel("O4"));
        EXPECT_FALSE(parseCodeGenOptLevel("-O2"));
        for (const auto Debug : {DebugInfoLevel::LineTablesOnly, DebugInfoLevel::Full})
        {
            Options.DebugInfo = Debug;
            const auto Failed = BackendEmitter::create(Options);
            ASSERT_FALSE(Failed);
            ink::test::expectDiagnostic(Failed.error(), core::DiagnosticKind::CodeGenTargetInitFailed);
        }
        Options.DebugInfo = DebugInfoLevel::None;
        Options.RelocModel = RelocModelKind::ROPI;
        EXPECT_FALSE(BackendEmitter::create(Options));
        Options.RelocModel = RelocModelKind::Default;
        Options.CodeModel = Spec->Target.arch() == target::TargetArch::AArch64 ? CodeModelKind::Medium : CodeModelKind::Tiny;
        const auto Failed = BackendEmitter::create(Options);
        ASSERT_FALSE(Failed);
        ink::test::expectDiagnostic(Failed.error(), core::DiagnosticKind::CodeGenTargetInitFailed);
    }

    // A module without a reachable body never initializes a MachineFunction or its analysis state.
    TEST(CodeGenBackendTest, EmptyUnitHasNoMachineReferences)
    {
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        BackendOptions Options;
        Options.Target = Spec->Target;
        Options.NormalizedTriple = Spec->NormalizedTriple;
        const auto Backend = BackendEmitter::create(Options);
        ASSERT_TRUE(Backend);
        const auto Key = (*Backend)->buildKey();
        EXPECT_NE(Key.RelocModel, RelocModelKind::Default);
        EXPECT_NE(Key.CodeModel, CodeModelKind::Default);
        EXPECT_EQ(Key.Cpu, Spec->Target.cpu());

        llvm::LLVMContext Context;
        llvm::Module Module("empty", Context);
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        BackendOutputPaths Paths;
        Paths.ObjectFilePath = Temp.path() / "empty.obj";
        Paths.AsmPath = Temp.path() / "empty.s";
        const auto Emitted = (*Backend)->emitAotObjectFile(Module, Paths);
        ASSERT_TRUE(Emitted);
        EXPECT_TRUE(Emitted->RequiredCompilerSupport.empty());
        EXPECT_TRUE(Emitted->AssemblyCompilerSupport.empty());
        EXPECT_TRUE(Emitted->EmittedLlvmIr.empty());
        BackendOutputPaths Capture;
        Capture.CaptureLlvmIr = true;
        const auto Captured = (*Backend)->emitAotObjectFile(Module, Capture);
        ASSERT_TRUE(Captured);
        EXPECT_EQ(Captured->EmittedLlvmIr, BackendEmitter::printModuleIr(Module));
    }

    // Preserve only surviving compiler helpers, distinguish literal FFI imports and reject conflicting contracts before writing.
    TEST(CodeGenBackendTest, MachineHelperProvenanceAndCollision)
    {
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        BackendOptions Options;
        Options.Target = Spec->Target;
        Options.NormalizedTriple = Spec->NormalizedTriple;
        Options.OptLevel = CodeGenOptLevel::O2;
        const auto Backend = BackendEmitter::create(Options);
        ASSERT_TRUE(Backend);
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Symbol = Options.Target.decorateExternalSymbol("memcpy", target::CallingConvention::DefaultC, true);
        for (const bool Retain : {false, true})
        {
            for (const bool Conflict : {false, true})
            {
                llvm::LLVMContext Context;
                llvm::Module Module("helper-intrinsic", Context);
                (*Backend)->configureModule(Module);
                llvm::IRBuilder<> Builder(Context);
                auto* Ptr = Builder.getPtrTy();
                auto* Size = Module.getDataLayout().getIntPtrType(Context);
                auto* Signature = llvm::FunctionType::get(Ptr, {Ptr, Ptr, Size}, false);
                auto* ImportType = Conflict ? llvm::FunctionType::get(Builder.getVoidTy(), false) : Signature;
                auto* Explicit = llvm::Function::Create(ImportType, llvm::GlobalValue::ExternalLinkage, "\x01" + Symbol, &Module);
                auto* Caller = llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage, "test_copy", &Module);
                Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
                if (Conflict)
                {
                    Builder.CreateCall(Explicit);
                }
                else
                {
                    Builder.CreateCall(Explicit, {Caller->getArg(0), Caller->getArg(1), Caller->getArg(2)});
                }
                llvm::Value* Length = Caller->getArg(2);
                if (!Retain)
                {
                    Length = llvm::ConstantInt::get(Size, 0);
                }
                Builder.CreateMemCpy(Caller->getArg(0), llvm::Align(1), Caller->getArg(1), llvm::Align(1), Length);
                Builder.CreateRet(Caller->getArg(0));
                BackendOutputPaths Paths;
                Paths.ObjectFilePath = Temp.path() / (std::to_string(Retain) + std::to_string(Conflict) + ".obj");
                const auto Emitted = (*Backend)->emitAotObjectFile(Module, Paths);
                if (Retain && Conflict)
                {
                    ASSERT_FALSE(Emitted);
                    ink::test::expectDiagnostic(Emitted.error(), core::DiagnosticKind::CodeGenProgramLinkConflict);
                    std::error_code Ec;
                    EXPECT_FALSE(std::filesystem::exists(Paths.ObjectFilePath, Ec));
                }
                else
                {
                    ASSERT_TRUE(Emitted);
                    EXPECT_EQ(Emitted->RequiredCompilerSupport.size(), Retain ? 1U : 0U);
                }
            }
        }
    }

    // Verify SSE requirements, triple agreement and retained IR declarations with concrete target helper contracts.
    TEST(CodeGenBackendTest, UnsupportedFloatPrecisionCpuDiagnosticAndCompilerSupportRefs)
    {
        // i686 with -sse,-sse2 cannot satisfy strict IEEE-754 single-rounding without soft-float -> INK-G0001.
        {
            toolchain::driver::TargetSpecInput SpecIn;
            SpecIn.Triple = "i686-pc-windows-msvc";
            SpecIn.MachineFeatures = {"-sse", "-sse2"};
            const auto Resolved = toolchain::driver::TargetSpecResolver::resolve(SpecIn);
            ASSERT_TRUE(Resolved.has_value());

            BackendOptions Opts;
            Opts.Target = Resolved->Target;
            Opts.NormalizedTriple = Resolved->NormalizedTriple;

            const auto Created = BackendEmitter::create(Opts);
            ASSERT_FALSE(Created.has_value());
            ink::test::expectDiagnostic(Created.error(), core::DiagnosticKind::CodeGenTargetInitFailed);
        }

        // A semantic target cannot be paired with an incompatible machine triple.
        {
            const auto HostSpec = toolchain::driver::TargetSpecResolver::resolve(toolchain::driver::TargetSpecInput{});
            ASSERT_TRUE(HostSpec.has_value());
            BackendOptions Opts;
            Opts.Target = HostSpec->Target;
            Opts.NormalizedTriple = HostSpec->Target.arch() == target::TargetArch::X86 ? "x86_64-pc-windows-msvc" : "i686-pc-windows-msvc";

            const auto Created = BackendEmitter::create(Opts);
            ASSERT_FALSE(Created.has_value());
            ink::test::expectDiagnostic(Created.error(), core::DiagnosticKind::CodeGenTargetInitFailed);
        }

        // Real retained helper call ("memcpy") is collected in RequiredCompilerSupport while unused or explicit FFI ('\01') declarations are ignored.
        {
            const auto HostSpec = toolchain::driver::TargetSpecResolver::resolve(toolchain::driver::TargetSpecInput{});
            ASSERT_TRUE(HostSpec.has_value());
            BackendOptions Opts;
            Opts.Target = HostSpec->Target;
            Opts.NormalizedTriple = HostSpec->NormalizedTriple;

            const auto Backend = BackendEmitter::create(Opts);
            ASSERT_TRUE(Backend.has_value());

            llvm::LLVMContext Ctx;
            llvm::Module Mod("helper_test", Ctx);
            (*Backend)->configureModule(Mod);

            llvm::Type* PtrTy = llvm::PointerType::getUnqual(Ctx);
            llvm::Type* I64Ty = Mod.getDataLayout().getIntPtrType(Ctx);
            llvm::FunctionType* MemcpyTy = llvm::FunctionType::get(PtrTy, {PtrTy, PtrTy, I64Ty}, false);
            llvm::Function* UsedMemcpy = llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "memcpy", &Mod);
            static_cast<void>(llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "memmove", &Mod)); // Unused!
            llvm::Function* ExplicitFfi = llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "\x01memset", &Mod);

            llvm::Function* Caller = llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "caller", &Mod);
            llvm::BasicBlock* BB = llvm::BasicBlock::Create(Ctx, "entry", Caller);
            // The incomplete function has no terminator. The library must reject it before code generation.
            INK_ASSERT_ICE(static_cast<void>((*Backend)->runMiddleEndOptimizations(Mod)), CodeGenMiddleEndOptFailed, ::testing::HasSubstr("does not have terminator"));
            core::DiagnosticEngine Diagnostics;
            INK_ASSERT_ICE(static_cast<void>((*Backend)->runMiddleEndOptimizations(Mod, &Diagnostics)), CodeGenMiddleEndOptFailed, ::testing::HasSubstr("does not have terminator"));
            llvm::IRBuilder<> Builder(BB);
            Builder.CreateCall(ExplicitFfi, {Caller->getArg(0), Caller->getArg(1), Caller->getArg(2)});
            llvm::Value* Res = Builder.CreateCall(UsedMemcpy, {Caller->getArg(0), Caller->getArg(1), Caller->getArg(2)});
            Builder.CreateRet(Res);

            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            BackendOutputPaths Paths;
            Paths.ObjectFilePath = Temp.path() / "helpers.obj";
            Paths.AsmPath = Temp.path() / "helpers.s";
            const auto Emitted = (*Backend)->emitAotObjectFile(Mod, Paths);
            ASSERT_TRUE(Emitted);
            const auto& Refs = Emitted->RequiredCompilerSupport;
            ASSERT_EQ(Refs.size(), 1U);
            EXPECT_EQ(Refs[0].HelperName, Opts.Target.decorateExternalSymbol("memcpy", target::CallingConvention::DefaultC, true));
            EXPECT_FALSE(Refs[0].PhysicalContract.empty());
            EXPECT_EQ(Refs, Emitted->AssemblyCompilerSupport);

            BackendOutputPaths Invalid;
            Invalid.LlvmIrPath = Temp.path();
            const auto Failed = (*Backend)->emitAotObjectFile(Mod, Invalid);
            ASSERT_FALSE(Failed);
            ink::test::expectDiagnostic(Failed.error(), core::DiagnosticKind::CodeGenArtifactWriteFailed);

            Opts.NativeProviders.push_back({"memcpy", target::NativeProviderKind::Static, "crt"});
            const auto Unsupported = BackendEmitter::create(Opts);
            ASSERT_FALSE(Unsupported);
            ink::test::expectDiagnostic(Unsupported.error(), core::DiagnosticKind::CodeGenTargetInitFailed);
        }
    }
} // namespace ink::codegen::test
