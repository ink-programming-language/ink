#include "ink/codegen/backend_emitter.h"

#include "compiler_support_tracker.h"
#include "local_name_allocator.h"
#include "target_checks.h"
#include "ink/codegen/abi_lowering.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/hir/target_helpers.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/sema_session.h"

#include <llvm/Analysis/CGSCCPassManager.h>
#include <llvm/Analysis/LoopAnalysisManager.h>
#include <llvm/Analysis/TargetLibraryInfo.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/RuntimeLibcalls.h>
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

#include <algorithm>
#include <array>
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

        // LLVM 22 has no complete FunctionType for most scalar libcalls. Match
        // their abstract operation with the fixed C contract rather than
        // treating a recognized spelling as sufficient evidence of its ABI.
        bool matchesHelperOperation(llvm::RTLIB::Libcall Op, const hir::TargetHelperEntry& Entry)
        {
            using enum hir::NativeScalar;
            const auto Matches = [&](hir::NativeScalar Result, std::array<hir::NativeScalar, hir::NativeSignature::MaxParams> Params)
            {
                return !Entry.Signature.IsData && Result == Entry.Signature.Result && Params == Entry.Signature.Params;
            };
            switch (Op)
            {
            case llvm::RTLIB::MEMCPY:
            case llvm::RTLIB::MEMMOVE:
                return Matches(Pointer, {Pointer, Pointer, USize});
            case llvm::RTLIB::MEMSET:
                return Matches(Pointer, {Pointer, I32, USize});
            case llvm::RTLIB::BZERO:
                return Matches(Void, {Pointer, USize});
            case llvm::RTLIB::SDIV_I64:
            case llvm::RTLIB::SREM_I64:
            case llvm::RTLIB::MUL_I64:
                return Matches(I64, {I64, I64});
            case llvm::RTLIB::UDIV_I64:
            case llvm::RTLIB::UREM_I64:
                return Matches(U64, {U64, U64});
            case llvm::RTLIB::SHL_I64:
            case llvm::RTLIB::SRA_I64:
                return Matches(I64, {I64, I32});
            case llvm::RTLIB::SRL_I64:
                return Matches(U64, {U64, I32});
            case llvm::RTLIB::ADD_F32:
            case llvm::RTLIB::SUB_F32:
            case llvm::RTLIB::MUL_F32:
            case llvm::RTLIB::DIV_F32:
                return Matches(F32, {F32, F32});
            case llvm::RTLIB::ADD_F64:
            case llvm::RTLIB::SUB_F64:
            case llvm::RTLIB::MUL_F64:
            case llvm::RTLIB::DIV_F64:
                return Matches(F64, {F64, F64});
            case llvm::RTLIB::OEQ_F32:
            case llvm::RTLIB::UNE_F32:
            case llvm::RTLIB::OLT_F32:
            case llvm::RTLIB::OLE_F32:
            case llvm::RTLIB::OGT_F32:
            case llvm::RTLIB::OGE_F32:
            case llvm::RTLIB::UO_F32:
                return Matches(I32, {F32, F32});
            case llvm::RTLIB::OEQ_F64:
            case llvm::RTLIB::UNE_F64:
            case llvm::RTLIB::OLT_F64:
            case llvm::RTLIB::OLE_F64:
            case llvm::RTLIB::OGT_F64:
            case llvm::RTLIB::OGE_F64:
            case llvm::RTLIB::UO_F64:
                return Matches(I32, {F64, F64});
            case llvm::RTLIB::FPEXT_F32_F64:
                return Matches(F64, {F32});
            case llvm::RTLIB::FPROUND_F64_F32:
                return Matches(F32, {F64});
            case llvm::RTLIB::SINTTOFP_I32_F32:
                return Matches(F32, {I32});
            case llvm::RTLIB::UINTTOFP_I32_F32:
                return Matches(F32, {U32});
            case llvm::RTLIB::SINTTOFP_I32_F64:
                return Matches(F64, {I32});
            case llvm::RTLIB::UINTTOFP_I32_F64:
                return Matches(F64, {U32});
            case llvm::RTLIB::SINTTOFP_I64_F32:
                return Matches(F32, {I64});
            case llvm::RTLIB::UINTTOFP_I64_F32:
                return Matches(F32, {U64});
            case llvm::RTLIB::SINTTOFP_I64_F64:
                return Matches(F64, {I64});
            case llvm::RTLIB::UINTTOFP_I64_F64:
                return Matches(F64, {U64});
            case llvm::RTLIB::FPTOSINT_F32_I32:
                return Matches(I32, {F32});
            case llvm::RTLIB::FPTOUINT_F32_I32:
                return Matches(U32, {F32});
            case llvm::RTLIB::FPTOSINT_F64_I32:
                return Matches(I32, {F64});
            case llvm::RTLIB::FPTOUINT_F64_I32:
                return Matches(U32, {F64});
            case llvm::RTLIB::FPTOSINT_F32_I64:
                return Matches(I64, {F32});
            case llvm::RTLIB::FPTOUINT_F32_I64:
                return Matches(U64, {F32});
            case llvm::RTLIB::FPTOSINT_F64_I64:
                return Matches(I64, {F64});
            case llvm::RTLIB::FPTOUINT_F64_I64:
                return Matches(U64, {F64});
            case llvm::RTLIB::ATOMIC_LOAD:
            case llvm::RTLIB::ATOMIC_STORE:
                return Matches(Void, {USize, Pointer, Pointer, I32});
            case llvm::RTLIB::ATOMIC_LOAD_1:
                return Matches(U8, {Pointer, I32});
            case llvm::RTLIB::ATOMIC_LOAD_2:
                return Matches(U16, {Pointer, I32});
            case llvm::RTLIB::ATOMIC_LOAD_4:
                return Matches(U32, {Pointer, I32});
            case llvm::RTLIB::ATOMIC_LOAD_8:
                return Matches(U64, {Pointer, I32});
            case llvm::RTLIB::ATOMIC_STORE_1:
                return Matches(Void, {Pointer, U8, I32});
            case llvm::RTLIB::ATOMIC_STORE_2:
                return Matches(Void, {Pointer, U16, I32});
            case llvm::RTLIB::ATOMIC_STORE_4:
                return Matches(Void, {Pointer, U32, I32});
            case llvm::RTLIB::ATOMIC_STORE_8:
                return Matches(Void, {Pointer, U64, I32});
            case llvm::RTLIB::ATOMIC_EXCHANGE:
                return Matches(Void, {USize, Pointer, Pointer, Pointer, I32});
            case llvm::RTLIB::ATOMIC_EXCHANGE_1:
            case llvm::RTLIB::ATOMIC_FETCH_ADD_1:
            case llvm::RTLIB::ATOMIC_FETCH_SUB_1:
            case llvm::RTLIB::ATOMIC_FETCH_AND_1:
            case llvm::RTLIB::ATOMIC_FETCH_OR_1:
            case llvm::RTLIB::ATOMIC_FETCH_XOR_1:
                return Matches(U8, {Pointer, U8, I32});
            case llvm::RTLIB::ATOMIC_EXCHANGE_2:
            case llvm::RTLIB::ATOMIC_FETCH_ADD_2:
            case llvm::RTLIB::ATOMIC_FETCH_SUB_2:
            case llvm::RTLIB::ATOMIC_FETCH_AND_2:
            case llvm::RTLIB::ATOMIC_FETCH_OR_2:
            case llvm::RTLIB::ATOMIC_FETCH_XOR_2:
                return Matches(U16, {Pointer, U16, I32});
            case llvm::RTLIB::ATOMIC_EXCHANGE_4:
            case llvm::RTLIB::ATOMIC_FETCH_ADD_4:
            case llvm::RTLIB::ATOMIC_FETCH_SUB_4:
            case llvm::RTLIB::ATOMIC_FETCH_AND_4:
            case llvm::RTLIB::ATOMIC_FETCH_OR_4:
            case llvm::RTLIB::ATOMIC_FETCH_XOR_4:
                return Matches(U32, {Pointer, U32, I32});
            case llvm::RTLIB::ATOMIC_EXCHANGE_8:
            case llvm::RTLIB::ATOMIC_FETCH_ADD_8:
            case llvm::RTLIB::ATOMIC_FETCH_SUB_8:
            case llvm::RTLIB::ATOMIC_FETCH_AND_8:
            case llvm::RTLIB::ATOMIC_FETCH_OR_8:
            case llvm::RTLIB::ATOMIC_FETCH_XOR_8:
                return Matches(U64, {Pointer, U64, I32});
            case llvm::RTLIB::ATOMIC_COMPARE_EXCHANGE:
                return Matches(Bool, {USize, Pointer, Pointer, Pointer, I32, I32});
            case llvm::RTLIB::ATOMIC_COMPARE_EXCHANGE_1:
                return Matches(Bool, {Pointer, Pointer, U8, I32, I32});
            case llvm::RTLIB::ATOMIC_COMPARE_EXCHANGE_2:
                return Matches(Bool, {Pointer, Pointer, U16, I32, I32});
            case llvm::RTLIB::ATOMIC_COMPARE_EXCHANGE_4:
                return Matches(Bool, {Pointer, Pointer, U32, I32, I32});
            case llvm::RTLIB::ATOMIC_COMPARE_EXCHANGE_8:
                return Matches(Bool, {Pointer, Pointer, U64, I32, I32});
            case llvm::RTLIB::SECURITY_CHECK_COOKIE:
                return Matches(Void, {USize});
            case llvm::RTLIB::STACK_PROBE:
                return Entry.UsesCustomRegisterAbi && Matches(Void, {});
            default:
                return false;
            }
        }

        bool matchesTargetHelper(const llvm::Module& Module, const llvm::RTLIB::RuntimeLibcallsInfo& Calls, const llvm::TargetLibraryInfo& Library, const hir::TargetHelperEntry& Entry)
        {
            const auto& Triple = Module.getTargetTriple();
            const auto Name = Entry.SymbolName;
            const auto Convention = AbiLowering::toLlvmCallingConv(Entry.Signature.Abi);
            // MSVC's floating point marker and register shifts are emitted
            // directly by the target and have no corresponding RTLIB function.
            if (Entry.Signature.IsData)
            {
                return Triple.isOSWindows() && Name == hir::MsvcFloatUsedSymbol && Entry.Signature.Result == hir::NativeScalar::I32;
            }
            if (Entry.UsesCustomRegisterAbi && Entry.Category == hir::TargetHelperCategory::IntegerArith)
            {
                INK_RETURN_IF(!Triple.isOSWindows() || !Triple.isX86_32(), false);
                INK_RETURN_IF(Name == "_allshl", matchesHelperOperation(llvm::RTLIB::SHL_I64, Entry));
                INK_RETURN_IF(Name == "_allshr", matchesHelperOperation(llvm::RTLIB::SRA_I64, Entry));
                return Name == "_aullshr" && matchesHelperOperation(llvm::RTLIB::SRL_I64, Entry);
            }

            const auto Selected = Calls.getSupportedLibcallImpl(Name);
            // Explicit string comparisons and IR simplifications use libc
            // prototypes even if the instruction selector has no such libcall.
            llvm::LibFunc Function;
            if (Selected == llvm::RTLIB::Unsupported && Entry.Category == hir::TargetHelperCategory::MemoryOp && Library.getLibFunc(Name, Function))
            {
                const auto* Type = AbiLowering::nativeFunctionType(Module.getContext(), Entry.Signature, Module.getDataLayout().getPointerSizeInBits());
                return Convention == llvm::CallingConv::C && Library.isValidProtoForLibFunc(*Type, Function, Module);
            }
            for (const auto Impl : llvm::RTLIB::RuntimeLibcallsInfo::lookupLibcallImplName(Name))
            {
                const auto Op = llvm::RTLIB::RuntimeLibcallsInfo::getLibcallFromImpl(Impl);
                // Some targets expand i64, soft-float, or atomic operations natively. Keep the software contracts
                // checked even when they are inactive for instruction selection.
                if (Selected != Impl && !(Selected == llvm::RTLIB::Unsupported && (Entry.Category == hir::TargetHelperCategory::IntegerArith || Entry.Category == hir::TargetHelperCategory::SoftwareFloat || Entry.Category == hir::TargetHelperCategory::Atomic || Op == llvm::RTLIB::BZERO)))
                {
                    continue;
                }
                // X86 lowering overrides the cookie's convention after the
                // generic RTLIB lookup. Only the 32-bit target decorates it.
                const auto Expected = Op == llvm::RTLIB::SECURITY_CHECK_COOKIE && Triple.isX86_32() ? llvm::CallingConv::X86_FastCall : Calls.getLibcallImplCallingConv(Impl);
                INK_RETURN_IF(Convention == Expected && matchesHelperOperation(Op, Entry), true);
            }
            return false;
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

    std::expected<std::unique_ptr<BackendEmitter>, core::Diagnostic> BackendEmitter::create(const BackendOptions& Options, const PackageSymbols* Symbols)
    {
        initializeAllLlvmTargetsOnce();

        BackendOptions Effective = Options;
        const auto InitFailed = [&](std::string Reason)
        {
            return targetInitDiagnostic(Effective.NormalizedTriple, std::move(Reason));
        };
        INK_RETURN_UNEXPECTED_IF(!llvm_target::matchesTargetTriple(Effective.Target, Effective.NormalizedTriple), InitFailed("target metadata mismatch"));
        const llvm::Triple Triple(llvm::Triple::normalize(Effective.NormalizedTriple));
        if (!Effective.NativeProviders.empty())
        {
            // A binding selects an existing import. A standalone LLVM module has
            // no declaration identities against which it could be validated.
            INK_RETURN_UNEXPECTED_IF(!Triple.isOSBinFormatCOFF() || !Symbols || !Symbols->isSealedForSession() || Symbols->Session.target() != Effective.Target, InitFailed("native provider bindings require a sealed COFF package"));
            auto& Providers = Effective.NativeProviders;
            std::ranges::sort(Providers, {}, &inkmeta::NativeProviderBinding::SymbolName);
            Providers.erase(std::unique(Providers.begin(), Providers.end()), Providers.end());
            const auto& Imports = Symbols->Output.ExplicitSymbols;
            for (std::size_t I = 0U; I < Providers.size(); ++I)
            {
                const auto& Provider = Providers[I];
                const auto It = std::ranges::find(Imports, Provider.SymbolName, &sema::ExplicitLinkSymbol::Name);
                INK_RETURN_UNEXPECTED_IF(It == Imports.end() || It->IsExport || Provider.LibraryName.empty() || target::nativeProviderKindName(Provider.ProviderKind).empty(), InitFailed("invalid provider for native import '" + Provider.SymbolName + "'"));
                INK_RETURN_UNEXPECTED_IF(I != 0U && Providers[I - 1U].SymbolName == Provider.SymbolName, InitFailed("conflicting providers for native import '" + Provider.SymbolName + "'"));
            }
        }
        if (Effective.RelocModel == RelocModelKind::Default)
        {
            const RelocModelKind Resolved = resolveDefaultRelocModel(Effective.RelocModel, Effective.Target);
            if (Resolved == RelocModelKind::PIC)
            {
                Effective.RelocModel = Resolved;
            }
        }
        const bool UnsupportedOptions = debugInfoLevelName(Effective.DebugInfo).empty() || codeGenOptLevelName(Effective.OptLevel).empty() || !supportsModels(Triple, Effective.CodeModel, Effective.RelocModel);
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
        // Emit per-function and per-data COMDAT/subsections so link-time GC (/OPT:REF, --gc-sections) can discard unused stdlib definitions.
        TargetOpts.FunctionSections = true;
        TargetOpts.DataSections = true;
        if (Effective.Target.arch() == target::TargetArch::RiscV32 || Effective.Target.arch() == target::TargetArch::RiscV64)
        {
            const std::string_view RiscVAbi = Effective.Target.riscvAbiName();
            if (!RiscVAbi.empty())
            {
                TargetOpts.MCOptions.ABIName = std::string(RiscVAbi);
            }
        }

        std::unique_ptr<llvm::TargetMachine> Machine(TargetInfo->createTargetMachine(Triple, EffectiveCpu, FeatureString, TargetOpts, mapRelocModel(Effective.RelocModel), mapCodeModel(Effective.CodeModel), mapCodeGenOptLevel(Effective.OptLevel)));
        INK_RETURN_UNEXPECTED_IF(!Machine, InitFailed("LLVM failed to create TargetMachine"));
        const bool ChangedModel = (Effective.CodeModel != CodeModelKind::Default && Effective.CodeModel != effectiveModel(Machine->getCodeModel())) || (Effective.RelocModel != RelocModelKind::Default && Effective.RelocModel != effectiveModel(Machine->getRelocationModel()));
        INK_RETURN_UNEXPECTED_IF(ChangedModel, InitFailed("LLVM changed an explicitly requested code or relocation model"));
        const auto Layout = Machine->createDataLayout();
        llvm::LLVMContext CheckCtx;
        INK_RETURN_UNEXPECTED_IF(!matchesTargetLayout(Effective.Target, Layout, CheckCtx), InitFailed("LLVM data layout disagrees with the semantic target"));
        const auto& MachineOptions = Machine->Options;
        const llvm::RTLIB::RuntimeLibcallsInfo Calls(Triple, MachineOptions.ExceptionModel, MachineOptions.FloatABIType, MachineOptions.EABIVersion, MachineOptions.MCOptions.getABIName(), MachineOptions.VecLib);
        llvm::Module CheckModule("target-check", CheckCtx);
        CheckModule.setTargetTriple(Triple);
        CheckModule.setDataLayout(Layout);
        const llvm::TargetLibraryInfoImpl LibraryInfo(Triple, MachineOptions.VecLib);
        const llvm::TargetLibraryInfo Library(LibraryInfo);
        for (const auto& Entry : hir::TargetHelperTable::entriesForTarget(Effective.Target))
        {
            INK_RETURN_UNEXPECTED_IF(!matchesTargetHelper(CheckModule, Calls, Library, Entry), InitFailed("target helper disagrees with LLVM runtime ABI for '" + std::string(Entry.SymbolName) + "'"));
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
        // Emit unwind tables (.pdata/.xdata on Win64/ARM64, .eh_frame on ELF/Mach-O) on defined functions even with nounwind
        // so stack backtraces, debuggers, and platform ABI stack unwinding work reliably.
        if (Mod.getUwtable() == llvm::UWTableKind::None)
        {
            Mod.setUwtable(llvm::UWTableKind::Default);
        }
        for (auto& Fn : Mod)
        {
            if (Fn.isDeclaration())
            {
                if (isAotLlvmLiteralName(Fn.getName()))
                {
                    Fn.addFnAttr(llvm::Attribute::NoBuiltin);
                }
            }
            else if (!Fn.hasUWTable())
            {
                Fn.setUWTableKind(llvm::UWTableKind::Default);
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

            llvm::PipelineTuningOptions Tuning;
            Tuning.SLPVectorization = (Options.OptLevel == CodeGenOptLevel::O2 || Options.OptLevel == CodeGenOptLevel::O3 || Options.OptLevel == CodeGenOptLevel::Os);

            llvm::PassBuilder PB(Machine.get(), Tuning);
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
        LocalNameAllocator::avoidPostOptCollisions(Mod, Options.Target, Symbols, Options.NativeProviders);

        BackendEmitResult Result;
        Result.BuildKey = buildKey();
        if (Paths.LlvmIrPath || Paths.CaptureLlvmIr)
        {
            Result.EmittedLlvmIr = printModuleIr(Mod);
        }
        llvm::SmallString<0> Bitcode;
        if (Paths.BitcodePath)
        {
            llvm::raw_svector_ostream BcOut(Bitcode);
            llvm::WriteBitcodeToFile(Mod, BcOut);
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
        if (Paths.BitcodePath)
        {
            INK_TRY(writeArtifact(*Paths.BitcodePath, Bitcode));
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
