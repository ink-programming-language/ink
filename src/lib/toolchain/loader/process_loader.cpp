#include "ink/toolchain/loader/process_loader.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/inkmeta/program_link_verifier.h"
#include "ink/runtime/runtime.h"
#include "ink/sema/emission/init_hook_scheduler.h"

#include <llvm/ExecutionEngine/JITLink/JITLink.h>
#include <llvm/ExecutionEngine/JITLink/JITLinkMemoryManager.h>
#include <llvm/ExecutionEngine/JITLink/x86_64.h>
#include <llvm/ExecutionEngine/Orc/Shared/ExecutorAddress.h>
#include <llvm/ExecutionEngine/Orc/Shared/ExecutorSymbolDef.h>
#include <llvm/Object/Archive.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/DynamicLibrary.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ink::toolchain::loader
{
    namespace
    {
        namespace fs = std::filesystem;
        namespace jl = llvm::jitlink;
        namespace orc = llvm::orc;

        fs::path toFsPath(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text))
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Text));
        }

        std::string toUtf8Path(const fs::path& Path)
        {
            const auto U8 = Path.u8string();
            std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
            std::replace(S.begin(), S.end(), '\\', '/');
            return S;
        }

        core::Diagnostic makeLoaderErr(std::string_view Context, std::string_view Desc)
        {
            return core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, std::int64_t{-1}, std::string(Context) + ": " + std::string(Desc));
        }

        bool isSupportedLoaderTarget(const target::TargetContext& Target) noexcept
        {
            if (Target.arch() != target::TargetArch::X86_64 || Target.byteOrder() != target::ByteOrder::LittleEndian)
            {
                return false;
            }
            return Target.os() == target::TargetOS::Linux || Target.os() == target::TargetOS::Windows;
        }

        bool isHostExecutableTarget(const target::TargetContext& Target) noexcept
        {
            const auto Native = target::TargetContext::native();
            return Target.arch() == Native.arch() && Target.os() == Native.os() && Target.byteOrder() == Native.byteOrder() && Target.pointerWidth() == Native.pointerWidth();
        }

        bool isSupportedX86_64EdgeKind(jl::Edge::Kind K, target::TargetOS OS) noexcept
        {
            namespace x64 = jl::x86_64;
            switch (K)
            {
            case jl::Edge::KeepAlive:
            case x64::Pointer64:
            case x64::Pointer32:
            case x64::Pointer32Signed:
            case x64::Delta64:
            case x64::Delta32:
            case x64::NegDelta64:
            case x64::NegDelta32:
            case x64::PCRel32:
            case x64::BranchPCRel32:
            case x64::BranchPCRel32ToPtrJumpStub:
            case x64::BranchPCRel32ToPtrJumpStubBypassable:
            case x64::RequestGOTAndTransformToDelta32:
            case x64::RequestGOTAndTransformToDelta64:
            case x64::RequestGOTAndTransformToDelta64FromGOT:
            case x64::PCRel32GOTLoadRelaxable:
            case x64::RequestGOTAndTransformToPCRel32GOTLoadREXRelaxable:
            case x64::RequestGOTAndTransformToPCRel32GOTLoadRelaxable:
            case x64::Delta64FromGOT:
            case x64::Size32:
            case x64::Size64:
                return true;
            default:
                break;
            }
            if (OS == target::TargetOS::Windows)
            {
                // COFF x86-64 image-relative and section-relative fixups supported by LLVM JITLink COFF_x86_64.
                return true;
            }
            return false;
        }

        std::unordered_map<std::string, std::uintptr_t> buildBuiltinRuntimeSymbols()
        {
            std::unordered_map<std::string, std::uintptr_t> Syms;
            auto Reg = [&](const char* Name, auto* FnPtr)
            {
                Syms.emplace(Name, reinterpret_cast<std::uintptr_t>(FnPtr));
            };
            Reg("__ink_heap_alloc", &__ink_heap_alloc);
            Reg("__ink_heap_free", &__ink_heap_free);
            Reg("__ink_trap", &__ink_trap);
            Reg("__ink_report_invalid_argv", &__ink_report_invalid_argv);
            Reg("__ink_register_global_dtor", &__ink_register_global_dtor);
            Reg("__ink_exit_service_drain", &__ink_exit_service_drain);
            Reg("__ink_exit_service_is_draining", &__ink_exit_service_is_draining);
            Reg("__ink_string_concat", &__ink_string_concat);
            Reg("__ink_string_copy", &__ink_string_copy);
            Reg("__ink_string_free", &__ink_string_free);
            Reg("__ink_f32_to_string", &__ink_f32_to_string);
            Reg("__ink_f64_to_string", &__ink_f64_to_string);
            Reg("__ink_mutex_init", &__ink_mutex_init);
            Reg("__ink_mutex_destroy", &__ink_mutex_destroy);
            Reg("__ink_mutex_lock", &__ink_mutex_lock);
            Reg("__ink_mutex_try_lock", &__ink_mutex_try_lock);
            Reg("__ink_mutex_unlock", &__ink_mutex_unlock);
            Reg("__ink_task_poll_child", &__ink_task_poll_child);
            Reg("__ink_groups_pending", &__ink_groups_pending);
            Reg("__ink_groups_cancel", &__ink_groups_cancel);
            Reg("__ink_groups_drained", &__ink_groups_drained);
            Reg("__ink_groups_check_exit", &__ink_groups_check_exit);
            Reg("__ink_task_destroy", &__ink_task_destroy);
            Reg("__ink_executor_create", &__ink_executor_create);
            Reg("__ink_executor_destroy", &__ink_executor_destroy);
            Reg("__ink_executor_run", &__ink_executor_run);
            Reg("__ink_executor_start", &__ink_executor_start);
            Reg("__ink_executor_tick", &__ink_executor_tick);
            Reg("__ink_executor_request_cancel", &__ink_executor_request_cancel);
            Reg("__ink_generator_sync_next", &__ink_generator_sync_next);
            Reg("__ink_generator_destroy", &__ink_generator_destroy);
            Reg("memcpy", &std::memcpy);
            Reg("memmove", &std::memmove);
            Reg("memset", &std::memset);
            Reg("memcmp", &std::memcmp);
            Reg("malloc", &std::malloc);
            Reg("free", &std::free);
            Reg("abort", &std::abort);
            return Syms;
        }

        struct PublishedSnapshot
        {
                target::TargetContext Target = target::TargetContext::native();
                std::shared_ptr<const PublishedSnapshot> PreviousBatch;
                std::shared_ptr<inkmeta::PackageStoreRegistry> PinnedPackages;
                std::shared_ptr<jl::InProcessMemoryManager> MemMgr;
                std::vector<jl::JITLinkMemoryManager::FinalizedAlloc> Allocations;
                std::unordered_map<std::string, std::uintptr_t> SymbolTable;
                std::unordered_set<std::string> ExecutedInitHooks;
                std::unordered_set<std::string> LoadedPackageKeys;
                std::optional<std::string> GlobalAllocatorPackage;
                std::optional<std::string> GlobalAllocatorSymbol;

                ~PublishedSnapshot()
                {
                    if (MemMgr != nullptr && !Allocations.empty())
                    {
                        auto Err = MemMgr->deallocate(std::move(Allocations));
                        llvm::consumeError(std::move(Err));
                    }
                }
        };

        struct ProcessControlBlock
        {
                std::mutex MutationMutex;
                std::atomic<bool> MutationActive{false};
                std::thread::id MutationOwnerThread{};

                mutable std::shared_mutex SnapshotMutex;
                std::shared_ptr<const PublishedSnapshot> Snapshot;
                bool Initialized = false;
                bool Closed = false;

                std::shared_ptr<const PublishedSnapshot> loadSnapshot() const
                {
                    std::shared_lock<std::shared_mutex> Lock(SnapshotMutex);
                    if (Closed)
                    {
                        return nullptr;
                    }
                    return Snapshot;
                }
        };

        ProcessControlBlock& controlBlock()
        {
            static ProcessControlBlock Instance;
            return Instance;
        }

        struct MutationGateGuard
        {
                ProcessControlBlock& Cb;
                std::unique_lock<std::mutex> Lock;
                bool Acquired = false;

                explicit MutationGateGuard(ProcessControlBlock& Block)
                    : Cb(Block)
                {
                    // Detect same-thread reentrancy BEFORE blocking on MutationMutex!
                    if (Cb.MutationActive.load(std::memory_order_acquire) && Cb.MutationOwnerThread == std::this_thread::get_id())
                    {
                        return;
                    }
                    Lock = std::unique_lock<std::mutex>(Cb.MutationMutex);
                    Cb.MutationOwnerThread = std::this_thread::get_id();
                    Cb.MutationActive.store(true, std::memory_order_release);
                    Acquired = true;
                }

                ~MutationGateGuard()
                {
                    if (Acquired)
                    {
                        Cb.MutationActive.store(false, std::memory_order_release);
                        Cb.MutationOwnerThread = std::thread::id{};
                    }
                }
        };

        void processExitPreDrainHook(void*)
        {
            auto& Cb = controlBlock();
            std::unique_lock<std::shared_mutex> Lock(Cb.SnapshotMutex);
            Cb.Closed = true;
        }

        void processExitPostDrainHook(void*)
        {
            auto& Cb = controlBlock();
            std::shared_ptr<const PublishedSnapshot> Old;
            {
                std::unique_lock<std::shared_mutex> Lock(Cb.SnapshotMutex);
                Old = std::move(Cb.Snapshot);
                Cb.Initialized = false;
                Cb.Closed = true;
            }
            Old.reset();
        }

        std::string packageGenKey(const inkmeta::PackageMetadataStore& Store)
        {
            return std::string(Store.packageName()) + "@" + core::toLowerHex(Store.buildUuid());
        }

        struct StagedObjectBytes
        {
                std::string DisplayName;
                std::unique_ptr<llvm::MemoryBuffer> Buffer;
        };

        std::expected<std::vector<StagedObjectBytes>, core::Diagnostic> collectCompanionObjectsForStore(const inkmeta::PackageMetadataStore& Store, const target::TargetContext& Target)
        {
            std::vector<StagedObjectBytes> Objects;
            const fs::path MetaDir = toFsPath(Store.artifactPath()).parent_path();
            for (const auto& Art : Store.companionArtifacts())
            {
                if (Art.Kind != inkmeta::CompanionArtifactKind::ObjectFile && Art.Kind != inkmeta::CompanionArtifactKind::StaticArchive)
                {
                    continue;
                }
                const fs::path FullPath = MetaDir / toFsPath(Art.RelativePath);
                const std::string PathStr = toUtf8Path(FullPath);
                auto BufOrErr = llvm::MemoryBuffer::getFile(PathStr);
                if (!BufOrErr)
                {
                    return std::unexpected(makeLoaderErr(Store.packageName(), "unable to open companion artifact '" + PathStr + "'"));
                }
                std::unique_ptr<llvm::MemoryBuffer> Buf = std::move(*BufOrErr);
                if (Art.Kind == inkmeta::CompanionArtifactKind::StaticArchive)
                {
                    auto ArchOrErr = llvm::object::Archive::create(Buf->getMemBufferRef());
                    if (!ArchOrErr)
                    {
                        const std::string ErrMsg = llvm::toString(ArchOrErr.takeError());
                        return std::unexpected(makeLoaderErr(Store.packageName(), "invalid static archive '" + PathStr + "': " + ErrMsg));
                    }
                    llvm::Error ChildErr = llvm::Error::success();
                    for (const auto& Child : (*ArchOrErr)->children(ChildErr))
                    {
                        auto NameOrErr = Child.getName();
                        auto DataOrErr = Child.getBuffer();
                        if (!NameOrErr || !DataOrErr)
                        {
                            if (!NameOrErr)
                            {
                                llvm::consumeError(NameOrErr.takeError());
                            }
                            if (!DataOrErr)
                            {
                                llvm::consumeError(DataOrErr.takeError());
                            }
                            continue;
                        }
                        if (DataOrErr->empty())
                        {
                            continue;
                        }
                        auto CopyBuf = llvm::MemoryBuffer::getMemBufferCopy(*DataOrErr, PathStr + "(" + NameOrErr->str() + ")");
                        Objects.push_back(StagedObjectBytes{PathStr + "(" + NameOrErr->str() + ")", std::move(CopyBuf)});
                    }
                    if (ChildErr)
                    {
                        const std::string ErrMsg = llvm::toString(std::move(ChildErr));
                        return std::unexpected(makeLoaderErr(Store.packageName(), "failed iterating archive '" + PathStr + "': " + ErrMsg));
                    }
                }
                else
                {
                    // Verify ELF PIC object type on Linux targets (`ET_REL`).
                    if (Target.os() == target::TargetOS::Linux)
                    {
                        auto ObjOrErr = llvm::object::ObjectFile::createObjectFile(Buf->getMemBufferRef());
                        if (!ObjOrErr)
                        {
                            const std::string ErrMsg = llvm::toString(ObjOrErr.takeError());
                            return std::unexpected(makeLoaderErr(Store.packageName(), "invalid ELF object '" + PathStr + "': " + ErrMsg));
                        }
                        if (!(*ObjOrErr)->isELF() || !(*ObjOrErr)->isRelocatableObject())
                        {
                            return std::unexpected(makeLoaderErr(Store.packageName(), "ELF loader requires relocatable ET_REL object file: '" + PathStr + "'"));
                        }
                    }
                    Objects.push_back(StagedObjectBytes{PathStr, std::move(Buf)});
                }
            }
            return Objects;
        }

        class StagingJITLinkContext final : public jl::JITLinkContext
        {
            public:
                StagingJITLinkContext(jl::InProcessMemoryManager& MemMgr, const std::unordered_map<std::string, std::uintptr_t>& ExistingSymbols, const std::unordered_map<std::string, std::uintptr_t>& RuntimeSymbols, std::unordered_map<std::string, std::uintptr_t>& OutBatchSymbols, std::vector<jl::JITLinkMemoryManager::FinalizedAlloc>& OutAllocs, std::string& OutError, bool& OutSucceeded, target::TargetOS TargetOS)
                    : jl::JITLinkContext(nullptr),
                      MemMgr(MemMgr),
                      ExistingSymbols(ExistingSymbols),
                      RuntimeSymbols(RuntimeSymbols),
                      OutBatchSymbols(OutBatchSymbols),
                      OutAllocs(OutAllocs),
                      OutError(OutError),
                      OutSucceeded(OutSucceeded),
                      TargetOSValue(TargetOS)
                {
                }

                jl::JITLinkMemoryManager& getMemoryManager() override
                {
                    return MemMgr;
                }

                void notifyFailed(llvm::Error Err) override
                {
                    OutError = llvm::toString(std::move(Err));
                    OutSucceeded = false;
                }

                llvm::Error modifyPassConfig(jl::LinkGraph&, jl::PassConfiguration& Config) override
                {
                    Config.PrePrunePasses.push_back([this](jl::LinkGraph& Graph) -> llvm::Error
                                                    {
                                                        // Validate all relocations AND redirect duplicate shared/weak definitions to already-committed bindings!
                                                        for (jl::Block* B : Graph.blocks())
                                                        {
                                                            for (const jl::Edge& E : B->edges())
                                                            {
                                                                if (!isSupportedX86_64EdgeKind(E.getKind(), TargetOSValue))
                                                                {
                                                                    return llvm::make_error<jl::JITLinkError>("unsupported relocation kind in JITLink graph");
                                                                }
                                                            }
                                                        }
                                                        std::vector<jl::Symbol*> ToExternalize;
                                                        for (jl::Symbol* Sym : Graph.defined_symbols())
                                                        {
                                                            if (!Sym->hasName() || Sym->getScope() == jl::Scope::Local)
                                                            {
                                                                continue;
                                                            }
                                                            const std::string Name = (*Sym->getName()).str();
                                                            if (Sym->getLinkage() == jl::Linkage::Weak && (ExistingSymbols.contains(Name) || OutBatchSymbols.contains(Name)))
                                                            {
                                                                ToExternalize.push_back(Sym);
                                                            }
                                                        }
                                                        for (jl::Symbol* Sym : ToExternalize)
                                                        {
                                                            const auto SymName = Sym->getName();
                                                            jl::Symbol& Ext = Graph.addExternalSymbol(SymName, 0, false);
                                                            for (jl::Block* B : Graph.blocks())
                                                            {
                                                                for (jl::Edge& E : B->edges())
                                                                {
                                                                    if (&E.getTarget() == Sym)
                                                                    {
                                                                        E.setTarget(Ext);
                                                                    }
                                                                }
                                                            }
                                                            Graph.removeDefinedSymbol(*Sym);
                                                        }
                                                        return llvm::Error::success();
                                                    });
                    return llvm::Error::success();
                }

                void lookup(const LookupMap& Symbols, std::unique_ptr<jl::JITLinkAsyncLookupContinuation> LC) override
                {
                    jl::AsyncLookupResult Result;
                    for (const auto& [SymNamePtr, Flags] : Symbols)
                    {
                        const std::string Name = (*SymNamePtr).str();
                        std::uintptr_t Addr = 0U;
                        if (const auto It = ExistingSymbols.find(Name); It != ExistingSymbols.end())
                        {
                            Addr = It->second;
                        }
                        else if (const auto It2 = OutBatchSymbols.find(Name); It2 != OutBatchSymbols.end())
                        {
                            Addr = It2->second;
                        }
                        else if (const auto It3 = RuntimeSymbols.find(Name); It3 != RuntimeSymbols.end())
                        {
                            Addr = It3->second;
                        }
                        else if (void* HostPtr = llvm::sys::DynamicLibrary::SearchForAddressOfSymbol(Name); HostPtr != nullptr)
                        {
                            Addr = reinterpret_cast<std::uintptr_t>(HostPtr);
                        }
                        else if (Name.starts_with("__imp_"))
                        {
                            const std::string Stripped = Name.substr(6U);
                            if (void* ImpPtr = llvm::sys::DynamicLibrary::SearchForAddressOfSymbol(Stripped); ImpPtr != nullptr)
                            {
                                Addr = reinterpret_cast<std::uintptr_t>(ImpPtr);
                            }
                        }

                        if (Addr == 0U)
                        {
                            if (Flags == jl::SymbolLookupFlags::WeaklyReferencedSymbol)
                            {
                                Result[SymNamePtr] = orc::ExecutorSymbolDef();
                                continue;
                            }
                            LC->run(llvm::make_error<jl::JITLinkError>("unresolved external symbol '" + Name + "' during ProcessLoader link"));
                            return;
                        }
                        Result[SymNamePtr] = orc::ExecutorSymbolDef(orc::ExecutorAddr(Addr), llvm::JITSymbolFlags::Exported);
                    }
                    LC->run(std::move(Result));
                }

                llvm::Error notifyResolved(jl::LinkGraph& G) override
                {
                    for (jl::Symbol* Sym : G.defined_symbols())
                    {
                        if (!Sym->hasName() || Sym->getScope() == jl::Scope::Local)
                        {
                            continue;
                        }
                        const std::string Name = (*Sym->getName()).str();
                        if (!ExistingSymbols.contains(Name) && !OutBatchSymbols.contains(Name))
                        {
                            OutBatchSymbols.emplace(Name, static_cast<std::uintptr_t>(Sym->getAddress().getValue()));
                        }
                    }
                    return llvm::Error::success();
                }

                void notifyFinalized(jl::JITLinkMemoryManager::FinalizedAlloc Alloc) override
                {
                    OutAllocs.push_back(std::move(Alloc));
                    OutSucceeded = true;
                }

            private:
                jl::InProcessMemoryManager& MemMgr;
                const std::unordered_map<std::string, std::uintptr_t>& ExistingSymbols;
                const std::unordered_map<std::string, std::uintptr_t>& RuntimeSymbols;
                std::unordered_map<std::string, std::uintptr_t>& OutBatchSymbols;
                std::vector<jl::JITLinkMemoryManager::FinalizedAlloc>& OutAllocs;
                std::string& OutError;
                bool& OutSucceeded;
                target::TargetOS TargetOSValue;
        };

        std::expected<void, core::Diagnostic> executeBatchInternal(LoadBatch&& Batch, bool IsInitial)
        {
            auto& Cb = controlBlock();
            MutationGateGuard Gate(Cb);
            if (!Gate.Acquired)
            {
                return std::unexpected(makeLoaderErr("ProcessLoader", "reentrant loadInitial/append/shutdown call during active startup mutation is forbidden"));
            }

            std::shared_ptr<const PublishedSnapshot> Baseline;
            {
                std::shared_lock<std::shared_mutex> Lock(Cb.SnapshotMutex);
                if (IsInitial)
                {
                    if (Cb.Initialized && !Cb.Closed)
                    {
                        return std::unexpected(makeLoaderErr("loadInitial", "ProcessLoader environment is already initialized; call append() or shutdown() first"));
                    }
                }
                else
                {
                    if (!Cb.Initialized || Cb.Closed || Cb.Snapshot == nullptr)
                    {
                        return std::unexpected(makeLoaderErr("append", "ProcessLoader is not initialized or has been shut down"));
                    }
                    Baseline = Cb.Snapshot;
                }
            }

            if (Batch.NewPackages == nullptr || Batch.NewPackages->stores().empty())
            {
                return std::unexpected(makeLoaderErr(IsInitial ? "loadInitial" : "append", "LoadBatch.NewPackages must contain at least one pinned package"));
            }
            if (!isSupportedLoaderTarget(Batch.Target))
            {
                return std::unexpected(makeLoaderErr("ProcessLoader", "unsupported target for ProcessLoader (expected x86_64 ELF Linux or x86_64 COFF Windows)"));
            }
            if (Baseline != nullptr && !(Baseline->Target == Batch.Target))
            {
                return std::unexpected(makeLoaderErr("append", "append batch target does not match the initialized ProcessLoader target"));
            }

            // 1. Prepare candidate merged PackageStoreRegistry (inheriting prior pinned generations + leases first).
            auto CandidateReg = std::make_shared<inkmeta::PackageStoreRegistry>();
            if (Baseline != nullptr && Baseline->PinnedPackages != nullptr)
            {
                if (auto Inh = CandidateReg->inheritPinnedPackages(*Baseline->PinnedPackages); !Inh)
                {
                    return std::unexpected(makeLoaderErr("append", "failed inheriting committed packages: " + Inh.error().Message));
                }
            }
            if (auto InhNew = CandidateReg->inheritPinnedPackages(*Batch.NewPackages); !InhNew)
            {
                return std::unexpected(makeLoaderErr(IsInitial ? "loadInitial" : "append", "failed inheriting new batch packages: " + InhNew.error().Message));
            }
            if (auto Wired = CandidateReg->wireAndVerifyAllDependencies(); !Wired)
            {
                return std::unexpected(makeLoaderErr(IsInitial ? "loadInitial" : "append", "dependency verification failed: " + Wired.error().Message));
            }

            // 2. Global allocator immutability check (mem-new-delete): reject introducing or changing #[globalAllocator] on append!
            std::optional<std::string> CandidateAllocPkg;
            std::optional<std::string> CandidateAllocSym;
            for (const auto& Store : CandidateReg->stores())
            {
                auto SymsRes = Store->readAllRuntimeSymbols();
                if (!SymsRes)
                {
                    return std::unexpected(makeLoaderErr(Store->packageName(), "failed reading runtime symbols: " + SymsRes.error().Message));
                }
                for (const auto& Sym : *SymsRes)
                {
                    if (Sym.IsGlobalAllocator)
                    {
                        if (CandidateAllocPkg.has_value() && (*CandidateAllocPkg != Store->packageName() || *CandidateAllocSym != Sym.MangledSymbolName))
                        {
                            return std::unexpected(makeLoaderErr(Store->packageName(), "multiple global allocators detected across loaded packages"));
                        }
                        CandidateAllocPkg = std::string(Store->packageName());
                        CandidateAllocSym = Sym.MangledSymbolName;
                    }
                }
            }
            if (Baseline != nullptr)
            {
                if (Baseline->GlobalAllocatorPackage != CandidateAllocPkg || Baseline->GlobalAllocatorSymbol != CandidateAllocSym)
                {
                    return std::unexpected(makeLoaderErr("append", "append batch attempted to replace or introduce a #[globalAllocator] after initial load"));
                }
            }

            // 3. Joint ProgramLinkVerifier (checks physical contracts, ODR/strong consistency, and ELF PIC!).
            const bool RequirePic = (Batch.Target.os() == target::TargetOS::Linux);
            if (auto Verified = inkmeta::ProgramLinkVerifier::verify(*CandidateReg, Batch.Target, {}, RequirePic); !Verified)
            {
                const std::string Msg = std::holds_alternative<inkmeta::MetaError>(Verified.error()) ? std::get<inkmeta::MetaError>(Verified.error()).Message : std::get<inkmeta::ProgramLinkConflict>(Verified.error()).Description;
                return std::unexpected(makeLoaderErr(IsInitial ? "loadInitial" : "append", "joint program link verification failed: " + Msg));
            }

            // 4. Load requested native libraries into the host symbol search space (for host execution).
            if (isHostExecutableTarget(Batch.Target))
            {
                llvm::sys::DynamicLibrary::LoadLibraryPermanently(nullptr);
                for (const std::string& LibPath : Batch.NativeLibraries)
                {
                    std::string ErrMsg;
                    if (llvm::sys::DynamicLibrary::LoadLibraryPermanently(LibPath.c_str(), &ErrMsg))
                    {
                        return std::unexpected(makeLoaderErr(LibPath, "failed loading native library: " + ErrMsg));
                    }
                }
            }

            // 5. Collect companion objects ONLY for newly introduced packages (skipping already-loaded generations!).
            std::vector<StagedObjectBytes> NewObjects;
            std::unordered_set<std::string> NextLoadedKeys;
            if (Baseline != nullptr)
            {
                NextLoadedKeys = Baseline->LoadedPackageKeys;
            }
            for (const auto& Store : CandidateReg->stores())
            {
                const std::string Key = packageGenKey(*Store);
                if (NextLoadedKeys.contains(Key))
                {
                    continue;
                }
                auto ObjsRes = collectCompanionObjectsForStore(*Store, Batch.Target);
                if (!ObjsRes)
                {
                    return std::unexpected(std::move(ObjsRes.error()));
                }
                for (auto& Obj : *ObjsRes)
                {
                    NewObjects.push_back(std::move(Obj));
                }
                NextLoadedKeys.insert(Key);
            }

            // 6. Prepare LLVM JITLink memory manager & link or validate every new object's LinkGraph!
            std::shared_ptr<jl::InProcessMemoryManager> MemMgr = (Baseline != nullptr && Baseline->MemMgr != nullptr) ? Baseline->MemMgr : nullptr;
            if (MemMgr == nullptr)
            {
                auto Created = jl::InProcessMemoryManager::Create();
                if (!Created)
                {
                    return std::unexpected(makeLoaderErr("JITLink", "failed creating InProcessMemoryManager: " + llvm::toString(Created.takeError())));
                }
                MemMgr = std::move(*Created);
            }

            auto SSP = std::make_shared<orc::SymbolStringPool>();
            const auto RuntimeSyms = buildBuiltinRuntimeSymbols();
            std::unordered_map<std::string, std::uintptr_t> CommittedSyms;
            if (Baseline != nullptr)
            {
                CommittedSyms = Baseline->SymbolTable;
            }

            std::unordered_map<std::string, std::uintptr_t> StagedSymbols;
            std::vector<jl::JITLinkMemoryManager::FinalizedAlloc> StagedAllocs;
            auto CleanupStagedAllocs = [&]()
            {
                if (!StagedAllocs.empty())
                {
                    auto DeErr = MemMgr->deallocate(std::move(StagedAllocs));
                    llvm::consumeError(std::move(DeErr));
                    StagedAllocs.clear();
                }
            };

            const bool CanExecOnHost = isHostExecutableTarget(Batch.Target);

            for (const auto& Obj : NewObjects)
            {
                auto GraphOrErr = jl::createLinkGraphFromObject(Obj.Buffer->getMemBufferRef(), SSP);
                if (!GraphOrErr)
                {
                    CleanupStagedAllocs();
                    return std::unexpected(makeLoaderErr(Obj.DisplayName, "JITLink failed parsing object: " + llvm::toString(GraphOrErr.takeError())));
                }
                auto Graph = std::move(*GraphOrErr);

                if (!CanExecOnHost)
                {
                    // Cross-platform validation path (e.g., validating Linux ELF x86-64 PIC objects on a Windows host):
                    // Verify every relocation edge & collect defined symbol names into StagedSymbols without jumping into foreign-OS code!
                    for (jl::Block* B : Graph->blocks())
                    {
                        for (const jl::Edge& E : B->edges())
                        {
                            if (!isSupportedX86_64EdgeKind(E.getKind(), Batch.Target.os()))
                            {
                                CleanupStagedAllocs();
                                return std::unexpected(makeLoaderErr(Obj.DisplayName, "unsupported relocation kind in ELF x86-64 object"));
                            }
                        }
                    }
                    std::uintptr_t SyntheticAddr = 0x10000000ULL + StagedSymbols.size() * 16ULL;
                    for (jl::Symbol* Sym : Graph->defined_symbols())
                    {
                        if (!Sym->hasName() || Sym->getScope() == jl::Scope::Local)
                        {
                            continue;
                        }
                        const std::string Name = (*Sym->getName()).str();
                        if (!CommittedSyms.contains(Name) && !StagedSymbols.contains(Name))
                        {
                            StagedSymbols.emplace(Name, SyntheticAddr);
                            SyntheticAddr += 16ULL;
                        }
                    }
                    continue;
                }

                std::string LinkErr;
                bool LinkOk = false;
                auto Ctx = std::make_unique<StagingJITLinkContext>(*MemMgr, CommittedSyms, RuntimeSyms, StagedSymbols, StagedAllocs, LinkErr, LinkOk, Batch.Target.os());
                jl::link(std::move(Graph), std::move(Ctx));
                if (!LinkOk)
                {
                    CleanupStagedAllocs();
                    return std::unexpected(makeLoaderErr(Obj.DisplayName, LinkErr.empty() ? "JITLink relocation failed" : LinkErr));
                }
            }

            // 7. Compute incremental InitHookScheduler projection across CandidateReg (skipping already-executed hooks!).
            std::vector<sema::ProgramInitHookDesc> AllHooks;
            std::vector<sema::ProgramModuleDynamicInitDesc> AllDynInits;
            std::vector<sema::ProgramModuleDepDesc> AllEdges;
            std::vector<sema::ProgramInstanceStartupDesc> AllInstances;
            std::vector<sema::ProgramStaticExitDesc> AllStaticExits;
            for (const auto& Store : CandidateReg->stores())
            {
                auto StartupRes = Store->readStartupManifest();
                if (!StartupRes)
                {
                    CleanupStagedAllocs();
                    return std::unexpected(makeLoaderErr(Store->packageName(), "failed reading startup manifest: " + StartupRes.error().Message));
                }
                AllHooks.insert(AllHooks.end(), StartupRes->InitHooks.begin(), StartupRes->InitHooks.end());
                AllDynInits.insert(AllDynInits.end(), StartupRes->ModuleDynamicInits.begin(), StartupRes->ModuleDynamicInits.end());
                AllEdges.insert(AllEdges.end(), StartupRes->ModuleDependencies.begin(), StartupRes->ModuleDependencies.end());
                AllInstances.insert(AllInstances.end(), StartupRes->InstanceStartups.begin(), StartupRes->InstanceStartups.end());
                AllStaticExits.insert(AllStaticExits.end(), StartupRes->StaticExits.begin(), StartupRes->StaticExits.end());
            }

            auto PlanRes = sema::InitHookScheduler::scheduleProgramStartup(AllHooks, AllDynInits, AllEdges, AllInstances, AllStaticExits);
            if (!PlanRes)
            {
                CleanupStagedAllocs();
                return std::unexpected(std::move(PlanRes.error()));
            }

            std::unordered_set<std::string> ExecutedHooks;
            if (Baseline != nullptr)
            {
                ExecutedHooks = Baseline->ExecutedInitHooks;
            }

            std::vector<std::string> HooksToRun;
            auto AppendNewHooks = [&](const std::vector<std::string>& List)
            {
                for (const std::string& SymName : List)
                {
                    if (!ExecutedHooks.contains(SymName))
                    {
                        HooksToRun.push_back(SymName);
                    }
                }
            };
            AppendNewHooks(PlanRes->NegativeInitHooks);
            AppendNewHooks(PlanRes->ModuleDynamicGlobalInits);
            AppendNewHooks(PlanRes->NonNegativeInitHooks);

            // 8. Execute projected startup hooks WITHOUT holding SnapshotMutex (readers still see old snapshot; reentrancy is blocked by MutationGateGuard!).
            if (CanExecOnHost)
            {
                for (const std::string& HookSym : HooksToRun)
                {
                    std::uintptr_t Addr = 0U;
                    if (const auto It = StagedSymbols.find(HookSym); It != StagedSymbols.end())
                    {
                        Addr = It->second;
                    }
                    else if (const auto It2 = CommittedSyms.find(HookSym); It2 != CommittedSyms.end())
                    {
                        Addr = It2->second;
                    }
                    if (Addr != 0U)
                    {
                        using InitFn = void (*)();
                        reinterpret_cast<InitFn>(Addr)();
                    }
                    ExecutedHooks.insert(HookSym);
                }
            }
            else
            {
                for (const std::string& HookSym : HooksToRun)
                {
                    ExecutedHooks.insert(HookSym);
                }
            }

            if (Batch.OnBeforePublish)
            {
                Batch.OnBeforePublish();
            }

            // 9. Atomically publish the new immutable snapshot & hook the coordinated runtime exit service!
            auto NextSnap = std::make_shared<PublishedSnapshot>();
            NextSnap->Target = Batch.Target;
            NextSnap->PinnedPackages = std::move(CandidateReg);
            NextSnap->MemMgr = std::move(MemMgr);
            NextSnap->SymbolTable = std::move(CommittedSyms);
            for (const auto& [K, V] : StagedSymbols)
            {
                NextSnap->SymbolTable.emplace(K, V);
            }
            NextSnap->ExecutedInitHooks = std::move(ExecutedHooks);
            NextSnap->LoadedPackageKeys = std::move(NextLoadedKeys);
            NextSnap->GlobalAllocatorPackage = std::move(CandidateAllocPkg);
            NextSnap->GlobalAllocatorSymbol = std::move(CandidateAllocSym);

            NextSnap->PreviousBatch = Baseline;
            NextSnap->Allocations = std::move(StagedAllocs);
            {
                std::unique_lock<std::shared_mutex> Lock(Cb.SnapshotMutex);
                Cb.Snapshot = std::move(NextSnap);
                Cb.Initialized = true;
                Cb.Closed = false;
            }
            if (IsInitial && CanExecOnHost)
            {
                __ink_exit_service_set_host_hooks(&processExitPreDrainHook, &processExitPostDrainHook, nullptr);
            }
            return {};
        }
    } // namespace

    std::expected<void, core::Diagnostic> ProcessLoader::loadInitial(LoadBatch&& Batch)
    {
        return executeBatchInternal(std::move(Batch), true);
    }

    std::expected<void, core::Diagnostic> ProcessLoader::append(LoadBatch&& Batch)
    {
        return executeBatchInternal(std::move(Batch), false);
    }

    std::optional<std::uintptr_t> ProcessLoader::lookup(SymbolKey Key) const
    {
        const auto Snap = controlBlock().loadSnapshot();
        if (Snap == nullptr)
        {
            return std::nullopt;
        }
        if (const auto It = Snap->SymbolTable.find(Key.FinalSymbolName); It != Snap->SymbolTable.end())
        {
            return It->second;
        }
        return std::nullopt;
    }

    std::expected<void, core::Diagnostic> ProcessLoader::shutdown()
    {
        if (__ink_exit_service_is_draining())
        {
            return {};
        }
        auto& Cb = controlBlock();
        MutationGateGuard Gate(Cb);
        if (!Gate.Acquired)
        {
            return std::unexpected(makeLoaderErr("shutdown", "reentrant shutdown() during active startup mutation is forbidden"));
        }

        std::shared_ptr<const PublishedSnapshot> KeepAliveDuringDrain;
        {
            std::unique_lock<std::shared_mutex> Lock(Cb.SnapshotMutex);
            if (!Cb.Initialized || Cb.Closed)
            {
                Cb.Closed = true;
                return {};
            }
            Cb.Closed = true;
            KeepAliveDuringDrain = Cb.Snapshot;
        }

        // Drain registered global destructors while all JITLink mappings and package leases are still pinned alive!
        __ink_exit_service_set_host_hooks(nullptr, nullptr, nullptr);
        __ink_exit_service_drain();

        {
            std::unique_lock<std::shared_mutex> Lock(Cb.SnapshotMutex);
            Cb.Snapshot.reset();
            Cb.Initialized = false;
        }
        KeepAliveDuringDrain.reset();
        return {};
    }
} // namespace ink::toolchain::loader
