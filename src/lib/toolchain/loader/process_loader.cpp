#include "ink/toolchain/loader/process_loader.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/inkmeta/program_link_verifier.h"
#include "ink/runtime/runtime.h"
#include "ink/sema/emission/init_hook_scheduler.h"

#include <llvm/ExecutionEngine/JITLink/COFF_x86_64.h>
#include <llvm/ExecutionEngine/JITLink/JITLink.h>
#include <llvm/ExecutionEngine/JITLink/JITLinkMemoryManager.h>
#include <llvm/ExecutionEngine/JITLink/TableManager.h>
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

        std::string toUtf8Path(const fs::path& Path)
        {
            std::string S = core::pathToUtf8(Path).value_or(std::string{});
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
                // Explicitly allow only the COFF x86-64 platform fixups implemented by LLVM JITLink COFF_x86_64.
                const std::string_view Name = jl::getCOFFX86RelocationKindName(K);
                return Name == "PCRel32" || Name == "Pointer32NB" || Name == "Pointer64" || Name == "SectionIdx16" || Name == "SecRel32";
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
#define INK_RUNTIME_ENTRY(Id, Name, Abi, NoReturn, Result, ...) Reg(#Name, &Name);
#include "ink/hir/runtime_entries.def"
#undef INK_RUNTIME_ENTRY
            Reg("__ink_exit_service_drain", &__ink_exit_service_drain);
            Reg("__ink_exit_service_is_draining", &__ink_exit_service_is_draining);
#define INK_TASK_API(ReturnType, Name, Params) Reg(#Name, &Name);
#include "ink/runtime/task_api.def"
#undef INK_TASK_API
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

        thread_local bool InProcessLoaderMutation = false;

        struct MutationGateGuard
        {
                std::unique_lock<std::mutex> Lock;
                bool Acquired = false;

                explicit MutationGateGuard(ProcessControlBlock& Block)
                {
                    // Detect same-thread reentrancy via thread-local state without any cross-thread data race.
                    if (InProcessLoaderMutation)
                    {
                        return;
                    }
                    Lock = std::unique_lock<std::mutex>(Block.MutationMutex);
                    InProcessLoaderMutation = true;
                    Acquired = true;
                }

                ~MutationGateGuard()
                {
                    if (Acquired)
                    {
                        InProcessLoaderMutation = false;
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
            const auto Artifact = core::pathFromUtf8(Store.artifactPath());
            if (!Artifact)
            {
                return std::unexpected(makeLoaderErr(Store.packageName(), "invalid metadata path"));
            }
            const fs::path MetaDir = Artifact->parent_path();
            for (const auto& Art : Store.companionArtifacts())
            {
                if (Art.Kind != inkmeta::CompanionArtifactKind::ObjectFile && Art.Kind != inkmeta::CompanionArtifactKind::StaticArchive)
                {
                    continue;
                }
                const auto Relative = core::pathFromUtf8(Art.RelativePath);
                if (!Relative || Relative->empty() || Relative->is_absolute())
                {
                    return std::unexpected(makeLoaderErr(Store.packageName(), "invalid companion path"));
                }
                const fs::path FullPath = MetaDir / *Relative;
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
                                                                    return llvm::make_error<jl::JITLinkError>(std::string("unsupported relocation kind in JITLink graph: ") + Graph.getEdgeKindName(E.getKind()));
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
                                                        if (TargetOSValue == target::TargetOS::Windows)
                                                        {
                                                            // Promote COFF external CALL/JMP rel32 edges to BranchPCRel32 so JITLink synthesizes 64-bit indirect jump stubs when host symbols reside >2 GiB away.
                                                            for (jl::Block* B : Graph.blocks())
                                                            {
                                                                if (B->isZeroFill())
                                                                {
                                                                    continue;
                                                                }
                                                                const llvm::ArrayRef<char> Bytes = B->getContent();
                                                                for (jl::Edge& E : B->edges())
                                                                {
                                                                    if (!E.getTarget().isDefined() && std::string_view(jl::getCOFFX86RelocationKindName(E.getKind())) == "PCRel32" && E.getOffset() > 0U && E.getOffset() <= Bytes.size())
                                                                    {
                                                                        const auto Opcode = static_cast<unsigned char>(Bytes[E.getOffset() - 1U]);
                                                                        if (Opcode == 0xE8U || Opcode == 0xE9U)
                                                                        {
                                                                            E.setKind(jl::x86_64::BranchPCRel32);
                                                                        }
                                                                    }
                                                                }
                                                            }
                                                        }
                                                        return llvm::Error::success();
                                                    });
                    if (TargetOSValue == target::TargetOS::Windows)
                    {
                        Config.PostPrunePasses.push_back([](jl::LinkGraph& Graph) -> llvm::Error
                                                         {
                                                             jl::x86_64::GOTTableManager GOT(Graph);
                                                             jl::x86_64::PLTTableManager PLT(Graph, GOT);
                                                             jl::visitExistingEdges(Graph, GOT, PLT);
                                                             return llvm::Error::success();
                                                         });
                        Config.PreFixupPasses.push_back(jl::x86_64::optimizeGOTAndStubAccesses);
                    }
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

        struct PreparedBatch
        {
                std::shared_ptr<inkmeta::PackageStoreRegistry> Registry;
                std::optional<std::string> AllocatorPackage;
                std::optional<std::string> AllocatorSymbol;
                std::vector<StagedObjectBytes> Objects;
                std::unordered_set<std::string> LoadedKeys;
        };

        std::expected<PreparedBatch, core::Diagnostic> prepareBatch(const LoadBatch& Batch, const std::shared_ptr<const PublishedSnapshot>& Baseline, std::string_view Context)
        {
            if (Batch.NewPackages == nullptr || Batch.NewPackages->stores().empty())
            {
                return std::unexpected(makeLoaderErr(Context, "LoadBatch.NewPackages must contain at least one pinned package"));
            }
            if (!isSupportedLoaderTarget(Batch.Target))
            {
                return std::unexpected(makeLoaderErr("ProcessLoader", "unsupported target for ProcessLoader (expected x86_64 ELF Linux or x86_64 COFF Windows)"));
            }
            if (Baseline != nullptr && !(Baseline->Target == Batch.Target))
            {
                return std::unexpected(makeLoaderErr("append", "append batch target does not match the initialized ProcessLoader target"));
            }

            // Prepare candidate merged PackageStoreRegistry (inheriting prior pinned generations + leases first).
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
                return std::unexpected(makeLoaderErr(Context, "failed inheriting new batch packages: " + InhNew.error().Message));
            }
            if (auto Wired = CandidateReg->wireAndVerifyAllDependencies(); !Wired)
            {
                return std::unexpected(makeLoaderErr(Context, "dependency verification failed: " + Wired.error().Message));
            }

            // Global allocator immutability check (mem-new-delete): reject introducing or changing #[globalAllocator] on append!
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

            // Joint ProgramLinkVerifier (checks physical contracts, ODR/strong consistency, and ELF PIC!).
            const bool RequirePic = (Batch.Target.os() == target::TargetOS::Linux);
            if (auto Verified = inkmeta::ProgramLinkVerifier::verify(*CandidateReg, Batch.Target, {}, RequirePic); !Verified)
            {
                const std::string Msg = std::holds_alternative<inkmeta::MetaError>(Verified.error()) ? std::get<inkmeta::MetaError>(Verified.error()).Message : std::get<inkmeta::ProgramLinkConflict>(Verified.error()).Description;
                return std::unexpected(makeLoaderErr(Context, "joint program link verification failed: " + Msg));
            }

            // Collect companion objects ONLY for newly introduced packages (skipping already-loaded generations!).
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

            return PreparedBatch{std::move(CandidateReg), std::move(CandidateAllocPkg), std::move(CandidateAllocSym), std::move(NewObjects), std::move(NextLoadedKeys)};
        }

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

            if (!isHostExecutableTarget(Batch.Target))
            {
                return std::unexpected(makeLoaderErr("ProcessLoader", "target cannot execute on this host; use validate for cross-target object checks"));
            }
            auto Prepared = prepareBatch(Batch, Baseline, IsInitial ? "loadInitial" : "append");
            if (!Prepared)
            {
                return std::unexpected(std::move(Prepared.error()));
            }
            auto& [CandidateReg, CandidateAllocPkg, CandidateAllocSym, NewObjects, NextLoadedKeys] = *Prepared;

            // 4. Load requested native libraries into the host symbol search space (for host execution).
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

            for (const auto& Obj : NewObjects)
            {
                auto GraphOrErr = jl::createLinkGraphFromObject(Obj.Buffer->getMemBufferRef(), SSP);
                if (!GraphOrErr)
                {
                    CleanupStagedAllocs();
                    return std::unexpected(makeLoaderErr(Obj.DisplayName, "JITLink failed parsing object: " + llvm::toString(GraphOrErr.takeError())));
                }
                auto Graph = std::move(*GraphOrErr);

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

            // Resolve the entire startup sequence before the first irreversible user call.
            using InitFn = void (*)();
            std::vector<InitFn> Initializers;
            for (const std::string& HookSym : HooksToRun)
            {
                const auto Staged = StagedSymbols.find(HookSym);
                const auto Previous = CommittedSyms.find(HookSym);
                const auto Addr = Staged != StagedSymbols.end() ? Staged->second : (Previous != CommittedSyms.end() ? Previous->second : 0U);
                if (Addr == 0U)
                {
                    CleanupStagedAllocs();
                    return std::unexpected(makeLoaderErr("ProcessLoader", "unresolved startup hook '" + HookSym + "'"));
                }
                Initializers.push_back(reinterpret_cast<InitFn>(Addr));
            }
            for (InitFn Init : Initializers)
            {
                Init();
            }
            ExecutedHooks.insert(HooksToRun.begin(), HooksToRun.end());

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
            if (IsInitial)
            {
                __ink_exit_service_set_host_hooks(&processExitPreDrainHook, &processExitPostDrainHook, nullptr);
            }
            return {};
        }
    } // namespace

    std::expected<std::vector<SymbolKey>, core::Diagnostic> ProcessLoader::validate(const LoadBatch& Batch)
    {
        auto Prepared = prepareBatch(Batch, nullptr, "validate");
        if (!Prepared)
        {
            return std::unexpected(std::move(Prepared.error()));
        }
        auto SSP = std::make_shared<orc::SymbolStringPool>();
        std::set<std::string> Names;
        for (const auto& Obj : Prepared->Objects)
        {
            auto Graph = jl::createLinkGraphFromObject(Obj.Buffer->getMemBufferRef(), SSP);
            if (!Graph)
            {
                return std::unexpected(makeLoaderErr(Obj.DisplayName, "JITLink failed parsing object: " + llvm::toString(Graph.takeError())));
            }
            for (jl::Block* B : (*Graph)->blocks())
            {
                for (const jl::Edge& E : B->edges())
                {
                    if (!isSupportedX86_64EdgeKind(E.getKind(), Batch.Target.os()))
                    {
                        return std::unexpected(makeLoaderErr(Obj.DisplayName, "unsupported relocation kind in JITLink graph"));
                    }
                }
            }
            for (jl::Symbol* Sym : (*Graph)->defined_symbols())
            {
                if (Sym->hasName() && Sym->getScope() != jl::Scope::Local)
                {
                    Names.emplace((*Sym->getName()).str());
                }
            }
        }
        std::vector<SymbolKey> Symbols;
        Symbols.reserve(Names.size());
        for (const auto& Name : Names)
        {
            Symbols.push_back(SymbolKey{Name});
        }
        return Symbols;
    }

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
