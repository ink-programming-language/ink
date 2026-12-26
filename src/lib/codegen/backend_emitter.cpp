#include "ink/codegen/backend_emitter.h"

#include "compiler_support_tracker.h"
#include "target_checks.h"
#include "ink/codegen/abi_lowering.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/sema/session/sema_session.h"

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
            INK_RETURN_IF(codeModelKindName(Code).empty() || relocModelKindName(Reloc).empty(), false);
            INK_RETURN_IF(Reloc != RelocModelKind::Default && Reloc != RelocModelKind::Static && Reloc != RelocModelKind::PIC && !(Reloc == RelocModelKind::DynamicNoPIC && Triple.getArch() == llvm::Triple::x86 && Triple.isMacOSX()), false);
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

        core::Diagnostic targetInitDiagnostic(std::string_view Triple, std::string Reason)
        {
            return core::makeDiagnostic<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Triple, std::move(Reason));
        }

        core::Diagnostic invalidArtifactPath(std::errc)
        {
            return core::makeDiagnostic<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, "<path>", "cannot encode output path as UTF-8");
        }

        std::expected<void, core::Diagnostic> writeArtifact(const std::filesystem::path& Path, llvm::StringRef Bytes)
        {
            INK_TRY_ASSIGN(const auto Name, core::pathToUtf8(Path).transform_error(invalidArtifactPath));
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
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, Name, Ec.message()));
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
        const auto InitFailed = [&](std::string Reason)
        {
            return targetInitDiagnostic(Effective.NormalizedTriple, std::move(Reason));
        };
        INK_RETURN_UNEXPECTED_IF(!llvm_target::matchesTargetTriple(Effective.Target, Effective.NormalizedTriple) || !Effective.NativeProviders.empty(), InitFailed("target metadata mismatch or unsupported native provider bindings"));
        const llvm::Triple Triple(llvm::Triple::normalize(Effective.NormalizedTriple));
        if (Effective.RelocModel == RelocModelKind::Default && (Triple.isOSLinux() || Triple.isMacOSX()))
        {
            Effective.RelocModel = RelocModelKind::PIC;
        }
        const bool UnsupportedOptions = Effective.DebugInfo != DebugInfoLevel::None || codeGenOptLevelName(Effective.OptLevel).empty() || !supportsModels(Triple, Effective.CodeModel, Effective.RelocModel);
        INK_RETURN_UNEXPECTED_IF(UnsupportedOptions, InitFailed("unsupported debug level, optimization level or target model combination"));
        std::string LookupErr;
        const llvm::Target* TargetInfo = llvm::TargetRegistry::lookupTarget(Triple, LookupErr);
        INK_RETURN_UNEXPECTED_IF(!TargetInfo, InitFailed(LookupErr.empty() ? "target backend is not compiled into this Ink toolchain" : LookupErr));

        const std::string EffectiveCpu(Effective.Target.cpu());
        const auto Features = Effective.Target.machineFeatures();
        const std::string FeatureString = joinMachineFeatures(Features);

        // Validate CPU name and strict IEEE 754 floating-point capability (emit.md#浮点精度).
        std::unique_ptr<llvm::MCSubtargetInfo> Sti(TargetInfo->createMCSubtargetInfo(Triple, EffectiveCpu, FeatureString));
        INK_RETURN_UNEXPECTED_IF(!Sti, InitFailed("failed to create MCSubtargetInfo"));
        INK_RETURN_UNEXPECTED_IF(!Sti->isCPUStringValid(EffectiveCpu), InitFailed("unrecognized target CPU '" + EffectiveCpu + "'"));

        // On x86-32 / x86-64, strict IEEE 754 single-rounding f32/f64 requires SSE and SSE2 (x87 extended precision is forbidden).
        if (Triple.getArch() == llvm::Triple::x86 || Triple.getArch() == llvm::Triple::x86_64)
        {
            const bool LacksSse = !Sti->checkFeatures("+sse");
            const bool LacksSse2 = !Sti->checkFeatures("+sse2");
            INK_RETURN_UNEXPECTED_IF(LacksSse || LacksSse2, InitFailed("target CPU/features disable SSE/SSE2 required for strict IEEE-754 single-rounding f32/f64 arithmetic"));
        }

        llvm::TargetOptions TargetOpts;
        // Strict IEEE 754: disable FMA contraction at codegen level (emit.md#浮点精度).
        TargetOpts.AllowFPOpFusion = llvm::FPOpFusion::Strict;
        TargetOpts.NoTrappingFPMath = false;

        std::unique_ptr<llvm::TargetMachine> Machine(TargetInfo->createTargetMachine(Triple, EffectiveCpu, FeatureString, TargetOpts, mapRelocModel(Effective.RelocModel), mapCodeModel(Effective.CodeModel), mapCodeGenOptLevel(Effective.OptLevel)));
        INK_RETURN_UNEXPECTED_IF(!Machine, InitFailed("LLVM failed to create TargetMachine"));
        const bool ChangedModel = (Effective.CodeModel != CodeModelKind::Default && Effective.CodeModel != effectiveModel(Machine->getCodeModel())) || (Effective.RelocModel != RelocModelKind::Default && Effective.RelocModel != effectiveModel(Machine->getRelocationModel()));
        INK_RETURN_UNEXPECTED_IF(ChangedModel, InitFailed("LLVM changed an explicitly requested code or relocation model"));
        const auto Layout = Machine->createDataLayout();
        llvm::LLVMContext CheckCtx;
        INK_RETURN_UNEXPECTED_IF(!matchesTargetLayout(Effective.Target, Layout, CheckCtx), InitFailed("LLVM data layout disagrees with the semantic target"));
        return std::unique_ptr<BackendEmitter>(new BackendEmitter(std::move(Effective), std::move(Machine)));
    }

    const BackendOptions& BackendEmitter::options() const noexcept
    {
        return Options;
    }

    inkmeta::BackendBuildKey BackendEmitter::buildKey() const
    {
        inkmeta::BackendBuildKey Key;
        Key.CompilerVersion = Options.CompilerVersion.has_value() ? *Options.CompilerVersion : std::string(core::ConfigManager::defaultValue<core::ConfigKind::InkVersion>());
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

    std::expected<BackendEmitResult, core::Diagnostic> BackendEmitter::emitAotObjectFile(llvm::Module& Mod, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine, const PackageSymbols* Symbols) const
    {
        INK_RETURN_UNEXPECTED_IF(Symbols && !Symbols->isSealedForSession(), targetInitDiagnostic(Options.NormalizedTriple, "missing sealed semantic output or mismatched semantic session"));
        // A raw module may be unconfigured. Never silently retarget an already lowered module.
        const bool TargetMismatch = (Symbols && Symbols->Session.target() != Options.Target) || (!Mod.getTargetTriple().str().empty() && !llvm_target::matchesTargetTriple(Options.Target, Mod.getTargetTriple().str())) || (!Mod.getDataLayout().isDefault() && Mod.getDataLayout() != Machine->createDataLayout());
        INK_RETURN_UNEXPECTED_IF(TargetMismatch, targetInitDiagnostic(Options.NormalizedTriple, "input module or semantic session disagrees with the backend target"));
        configureModule(Mod);
        runMiddleEndOptimizations(Mod, DiagEngine);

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
            SupportTracker Tracker{Options.Target, Unit, {}, {}, Symbols, {}};
            EmissionPipeline Pipeline(Tracker);
            const bool PipelineUnavailable = Machine->addPassesToEmitFile(Pipeline, Out, nullptr, Kind) || !Pipeline.Installed;
            INK_RETURN_UNEXPECTED_IF(PipelineUnavailable, targetInitDiagnostic(Options.NormalizedTriple, "target does not provide a supported emission pipeline"));
            Pipeline.run(Unit);
            INK_RETURN_UNEXPECTED_IF(Tracker.Conflict, std::move(*Tracker.Conflict));
            INK_RETURN_UNEXPECTED_IF(!Tracker.Error.empty(), targetInitDiagnostic(Options.NormalizedTriple, Tracker.Error));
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
            INK_TRY(Emit(llvm::CodeGenFileType::AssemblyFile, WantObj, Asm, Result.AssemblyCompilerSupport));
        }
        if (WantObj)
        {
            INK_TRY(Emit(llvm::CodeGenFileType::ObjectFile, false, Object, Result.RequiredCompilerSupport));
        }
        if (Paths.LlvmIrPath)
        {
            INK_TRY(writeArtifact(*Paths.LlvmIrPath, Result.EmittedLlvmIr));
        }
        if (WantAsm)
        {
            INK_TRY(writeArtifact(*Paths.AsmPath, Asm));
        }
        if (WantObj)
        {
            INK_TRY(writeArtifact(Paths.ObjectFilePath, Object));
        }
        Result.Succeeded = true;
        return Result;
    }
} // namespace ink::codegen
