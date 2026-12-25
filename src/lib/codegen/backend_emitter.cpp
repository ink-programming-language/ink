#include "ink/codegen/backend_emitter.h"

#include "compiler_support_tracker.h"
#include "ink/codegen/abi_lowering.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/native_path.h"
#include "ink/llvm_target/triple.h"

#include <llvm/Analysis/CGSCCPassManager.h>
#include <llvm/Analysis/LoopAnalysisManager.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/MCSubtargetInfo.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/OptimizationLevel.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/CodeGen.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Triple.h>
#include <llvm/Transforms/Utils/Cloning.h>

#include <mutex>

namespace ink::codegen
{
    namespace
    {
        void initializeAllLlvmTargetsOnce()
        {
            static std::once_flag InitFlag;
            std::call_once(InitFlag, []()
                           {
                               llvm::InitializeAllTargetInfos();
                               llvm::InitializeAllTargets();
                               llvm::InitializeAllTargetMCs();
                               llvm::InitializeAllAsmPrinters();
                               llvm::InitializeAllAsmParsers();
                           });
        }

        std::optional<llvm::Reloc::Model> mapRelocModel(RelocModelKind Kind) noexcept
        {
            switch (Kind)
            {
            case RelocModelKind::Default:
                return std::nullopt;
#define INK_RELOC_MODEL(Name, Id, Spelling, Model) \
    case RelocModelKind::Name:                     \
        return llvm::Reloc::Model;
#include "ink/codegen/codegen_options.def"
#undef INK_RELOC_MODEL
            }
            return std::nullopt;
        }

        RelocModelKind effectiveModel(llvm::Reloc::Model Value) noexcept
        {
            switch (Value)
            {
#define INK_RELOC_MODEL(Name, Id, Spelling, Model) \
    case llvm::Reloc::Model:                       \
        return RelocModelKind::Name;
#include "ink/codegen/codegen_options.def"
#undef INK_RELOC_MODEL
            }
            return RelocModelKind::Default;
        }

        std::optional<llvm::CodeModel::Model> mapCodeModel(CodeModelKind Kind) noexcept
        {
            switch (Kind)
            {
            case CodeModelKind::Default:
                return std::nullopt;
#define INK_CODE_MODEL(Name, Id, Spelling, Model) \
    case CodeModelKind::Name:                     \
        return llvm::CodeModel::Model;
#include "ink/codegen/codegen_options.def"
#undef INK_CODE_MODEL
            }
            return std::nullopt;
        }

        CodeModelKind effectiveModel(llvm::CodeModel::Model Value) noexcept
        {
            switch (Value)
            {
#define INK_CODE_MODEL(Name, Id, Spelling, Model) \
    case llvm::CodeModel::Model:                  \
        return CodeModelKind::Name;
#include "ink/codegen/codegen_options.def"
#undef INK_CODE_MODEL
            }
            return CodeModelKind::Default;
        }

        llvm::CodeGenOptLevel mapCodeGenOptLevel(CodeGenOptLevel Level) noexcept
        {
            switch (Level)
            {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, LlvmLevel) \
    case CodeGenOptLevel::Name:                              \
        return llvm::CodeGenOptLevel::LlvmLevel;
#include "ink/codegen/codegen_options.def"
#undef INK_CODEGEN_OPT_LEVEL
            }
            return llvm::CodeGenOptLevel::None;
        }

        llvm::OptimizationLevel mapMiddleEndOptLevel(CodeGenOptLevel Level) noexcept
        {
            switch (Level)
            {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, LlvmLevel) \
    case CodeGenOptLevel::Name:                              \
        return llvm::OptimizationLevel::Name;
#include "ink/codegen/codegen_options.def"
#undef INK_CODEGEN_OPT_LEVEL
            }
            return llvm::OptimizationLevel::O0;
        }

        std::string joinMachineFeatures(std::span<const std::string> Features)
        {
            std::string Joined;
            for (std::size_t I = 0U; I < Features.size(); ++I)
            {
                if (I > 0U)
                {
                    Joined.push_back(',');
                }
                Joined.append(Features[I]);
            }
            return Joined;
        }

        // LLVM diagnoses some unsupported model combinations with a fatal error.
        bool supportsModels(const llvm::Triple& Triple, CodeModelKind Code, RelocModelKind Reloc)
        {
            if (codeModelKindName(Code).empty() || relocModelKindName(Reloc).empty())
            {
                return false;
            }
            if (Reloc != RelocModelKind::Default && Reloc != RelocModelKind::Static && Reloc != RelocModelKind::PIC && !(Reloc == RelocModelKind::DynamicNoPIC && Triple.getArch() == llvm::Triple::x86 && Triple.isMacOSX()))
            {
                return false;
            }
            switch (Code)
            {
            case CodeModelKind::Default:
            case CodeModelKind::Small:
                return true;
            case CodeModelKind::Tiny:
                return Triple.isAArch64() && Triple.isOSBinFormatELF();
            case CodeModelKind::Kernel:
                return Triple.getArch() == llvm::Triple::x86_64 && Reloc == RelocModelKind::Static;
            case CodeModelKind::Medium:
                return Triple.getArch() == llvm::Triple::x86_64 || Triple.isRISCV();
            case CodeModelKind::Large:
                return Triple.getArch() == llvm::Triple::x86_64 || Triple.isAArch64() || (Triple.getArch() == llvm::Triple::riscv64 && Reloc == RelocModelKind::Static);
            }
            return false;
        }

        std::expected<void, core::Diagnostic> writeArtifact(const std::filesystem::path& Path, llvm::StringRef Bytes)
        {
            const auto Utf8 = core::pathToUtf8(Path);
            if (!Utf8)
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, "<path>", "cannot encode output path as UTF-8").build());
            }
            const auto& Name = *Utf8;
            std::error_code Ec;
            if (Path.has_parent_path())
            {
                std::filesystem::create_directories(Path.parent_path(), Ec);
            }
            if (!Ec)
            {
                llvm::raw_fd_ostream Out(Name, Ec, llvm::sys::fs::OF_None);
                if (!Ec)
                {
                    Out << Bytes;
                    Out.close();
                    Ec = Out.error();
                    Out.clear_error();
                }
            }
            if (Ec)
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, Name, Ec.message()).build());
            }
            return {};
        }
    } // namespace

    BackendEmitter::BackendEmitter(BackendOptions Options, std::unique_ptr<llvm::TargetMachine> Machine)
        : Options(std::move(Options)),
          Machine(std::move(Machine))
    {
    }

    BackendEmitter::~BackendEmitter() = default;

    std::expected<std::unique_ptr<BackendEmitter>, core::Diagnostic> BackendEmitter::create(const BackendOptions& Options)
    {
        initializeAllLlvmTargetsOnce();

        BackendOptions Effective = Options;
        if (!llvm_target::matchesTargetTriple(Effective.Target, Effective.NormalizedTriple) || !Effective.NativeProviders.empty())
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "target metadata mismatch or unsupported native provider bindings").build());
        }
        const llvm::Triple Triple(llvm::Triple::normalize(Effective.NormalizedTriple));
        if (Effective.RelocModel == RelocModelKind::Default && (Triple.isOSLinux() || Triple.isMacOSX()))
        {
            Effective.RelocModel = RelocModelKind::PIC;
        }
        if (Effective.DebugInfo != DebugInfoLevel::None || codeGenOptLevelName(Effective.OptLevel).empty() || !supportsModels(Triple, Effective.CodeModel, Effective.RelocModel))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "unsupported debug level, optimization level or target model combination").build());
        }
        std::string LookupErr;
        const llvm::Target* TargetInfo = llvm::TargetRegistry::lookupTarget(Triple, LookupErr);
        if (TargetInfo == nullptr)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, LookupErr.empty() ? "target backend is not compiled into this Ink toolchain" : LookupErr).build());
        }

        const std::string EffectiveCpu(Effective.Target.cpu());
        const auto Features = Effective.Target.machineFeatures();
        const std::string FeatureString = joinMachineFeatures(Features);

        // Validate CPU name and strict IEEE 754 floating-point capability (emit.md#浮点精度).
        std::unique_ptr<llvm::MCSubtargetInfo> Sti(TargetInfo->createMCSubtargetInfo(Triple, EffectiveCpu, FeatureString));
        if (Sti == nullptr)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "failed to create MCSubtargetInfo").build());
        }
        if (!Sti->isCPUStringValid(EffectiveCpu))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "unrecognized target CPU '" + EffectiveCpu + "'").build());
        }

        // On x86-32 / x86-64, strict IEEE 754 single-rounding f32/f64 requires SSE and SSE2 (x87 extended precision is forbidden).
        if (Triple.getArch() == llvm::Triple::x86 || Triple.getArch() == llvm::Triple::x86_64)
        {
            const bool LacksSse = !Sti->checkFeatures("+sse");
            const bool LacksSse2 = !Sti->checkFeatures("+sse2");
            if (LacksSse || LacksSse2)
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "target CPU/features disable SSE/SSE2 required for strict IEEE-754 single-rounding f32/f64 arithmetic").build());
            }
        }

        llvm::TargetOptions TargetOpts;
        // Strict IEEE 754: disable FMA contraction at codegen level (emit.md#浮点精度).
        TargetOpts.AllowFPOpFusion = llvm::FPOpFusion::Strict;
        TargetOpts.NoTrappingFPMath = false;

        std::unique_ptr<llvm::TargetMachine> Machine(TargetInfo->createTargetMachine(Triple, EffectiveCpu, FeatureString, TargetOpts, mapRelocModel(Effective.RelocModel), mapCodeModel(Effective.CodeModel), mapCodeGenOptLevel(Effective.OptLevel)));
        if (Machine == nullptr)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "LLVM failed to create TargetMachine").build());
        }

        if ((Effective.CodeModel != CodeModelKind::Default && Effective.CodeModel != effectiveModel(Machine->getCodeModel())) || (Effective.RelocModel != RelocModelKind::Default && Effective.RelocModel != effectiveModel(Machine->getRelocationModel())))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "LLVM changed an explicitly requested code or relocation model").build());
        }
        const auto Layout = Machine->createDataLayout();
        llvm::LLVMContext CheckCtx;
        if (Layout.getPointerSizeInBits() != static_cast<unsigned>(Effective.Target.pointerWidth()) || Layout.isLittleEndian() != (Effective.Target.byteOrder() == target::ByteOrder::LittleEndian) || Layout.getPointerABIAlignment(0).value() != Effective.Target.pointerAlignment() || Layout.getABITypeAlign(llvm::Type::getInt64Ty(CheckCtx)).value() != Effective.Target.integerAlignment(64U) || Layout.getABITypeAlign(llvm::Type::getDoubleTy(CheckCtx)).value() != Effective.Target.floatAlignment(64U))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "LLVM data layout disagrees with the semantic target").build());
        }
        return std::unique_ptr<BackendEmitter>(new BackendEmitter(std::move(Effective), std::move(Machine)));
    }

    const BackendOptions& BackendEmitter::options() const noexcept
    {
        return Options;
    }

    inkmeta::BackendBuildKey BackendEmitter::buildKey() const
    {
        inkmeta::BackendBuildKey Key;
        Key.CompilerVersion = std::string(core::ConfigManager::defaultValue<core::ConfigKind::InkVersion>());
        Key.LlvmVersion = LLVM_VERSION_STRING;
        Key.TargetTriple = Options.NormalizedTriple;
        Key.Cpu = Machine->getTargetCPU().str();
        const auto Features = Options.Target.machineFeatures();
        Key.MachineFeatures.assign(Features.begin(), Features.end());
        Key.NativeProviders = Options.NativeProviders;
        Key.OptLevel = Options.OptLevel;
        Key.RelocModel = effectiveModel(Machine->getRelocationModel());
        Key.CodeModel = effectiveModel(Machine->getCodeModel());
        Key.DebugInfo = Options.DebugInfo;
        Key.DisableFmaContraction = true;
        return Key;
    }

    void BackendEmitter::configureModule(llvm::Module& Mod) const
    {
        Mod.setTargetTriple(Machine->getTargetTriple());
        Mod.setDataLayout(Machine->createDataLayout());
    }

    std::string BackendEmitter::printModuleIr(const llvm::Module& Mod)
    {
        std::string Buffer;
        llvm::raw_string_ostream Stream(Buffer);
        Mod.print(Stream, nullptr);
        return Buffer;
    }

    void BackendEmitter::runMiddleEndOptimizations(llvm::Module& Mod, core::DiagnosticEngine* DiagEngine) const
    {
        // A literal FFI import may be named memcpy without promising the C library semantics.
        // Preserve its identity through libcall simplification and instruction selection without penalizing exported definitions.
        for (auto& Fn : Mod)
        {
            if (Fn.isDeclaration() && isAotLlvmLiteralName(Fn.getName()))
            {
                Fn.addFnAttr(llvm::Attribute::NoBuiltin);
            }
        }
        const auto Verify = [&]()
        {
            std::string VerifyOut;
            llvm::raw_string_ostream VerifyStream(VerifyOut);
            if (llvm::verifyModule(Mod, &VerifyStream))
            {
                core::DiagnosticEngine Fallback;
                auto& Diagnostics = DiagEngine ? *DiagEngine : Fallback;
                Diagnostics.reportICE<core::DiagnosticKind::CodeGenMiddleEndOptFailed>({}, VerifyOut);
            }
        };
        Verify();

        if (Options.OptLevel != CodeGenOptLevel::O0)
        {
            llvm::LoopAnalysisManager LAM;
            llvm::FunctionAnalysisManager FAM;
            llvm::CGSCCAnalysisManager CGAM;
            llvm::ModuleAnalysisManager MAM;

            llvm::PassBuilder PB(Machine.get());
            PB.registerModuleAnalyses(MAM);
            PB.registerCGSCCAnalyses(CGAM);
            PB.registerFunctionAnalyses(FAM);
            PB.registerLoopAnalyses(LAM);
            PB.crossRegisterProxies(LAM, FAM, CGAM, MAM);

            llvm::ModulePassManager MPM = PB.buildPerModuleDefaultPipeline(mapMiddleEndOptLevel(Options.OptLevel));
            MPM.run(Mod, MAM);

            Verify();
        }
    }

    std::expected<BackendEmitResult, core::Diagnostic> BackendEmitter::emitAotObjectFile(llvm::Module& Mod, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine, bool RunMiddleEnd) const
    {
        configureModule(Mod);
        if (RunMiddleEnd)
        {
            runMiddleEndOptimizations(Mod, DiagEngine);
        }

        BackendEmitResult Result;
        Result.BuildKey = buildKey();
        if (Paths.LlvmIrPath || Paths.CaptureLlvmIr)
        {
            Result.EmittedLlvmIr = printModuleIr(Mod);
        }
        const auto Emit = [&](llvm::CodeGenFileType Kind, bool CloneBeforeEmit, llvm::SmallVectorImpl<char>& Bytes, std::vector<inkmeta::CompilerSupportRef>& Refs) -> std::expected<void, core::Diagnostic>
        {
            std::unique_ptr<llvm::Module> Cloned = CloneBeforeEmit ? llvm::CloneModule(Mod) : nullptr;
            llvm::Module& Unit = Cloned ? *Cloned : Mod;
            llvm::raw_svector_ostream Out(Bytes);
            SupportTracker Tracker{Options.Target, Unit, {}, {}};
            EmissionPipeline Pipeline(Tracker);
            if (Machine->addPassesToEmitFile(Pipeline, Out, nullptr, Kind) || !Pipeline.Installed)
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Options.NormalizedTriple, "target does not provide a supported emission pipeline").build());
            }
            Pipeline.run(Unit);
            if (!Tracker.Error.empty())
            {
                if (Tracker.Conflict)
                {
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Options.NormalizedTriple, Tracker.Error).build());
                }
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Options.NormalizedTriple, Tracker.Error).build());
            }
            for (auto& Item : Tracker.Refs)
            {
                Refs.push_back(std::move(Item.second));
            }
            return {};
        };
        const bool WantAsm = Paths.AsmPath.has_value();
        const bool WantObj = !Paths.ObjectFilePath.empty();
        llvm::SmallString<0> Asm;
        llvm::SmallString<0> Object;
        if (WantAsm)
        {
            if (auto Status = Emit(llvm::CodeGenFileType::AssemblyFile, WantObj, Asm, Result.AssemblyCompilerSupport); !Status)
            {
                return std::unexpected(Status.error());
            }
        }
        if (WantObj)
        {
            if (auto Status = Emit(llvm::CodeGenFileType::ObjectFile, false, Object, Result.RequiredCompilerSupport); !Status)
            {
                return std::unexpected(Status.error());
            }
        }
        if (Paths.LlvmIrPath)
        {
            if (auto Status = writeArtifact(*Paths.LlvmIrPath, Result.EmittedLlvmIr); !Status)
            {
                return std::unexpected(Status.error());
            }
        }
        if (WantAsm)
        {
            if (auto Status = writeArtifact(*Paths.AsmPath, Asm); !Status)
            {
                return std::unexpected(Status.error());
            }
        }
        if (WantObj)
        {
            if (auto Status = writeArtifact(Paths.ObjectFilePath, Object); !Status)
            {
                return std::unexpected(Status.error());
            }
        }
        Result.Succeeded = true;
        return Result;
    }
} // namespace ink::codegen
