#include "ink/codegen/aot_program_init_synthesizer.h"

#include "local_name_allocator.h"
#include "ink/codegen/abi_lowering.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/symbol_format.h"
#include "ink/hir/target_helpers.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>

#include <string>
#include <string_view>

namespace ink::codegen
{
    namespace
    {
        constexpr std::string_view DefaultStartupEntryName = "__ink_run_all_init_hooks";
        constexpr std::uint32_t GlobalCtorPriority = 65535U;

        std::string startupLlvmName(std::string_view SymbolName)
        {
            const bool IsInternal = SymbolName.starts_with(core::symbol::Prefix);
            return formatAotLlvmGlobalName(SymbolName, !IsInternal);
        }

        llvm::Function* declareVoidThunk(llvm::Module& Mod, std::string_view SymbolName)
        {
            if (SymbolName.empty())
            {
                return nullptr;
            }
            auto* VoidTy = llvm::Type::getVoidTy(Mod.getContext());
            auto* FnTy = llvm::FunctionType::get(VoidTy, false);
            const std::string LlvmName = startupLlvmName(SymbolName);
            const llvm::StringRef Name(LlvmName);
            if (auto* Existing = Mod.getFunction(Name))
            {
                return Existing->getFunctionType() == FnTy ? Existing : nullptr;
            }
            if (Mod.getNamedValue(Name) != nullptr)
            {
                return nullptr;
            }
            auto* Fn = llvm::Function::Create(FnTy, llvm::GlobalValue::ExternalLinkage, Name, &Mod);
            Fn->addFnAttr(llvm::Attribute::NoUnwind);
            return Fn;
        }
    } // namespace

    AotProgramInitSynthesizer::AotProgramInitSynthesizer(core::DiagnosticEngine* Diagnostics) noexcept
        : Diagnostics(Diagnostics)
    {
    }

    std::expected<BackendEmitResult, core::Diagnostic> AotProgramInitSynthesizer::emitProgramInitObject(const sema::ProgramStartupPlan& Plan, const BackendOptions& Options, const BackendOutputPaths& Paths) const
    {
        INK_TRY_ASSIGN(auto Backend, BackendEmitter::create(Options));
        llvm::LLVMContext Context;
        llvm::Module Mod("ink.program.init", Context);
        Backend->configureModule(Mod);

        LocalNameAllocator LocalNames(Mod, Options.Target);
        const auto& RegEntry = hir::runtime::RegisterGlobalDtor;
        const std::string RegSymbol = Options.Target.decorateExternalSymbol(RegEntry.SymbolName, hir::toCallingConvention(RegEntry.Signature.Abi), true);
        LocalNames.reserveMachineSymbol(RegSymbol);

        const auto ReservePlanSym = [&](std::string_view Sym)
        {
            LocalNames.reserveLlvmName(Sym);
            if (!Sym.starts_with(core::symbol::Prefix))
            {
                LocalNames.reserveMachineSymbol(Sym);
            }
        };
        for (const auto& Exit : Plan.StaticExits)
        {
            ReservePlanSym(Exit.StorageSymbol);
            ReservePlanSym(Exit.DropSymbol);
        }
        for (const auto& Sym : Plan.NegativeInitHooks)
        {
            ReservePlanSym(Sym);
        }
        for (const auto& Sym : Plan.ModuleDynamicGlobalInits)
        {
            ReservePlanSym(Sym);
        }
        for (const auto& Sym : Plan.NonNegativeInitHooks)
        {
            ReservePlanSym(Sym);
        }

        const std::string EntryName = LocalNames.allocate(DefaultStartupEntryName);
        auto* VoidTy = llvm::Type::getVoidTy(Context);
        auto* PtrTy = llvm::PointerType::getUnqual(Context);
        auto* I8Ty = llvm::Type::getInt8Ty(Context);
        auto* I32Ty = llvm::Type::getInt32Ty(Context);
        auto* EntryFnTy = llvm::FunctionType::get(VoidTy, false);
        auto* EntryFn = llvm::Function::Create(EntryFnTy, llvm::GlobalValue::InternalLinkage, EntryName, &Mod);
        EntryFn->addFnAttr(llvm::Attribute::NoUnwind);

        llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Context, "entry", EntryFn));

        if (!Plan.StaticExits.empty())
        {
            const std::string RegLlvmName = formatAotLlvmGlobalName(RegSymbol, true);
            auto* RegFnTy = AbiLowering::nativeFunctionType(Context, RegEntry.Signature, Mod.getDataLayout().getPointerSizeInBits());
            auto* RegFn = llvm::Function::Create(RegFnTy, llvm::GlobalValue::ExternalLinkage, RegLlvmName, &Mod);
            RegFn->setCallingConv(AbiLowering::toLlvmCallingConv(RegEntry.Signature.Abi));
            RegFn->addFnAttr(llvm::Attribute::NoUnwind);

            auto* DropFnTy = llvm::FunctionType::get(VoidTy, {PtrTy}, false);
            for (const auto& Exit : Plan.StaticExits)
            {
                if (Exit.StorageSymbol.empty() || Exit.DropSymbol.empty())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Exit.StorageSymbol, "static exit entry is missing storage or destructor symbol"));
                }
                const std::string StorageLlvmName = startupLlvmName(Exit.StorageSymbol);
                const std::string DropLlvmName = startupLlvmName(Exit.DropSymbol);
                llvm::GlobalValue* StorageVal = Mod.getNamedValue(StorageLlvmName);
                if (!StorageVal)
                {
                    StorageVal = new llvm::GlobalVariable(Mod, I8Ty, false, llvm::GlobalValue::ExternalLinkage, nullptr, StorageLlvmName);
                }
                llvm::Function* DropFn = Mod.getFunction(DropLlvmName);
                if (!DropFn)
                {
                    if (Mod.getNamedValue(DropLlvmName) != nullptr)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Exit.DropSymbol, "static exit destructor symbol conflicts with non-function symbol"));
                    }
                    DropFn = llvm::Function::Create(DropFnTy, llvm::GlobalValue::ExternalLinkage, DropLlvmName, &Mod);
                    DropFn->addFnAttr(llvm::Attribute::NoUnwind);
                }
                else if (DropFn->getFunctionType() != DropFnTy)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Exit.DropSymbol, "static exit destructor symbol has incompatible signature"));
                }
                auto* Call = Builder.CreateCall(RegFn, {StorageVal, DropFn});
                Call->setCallingConv(RegFn->getCallingConv());
            }
        }

        const auto EmitCallSequence = [&](std::span<const std::string> Symbols) -> std::expected<void, core::Diagnostic>
        {
            for (const std::string& Sym : Symbols)
            {
                llvm::Function* Callee = declareVoidThunk(Mod, Sym);
                INK_RETURN_UNEXPECTED_IF(!Callee, core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Sym, "startup hook or initializer symbol is invalid or conflicts with another symbol"));
                Builder.CreateCall(Callee);
            }
            return {};
        };

        INK_TRY(EmitCallSequence(Plan.NegativeInitHooks));
        INK_TRY(EmitCallSequence(Plan.ModuleDynamicGlobalInits));
        INK_TRY(EmitCallSequence(Plan.NonNegativeInitHooks));
        Builder.CreateRetVoid();

        // Emit @llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32 65535, ptr @entry, ptr null }].
        auto* CtorElemTy = llvm::StructType::get(Context, {I32Ty, PtrTy, PtrTy});
        auto* CtorArrTy = llvm::ArrayType::get(CtorElemTy, 1U);
        auto* CtorEntry = llvm::ConstantStruct::get(CtorElemTy, {llvm::ConstantInt::get(I32Ty, GlobalCtorPriority), EntryFn, llvm::ConstantPointerNull::get(PtrTy)});
        new llvm::GlobalVariable(Mod, CtorArrTy, false, llvm::GlobalValue::AppendingLinkage, llvm::ConstantArray::get(CtorArrTy, {CtorEntry}), "llvm.global_ctors");

        // Emit @llvm.used = appending global [1 x ptr] [ptr @entry], section "llvm.metadata".
        auto* UsedArrTy = llvm::ArrayType::get(PtrTy, 1U);
        auto* UsedVar = new llvm::GlobalVariable(Mod, UsedArrTy, false, llvm::GlobalValue::AppendingLinkage, llvm::ConstantArray::get(UsedArrTy, {EntryFn}), "llvm.used");
        UsedVar->setSection("llvm.metadata");

        auto Result = Backend->emitAotObjectFile(Mod, Paths, Diagnostics, nullptr);
        if (!Result && Result.error().Kind == core::DiagnosticKind::CodeGenArtifactWriteFailed)
        {
            // The two diagnostics share Path and Description. Keep failures of auxiliary outputs distinct.
            const auto Object = core::pathToUtf8(Paths.ObjectFilePath).value_or("<path>");
            for (const auto& Arg : Result.error().Arguments)
            {
                const auto* Path = std::get_if<std::string>(&Arg.Value);
                if (Arg.Name == core::DiagnosticArgumentName::Path && Path && *Path == Object)
                {
                    Result.error().Kind = core::DiagnosticKind::CodeGenInitStubFailed;
                    break;
                }
            }
        }
        return Result;
    }
} // namespace ink::codegen
