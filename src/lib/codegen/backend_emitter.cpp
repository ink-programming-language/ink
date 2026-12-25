#include "ink/codegen/backend_emitter.h"

#include "ink/llvm_target/triple.h"
#include "ink/codegen/abi_lowering.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/symbol_format.h"
#include "ink/hir/target_helpers.h"

#include <llvm/Analysis/CGSCCPassManager.h>
#include <llvm/Analysis/LoopAnalysisManager.h>
#include <llvm/CodeGen/MachineFunctionPass.h>
#include <llvm/CodeGen/MachineModuleInfo.h>
#include <llvm/CodeGen/Passes.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Mangler.h>
#include <llvm/MC/MCSymbol.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/IR/LegacyPassManager.h>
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

#include <algorithm>
#include <mutex>
#include <map>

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

        bool matchesTarget(const target::TargetContext& Target, const llvm::Triple& Triple)
        {
            if (Target.arch() == target::TargetArch::Unknown || Target.arch() != llvm_target::archFromTriple(Triple) || Target.os() != llvm_target::osFromTriple(Triple) || !Target.abiFlags().empty() || Target.cpu().empty())
            {
                return false;
            }
            const auto Env = Target.abiEnvironment();
            switch (Target.os())
            {
            case target::TargetOS::Windows:
                return Triple.getEnvironment() == llvm::Triple::GNU ? Env == "gnu" : Triple.isWindowsMSVCEnvironment() && Env == "msvc";
            case target::TargetOS::Linux:
                return Triple.getEnvironment() == llvm::Triple::Musl ? Env == "musl" : (Triple.getEnvironment() == llvm::Triple::GNU || Triple.getEnvironment() == llvm::Triple::UnknownEnvironment) && Env == "gnu";
            case target::TargetOS::MacOS:
            case target::TargetOS::None:
                return Env.empty();
            default:
                return false;
            }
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
        const llvm::Triple Triple(Effective.NormalizedTriple);
        if (!matchesTarget(Effective.Target, Triple) || !Effective.NativeProviders.empty())
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "target metadata mismatch or unsupported native provider bindings").build());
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

        if (Effective.RelocModel == RelocModelKind::Default && (Triple.isOSLinux() || Triple.isMacOSX()))
        {
            Effective.RelocModel = RelocModelKind::PIC;
        }
        std::unique_ptr<llvm::TargetMachine> Machine(TargetInfo->createTargetMachine(Triple, EffectiveCpu, FeatureString, TargetOpts, mapRelocModel(Effective.RelocModel), mapCodeModel(Effective.CodeModel), mapCodeGenOptLevel(Effective.OptLevel)));
        if (Machine == nullptr)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "LLVM failed to create TargetMachine").build());
        }

        if ((Options.CodeModel != CodeModelKind::Default && Options.CodeModel != effectiveModel(Machine->getCodeModel())) || (Options.RelocModel != RelocModelKind::Default && Options.RelocModel != effectiveModel(Machine->getRelocationModel())))
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Effective.NormalizedTriple, "LLVM changed an explicitly requested code or relocation model").build());
        }
        const auto Layout = Machine->createDataLayout();
        if (Layout.getPointerSizeInBits() != static_cast<unsigned>(Effective.Target.pointerWidth()) || Layout.isLittleEndian() != (Effective.Target.byteOrder() == target::ByteOrder::LittleEndian) || Layout.getPointerABIAlignment(0).value() != Effective.Target.pointerAlignment())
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

    std::expected<void, core::Diagnostic> BackendEmitter::runMiddleEndOptimizations(llvm::Module& Mod, core::DiagnosticEngine* DiagEngine) const
    {
        // A literal FFI import may be named memcpy without promising the C library semantics.
        // Preserve its identity through libcall simplification and instruction selection.
        for (auto& Fn : Mod)
        {
            if (Fn.getName().starts_with("\x01"))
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

        return {};
    }

    namespace
    {
        struct SupportTracker
        {
                const target::TargetContext& Target;
                const llvm::Module& Module;
                std::map<std::string, inkmeta::CompilerSupportRef> Refs;
                std::string Error;
                bool Conflict = false;

                void record(llvm::StringRef Name, const llvm::GlobalValue* Value = nullptr)
                {
                    if (!Error.empty() || Name.empty() || Name == "_GLOBAL_OFFSET_TABLE_")
                    {
                        return;
                    }
                    const bool Literal = Name.consume_front("\x01");
                    if (Value && (Literal || !Value->isDeclaration() || Name.starts_with(core::symbol::Prefix)))
                    {
                        return;
                    }
                    if (const auto* Function = llvm::dyn_cast_if_present<llvm::Function>(Value); Function && Function->isIntrinsic())
                    {
                        return;
                    }
                    const auto& Layout = Module.getDataLayout();
                    llvm::SmallString<128> FinalName;
                    if (Literal)
                    {
                        FinalName = Name;
                    }
                    else
                    {
                        llvm::Mangler::getNameWithPrefix(FinalName, Name, Layout);
                    }
                    const std::string Symbol = FinalName.str().str();
                    const auto Entry = hir::TargetHelperTable::findHelper(Target, Symbol);
                    if (!Entry || (Value && !AbiLowering::matchesNativeSignature(*Value, Entry->Signature, Layout.getPointerSizeInBits())))
                    {
                        Conflict |= Entry.has_value();
                        Error = "unrecognized helper or incompatible signature for " + Symbol;
                        return;
                    }
                    if (const auto* Explicit = Module.getNamedValue("\x01" + Symbol); Explicit && (!Explicit->isDeclaration() || !AbiLowering::matchesNativeSignature(*Explicit, Entry->Signature, Layout.getPointerSizeInBits())))
                    {
                        Conflict = true;
                        Error = "conflicting explicit declaration for helper " + Symbol;
                        return;
                    }
                    inkmeta::CompilerSupportRef Ref;
                    Ref.HelperName = Symbol;
                    Ref.RequiredAbi = inkmeta::CompilerSupportAbi::TargetRuntime;
                    Ref.PhysicalContract = hir::TargetHelperTable::encodeHelperPhysicalContract(Target, *Entry);
                    switch (Entry->ProviderLibrary)
                    {
                    case hir::CompilerSupportLibraryKind::CompilerBuiltins:
                        Ref.LibraryName = "compiler_builtins";
                        break;
                    case hir::CompilerSupportLibraryKind::LibAtomic:
                        Ref.LibraryName = "libatomic";
                        break;
                    case hir::CompilerSupportLibraryKind::CrtRuntime:
                        Ref.LibraryName = "crt";
                        break;
                    }
                    if (const auto [It, Added] = Refs.emplace(Symbol, Ref); !Added && It->second != Ref)
                    {
                        Conflict = true;
                        Error = "conflicting helper contracts for " + Symbol;
                    }
                }

                void recordInitializer(const llvm::Constant& Init)
                {
                    if (const auto* Value = llvm::dyn_cast<llvm::GlobalValue>(&Init))
                    {
                        record(Value->getName(), Value);
                        return;
                    }
                    for (const auto& Operand : Init.operands())
                    {
                        if (const auto* Nested = llvm::dyn_cast<llvm::Constant>(Operand))
                        {
                            recordInitializer(*Nested);
                        }
                    }
                }
        };

        class MachineSupportPass final : public llvm::MachineFunctionPass
        {
            public:
                explicit MachineSupportPass(SupportTracker& Tracker)
                    : llvm::MachineFunctionPass(ID),
                      Tracker(Tracker)
                {
                }

                void getAnalysisUsage(llvm::AnalysisUsage& Usage) const override
                {
                    Usage.setPreservesAll();
                    llvm::MachineFunctionPass::getAnalysisUsage(Usage);
                }

                bool runOnMachineFunction(llvm::MachineFunction& Fn) override
                {
                    Context = &Fn.getContext();
                    for (const auto& Block : Fn)
                    {
                        for (const auto& Instr : Block)
                        {
                            if (Instr.isDebugInstr())
                            {
                                continue;
                            }
                            for (const auto& Operand : Instr.operands())
                            {
                                if (Operand.isGlobal())
                                {
                                    Tracker.record(Operand.getGlobal()->getName(), Operand.getGlobal());
                                }
                                else if (Operand.isSymbol())
                                {
                                    Tracker.record(Operand.getSymbolName());
                                }
                            }
                        }
                    }
                    return false;
                }

                bool doFinalization(llvm::Module& Mod) override
                {
                    for (const auto& Global : Mod.globals())
                    {
                        if (Global.hasInitializer())
                        {
                            Tracker.recordInitializer(*Global.getInitializer());
                        }
                    }
                    // The MSVC data marker is inserted by the x86 printer at end of file, after the last machine instruction.
                    if (Context != nullptr && Mod.getTargetTriple().isWindowsMSVCEnvironment() && Mod.getTargetTriple().isX86())
                    {
                        const auto Name = Tracker.Target.decorateExternalSymbol("_fltused", target::CallingConvention::DefaultC, false);
                        if (Context->lookupSymbol(Name) != nullptr)
                        {
                            for (const auto& Fn : Mod)
                            {
                                for (const auto& I : llvm::instructions(Fn))
                                {
                                    if (I.getType()->isFloatingPointTy() || llvm::any_of(I.operands(), [](const llvm::Use& Op)
                                                                                         {
                                                                                             return Op->getType()->isFloatingPointTy();
                                                                                         }))
                                    {
                                        Tracker.record("_fltused");
                                        return false;
                                    }
                                }
                            }
                        }
                    }
                    return false;
                }

            private:
                inline static char ID = 0;
                const llvm::MCContext* Context = nullptr;
                SupportTracker& Tracker;
        };

        // LLVM 22's file pipeline ends with the target-specific printer and FreeMachineFunction.
        // Hold back the last function pass until this boundary is known, without relying on target-private pass IDs.
        class EmissionPipeline final : public llvm::legacy::PassManager
        {
            public:
                explicit EmissionPipeline(SupportTracker& Tracker)
                    : Tracker(Tracker)
                {
                }

                void add(llvm::Pass* Pass) override
                {
                    if (Pending)
                    {
                        if (Pass->getPassID() == FreePass->getPassID())
                        {
                            llvm::legacy::PassManager::add(new MachineSupportPass(Tracker));
                            Installed = true;
                        }
                        llvm::legacy::PassManager::add(Pending.release());
                    }
                    if (!Installed && Pass->getPassKind() == llvm::PT_Function)
                    {
                        Pending.reset(Pass);
                    }
                    else
                    {
                        llvm::legacy::PassManager::add(Pass);
                    }
                }

                bool Installed = false;

            private:
                SupportTracker& Tracker;
                std::unique_ptr<llvm::Pass> Pending;
                std::unique_ptr<llvm::Pass> FreePass{llvm::createFreeMachineFunctionPass()};
        };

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

    std::expected<BackendEmitResult, core::Diagnostic> BackendEmitter::emitAotObjectFile(llvm::Module& Mod, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine) const
    {
        configureModule(Mod);
        if (const auto Optimized = runMiddleEndOptimizations(Mod, DiagEngine); !Optimized)
        {
            return std::unexpected(Optimized.error());
        }

        BackendEmitResult Result;
        Result.BuildKey = buildKey();
        if (Paths.LlvmIrPath || Paths.CaptureLlvmIr)
        {
            Result.EmittedLlvmIr = printModuleIr(Mod);
        }
        const auto Emit = [&](llvm::CodeGenFileType Kind, llvm::SmallVectorImpl<char>& Bytes, std::vector<inkmeta::CompilerSupportRef>& Refs) -> std::expected<void, core::Diagnostic>
        {
            auto Unit = llvm::CloneModule(Mod);
            llvm::raw_svector_ostream Out(Bytes);
            SupportTracker Tracker{Options.Target, *Unit, {}, {}};
            EmissionPipeline Pipeline(Tracker);
            if (Machine->addPassesToEmitFile(Pipeline, Out, nullptr, Kind) || !Pipeline.Installed)
            {
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Options.NormalizedTriple, "target does not provide a supported emission pipeline").build());
            }
            Pipeline.run(*Unit);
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
        llvm::SmallString<0> Asm;
        llvm::SmallString<0> Object;
        if (Paths.AsmPath)
        {
            if (auto Status = Emit(llvm::CodeGenFileType::AssemblyFile, Asm, Result.AssemblyCompilerSupport); !Status)
            {
                return std::unexpected(Status.error());
            }
        }
        if (!Paths.ObjectFilePath.empty())
        {
            if (auto Status = Emit(llvm::CodeGenFileType::ObjectFile, Object, Result.RequiredCompilerSupport); !Status)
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
        if (Paths.AsmPath)
        {
            if (auto Status = writeArtifact(*Paths.AsmPath, Asm); !Status)
            {
                return std::unexpected(Status.error());
            }
        }
        if (!Paths.ObjectFilePath.empty())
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
