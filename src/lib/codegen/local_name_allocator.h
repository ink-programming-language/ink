#ifndef INK_CODEGEN_LOCAL_NAME_ALLOCATOR_H
#define INK_CODEGEN_LOCAL_NAME_ALLOCATOR_H

#include "ink/codegen/abi_lowering.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/package_emitter.h"
#include "ink/hir/target_helpers.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/sema_session.h"
#include "ink/target/target_context.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/Mangler.h>
#include <llvm/IR/Module.h>

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace ink::codegen
{
    // Allocates deterministic object-local LLVM names with `.local.N` collision
    // avoidance against both LLVM global names and target-decorated machine symbol bytes.
    class LocalNameAllocator final
    {
        public:
            LocalNameAllocator(const llvm::Module& Mod, const target::TargetContext& Target)
                : Mod(Mod),
                  Target(Target)
            {
                reserveRuntimeAndTargetHelpers();
            }

            std::string machineNameForLlvmName(std::string_view LlvmName) const
            {
                llvm::SmallString<128> Out;
                llvm::Mangler::getNameWithPrefix(Out, llvm::StringRef(LlvmName.data(), LlvmName.size()), Mod.getDataLayout());
                return Out.str().str();
            }

            std::string machineNameForGlobalValue(const llvm::GlobalValue& Value) const
            {
                llvm::SmallString<128> Out;
                llvm::Mangler LlvmMangler;
                LlvmMangler.getNameWithPrefix(Out, &Value, false);
                return Out.str().str();
            }

            void reserveLlvmAndMachineName(std::string_view LlvmName, std::string_view MachineName)
            {
                if (!LlvmName.empty())
                {
                    ReservedLlvmNames.emplace(LlvmName);
                }
                if (!MachineName.empty())
                {
                    ReservedMachineNames.emplace(MachineName);
                }
            }

            void reserveLlvmName(std::string_view LlvmName)
            {
                if (!LlvmName.empty())
                {
                    ReservedLlvmNames.emplace(LlvmName);
                    ReservedMachineNames.emplace(machineNameForLlvmName(LlvmName));
                }
            }

            void reserveMachineSymbol(std::string_view MachineName)
            {
                if (!MachineName.empty())
                {
                    ReservedMachineNames.emplace(MachineName);
                    ReservedLlvmNames.emplace(formatAotLlvmGlobalName(MachineName, true));
                }
            }

            void reserveGlobalValue(const llvm::GlobalValue& Value)
            {
                if (!Value.getName().empty())
                {
                    reserveLlvmAndMachineName(Value.getName(), machineNameForGlobalValue(Value));
                }
            }

            void reservePackageContext(const sema::SemaCompileOutput& Output, std::span<const inkmeta::NativeProviderBinding> NativeImports)
            {
                for (const auto& Symbol : Output.ExplicitSymbols)
                {
                    reserveMachineSymbol(Symbol.Name);
                }
                if (Mod.getTargetTriple().isOSBinFormatCOFF())
                {
                    for (const auto& Provider : NativeImports)
                    {
                        if (Provider.ProviderKind == target::NativeProviderKind::Dylib)
                        {
                            reserveMachineSymbol("__imp_" + Provider.SymbolName);
                        }
                    }
                }
            }

            bool isAvailable(std::string_view CandidateLlvmName) const
            {
                if (CandidateLlvmName.empty())
                {
                    return false;
                }
                const std::string Candidate(CandidateLlvmName);
                if (ReservedLlvmNames.contains(Candidate))
                {
                    return false;
                }
                if (ReservedMachineNames.contains(machineNameForLlvmName(Candidate)))
                {
                    return false;
                }
                return Mod.getNamedValue(Candidate) == nullptr;
            }

            bool isAvailableIgnoringModuleLookup(std::string_view CandidateLlvmName) const
            {
                if (CandidateLlvmName.empty())
                {
                    return false;
                }
                const std::string Candidate(CandidateLlvmName);
                if (ReservedLlvmNames.contains(Candidate))
                {
                    return false;
                }
                return !ReservedMachineNames.contains(machineNameForLlvmName(Candidate));
            }

            std::string allocate(std::string_view CandidateLlvmName, bool CheckExistingModule = true)
            {
                const auto Available = [&](std::string_view Name)
                {
                    return CheckExistingModule ? isAvailable(Name) : isAvailableIgnoringModuleLookup(Name);
                };
                if (Available(CandidateLlvmName))
                {
                    std::string Chosen(CandidateLlvmName);
                    reserveLlvmName(Chosen);
                    return Chosen;
                }
                for (std::size_t Suffix = 1U;; ++Suffix)
                {
                    std::string Attempt(CandidateLlvmName);
                    Attempt.append(".local.");
                    Attempt.append(std::to_string(Suffix));
                    if (Available(Attempt))
                    {
                        reserveLlvmName(Attempt);
                        return Attempt;
                    }
                }
            }

            static void avoidPostOptCollisions(llvm::Module& Mod, const target::TargetContext& Target, const PackageSymbols* Symbols, std::span<const inkmeta::NativeProviderBinding> NativeImports)
            {
                LocalNameAllocator Allocator(Mod, Target);
                if (Symbols != nullptr)
                {
                    Allocator.reservePackageContext(Symbols->Output, NativeImports);
                }

                struct LocalEntry
                {
                        llvm::GlobalValue* Value = nullptr;
                        std::string Name;
                        bool IsFunction = false;
                        std::size_t Order = 0;
                };

                std::vector<LocalEntry> Locals;
                std::size_t Order = 0U;
                const auto Inspect = [&](llvm::GlobalValue& GV, bool IsFunction)
                {
                    const llvm::StringRef Name = GV.getName();
                    if (Name.empty() || Name.starts_with("llvm."))
                    {
                        return;
                    }
                    if (!GV.hasLocalLinkage())
                    {
                        Allocator.reserveGlobalValue(GV);
                        return;
                    }
                    Locals.push_back({&GV, Name.str(), IsFunction, Order++});
                };

                for (auto& Global : Mod.globals())
                {
                    Inspect(Global, false);
                }
                for (auto& Fn : Mod)
                {
                    Inspect(Fn, true);
                }

                // Sort deterministically so collision resolution does not depend on LLVM list order.
                std::sort(Locals.begin(), Locals.end(), [](const LocalEntry& Left, const LocalEntry& Right)
                          {
                              if (Left.Name != Right.Name)
                              {
                                  return Left.Name < Right.Name;
                              }
                              if (Left.IsFunction != Right.IsFunction)
                              {
                                  return Left.IsFunction < Right.IsFunction;
                              }
                              return Left.Order < Right.Order;
                          });

                // First keep every non-colliding local name so existing `.local.1` locals are not displaced.
                std::vector<LocalEntry> Colliding;
                for (const LocalEntry& Entry : Locals)
                {
                    if (Allocator.isAvailableIgnoringModuleLookup(Entry.Name))
                    {
                        Allocator.reserveLlvmName(Entry.Name);
                    }
                    else
                    {
                        Colliding.push_back(Entry);
                    }
                }

                for (const LocalEntry& Entry : Colliding)
                {
                    const std::string Renamed = Allocator.allocate(Entry.Name, false);
                    Entry.Value->setName(Renamed);
                }
            }

        private:
            void reserveRuntimeAndTargetHelpers()
            {
#define INK_RUNTIME_ENTRY(Id, Name, Abi, NoReturn, Result, ...)                                                         \
    do                                                                                                                  \
    {                                                                                                                   \
        const auto Decorated = Target.decorateExternalSymbol(#Name, hir::toCallingConvention(hir::AbiKind::Abi), true); \
        reserveMachineSymbol(Decorated);                                                                                \
    } while (false);
#include "ink/hir/runtime_entries.def"
#undef INK_RUNTIME_ENTRY

#define INK_RESERVE_C_RUNTIME_SYMBOL(Name)                                                                            \
    do                                                                                                                \
    {                                                                                                                 \
        const auto Decorated = Target.decorateExternalSymbol(#Name, hir::toCallingConvention(hir::AbiKind::C), true); \
        reserveMachineSymbol(Decorated);                                                                              \
    } while (false);
#define INK_RUNTIME_API(ReturnType, Name, Params) INK_RESERVE_C_RUNTIME_SYMBOL(Name)
#include "ink/runtime/runtime_api.def"
#undef INK_RUNTIME_API
#define INK_TASK_API(ReturnType, Name, Params) INK_RESERVE_C_RUNTIME_SYMBOL(Name)
#include "ink/runtime/task_api.def"
#undef INK_TASK_API
#define INK_PAL_API(ReturnType, Name, Params) INK_RESERVE_C_RUNTIME_SYMBOL(Name)
#include "ink/runtime/pal_api.def"
#undef INK_PAL_API
#undef INK_RESERVE_C_RUNTIME_SYMBOL

                for (const hir::TargetHelperEntry& Helper : hir::TargetHelperTable::entriesForTarget(Target))
                {
                    const std::string Decorated = hir::TargetHelperTable::decoratedSymbolName(Target, Helper);
                    reserveMachineSymbol(Decorated);
                    reserveLlvmName(Helper.SymbolName);
                }
            }

            const llvm::Module& Mod;
            const target::TargetContext& Target;
            std::unordered_set<std::string> ReservedLlvmNames;
            std::unordered_set<std::string> ReservedMachineNames;
    };
} // namespace ink::codegen

#endif
