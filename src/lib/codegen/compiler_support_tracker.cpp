#include "compiler_support_tracker.h"

#include "ink/codegen/abi_lowering.h"
#include "ink/core/support/symbol_format.h"
#include "ink/hir/target_helpers.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/CodeGen/MachineConstantPool.h>
#include <llvm/CodeGen/MachineFunction.h>
#include <llvm/CodeGen/MachineFunctionPass.h>
#include <llvm/CodeGen/Passes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Mangler.h>
#include <llvm/MC/MCContext.h>
#include <llvm/TargetParser/Triple.h>

namespace ink::codegen
{
    void SupportTracker::record(llvm::StringRef Name, const llvm::GlobalValue* Value)
    {
        if (!Error.empty() || Name.empty() || Name == "_GLOBAL_OFFSET_TABLE_")
        {
            return;
        }
        const bool Literal = isAotLlvmLiteralName(Name);
        const std::string_view Stripped = stripAotLlvmLiteralPrefix(Name);
        if (Value && (Literal || !Value->isDeclaration() || Stripped.starts_with(core::symbol::Prefix)))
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
            FinalName = Stripped;
        }
        else if (Value != nullptr)
        {
            llvm::Mangler Mangler;
            Mangler.getNameWithPrefix(FinalName, Value, false);
        }
        else
        {
            llvm::Mangler::getNameWithPrefix(FinalName, Stripped, Layout);
        }
        const std::string Symbol = FinalName.str().str();
        const auto Entry = hir::TargetHelperTable::findHelper(Target, Symbol);
        if (!Entry || (Value && (Entry->UsesCustomRegisterAbi || !AbiLowering::matchesNativeSignature(*Value, Entry->Signature, Layout.getPointerSizeInBits()))))
        {
            Conflict |= Entry.has_value();
            Error = "unrecognized helper or incompatible signature for " + Symbol;
            return;
        }
        if (const auto* Explicit = Module.getNamedValue(formatAotLlvmGlobalName(Symbol, true)); Explicit && (!Explicit->isDeclaration() || Entry->UsesCustomRegisterAbi || !AbiLowering::matchesNativeSignature(*Explicit, Entry->Signature, Layout.getPointerSizeInBits())))
        {
            Conflict = true;
            Error = "conflicting explicit declaration for helper " + Symbol;
            return;
        }
        inkmeta::CompilerSupportRef Ref;
        Ref.HelperName = Symbol;
        Ref.RequiredAbi = (Entry->Signature.Abi == hir::AbiKind::C && !Entry->UsesCustomRegisterAbi) ? inkmeta::CompilerSupportAbi::C : inkmeta::CompilerSupportAbi::TargetRuntime;
        Ref.PhysicalContract = hir::TargetHelperTable::encodeHelperPhysicalContract(Target, *Entry);
        Ref.LibraryName = std::string(hir::compilerSupportLibraryName(Entry->ProviderLibrary));
        if (const auto [It, Added] = Refs.emplace(Symbol, Ref); !Added && It->second != Ref)
        {
            Conflict = true;
            Error = "conflicting helper contracts for " + Symbol;
        }
    }

    void SupportTracker::recordInitializer(const llvm::Constant& Init)
    {
        llvm::SmallPtrSet<const llvm::Constant*, 32> Visited;
        recordInitializerImpl(Init, Visited);
    }

    void SupportTracker::recordInitializerImpl(const llvm::Constant& Init, llvm::SmallPtrSetImpl<const llvm::Constant*>& Visited)
    {
        if (!Visited.insert(&Init).second)
        {
            return;
        }
        if (const auto* Value = llvm::dyn_cast<llvm::GlobalValue>(&Init))
        {
            record(Value->getName(), Value);
            return;
        }
        for (const auto& Operand : Init.operands())
        {
            if (const auto* Nested = llvm::dyn_cast<llvm::Constant>(Operand))
            {
                recordInitializerImpl(*Nested, Visited);
            }
        }
    }

    namespace
    {
        bool containsFloatingPointTypeImpl(const llvm::Type* Ty, llvm::SmallPtrSetImpl<const llvm::Type*>& Visited)
        {
            if (Ty == nullptr || !Visited.insert(Ty).second)
            {
                return false;
            }
            if (Ty->isFloatingPointTy())
            {
                return true;
            }
            if (const auto* Vec = llvm::dyn_cast<llvm::VectorType>(Ty))
            {
                return containsFloatingPointTypeImpl(Vec->getElementType(), Visited);
            }
            if (const auto* Arr = llvm::dyn_cast<llvm::ArrayType>(Ty))
            {
                return containsFloatingPointTypeImpl(Arr->getElementType(), Visited);
            }
            if (const auto* Struct = llvm::dyn_cast<llvm::StructType>(Ty))
            {
                return llvm::any_of(Struct->elements(), [&](const llvm::Type* Elem)
                                    {
                                        return containsFloatingPointTypeImpl(Elem, Visited);
                                    });
            }
            return false;
        }

        bool containsFloatingPointType(const llvm::Type* Ty)
        {
            llvm::SmallPtrSet<const llvm::Type*, 16> Visited;
            return containsFloatingPointTypeImpl(Ty, Visited);
        }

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
                    if (const auto* Pool = Fn.getConstantPool())
                    {
                        for (const llvm::MachineConstantPoolEntry& Entry : Pool->getConstants())
                        {
                            if (!Entry.isMachineConstantPoolEntry() && Entry.Val.ConstVal != nullptr)
                            {
                                Tracker.recordInitializer(*Entry.Val.ConstVal);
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
                    // The MSVC data marker is emitted by the target printer at end of file on MSVC targets using floating point.
                    if (Context != nullptr && Mod.getTargetTriple().isWindowsMSVCEnvironment())
                    {
                        const auto Name = Tracker.Target.decorateExternalSymbol("_fltused", target::CallingConvention::DefaultC, false);
                        if (Context->lookupSymbol(Name) != nullptr)
                        {
                            for (const auto& Fn : Mod)
                            {
                                for (const auto& I : llvm::instructions(Fn))
                                {
                                    if (containsFloatingPointType(I.getType()) || llvm::any_of(I.operands(), [](const llvm::Use& Op)
                                                                                               {
                                                                                                   return containsFloatingPointType(Op->getType());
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
    } // namespace

    EmissionPipeline::EmissionPipeline(SupportTracker& Tracker)
        : Tracker(Tracker),
          FreePass(llvm::createFreeMachineFunctionPass())
    {
    }

    void EmissionPipeline::add(llvm::Pass* Pass)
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
} // namespace ink::codegen
