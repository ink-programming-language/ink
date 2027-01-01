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
#include <deque>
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

#if defined(_WIN32) && defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64))
extern "C" void __chkstk(void);
#endif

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
#define INK_RUNTIME_API(ReturnType, Name, Params) Reg(#Name, &Name);
#include "ink/runtime/runtime_api.def"
#undef INK_RUNTIME_API
#define INK_TASK_API(ReturnType, Name, Params) Reg(#Name, &Name);
#include "ink/runtime/task_api.def"
#undef INK_TASK_API
#define INK_PAL_API(ReturnType, Name, Params) Reg(#Name, &Name);
#include "ink/runtime/pal_api.def"
#undef INK_PAL_API
            Reg("memcpy", &std::memcpy);
            Reg("memmove", &std::memmove);
            Reg("memset", &std::memset);
            Reg("memcmp", &std::memcmp);
            Reg("malloc", &std::malloc);
            Reg("free", &std::free);
            Reg("abort", &std::abort);
#if defined(_WIN32)
            // MSVC COFF objects reference _fltused when floating-point instructions are used and __chkstk for >4 KiB stack frames.
            static int FltUsedMarker = 0;
            Syms.emplace("_fltused", reinterpret_cast<std::uintptr_t>(&FltUsedMarker));
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64))
            Syms.emplace("__chkstk", reinterpret_cast<std::uintptr_t>(&__chkstk));
#endif
#endif
            return Syms;
        }

        struct PublishedSnapshot
        {
                target::TargetContext Target = target::TargetContext::native();
                std::shared_ptr<const PublishedSnapshot> PreviousBatch;
                std::shared_ptr<inkmeta::PackageStoreRegistry> PinnedPackages;
                std::shared_ptr<jl::InProcessMemoryManager> MemMgr;
                std::vector<jl::JITLinkMemoryManager::FinalizedAlloc> Allocations;
                // Persistent pointer slots for Windows COFF __imp_* indirect imports (deque guarantees stable element addresses).
                std::deque<void*> ImportSlots;
                std::unordered_map<std::string, std::uintptr_t> SymbolTable;
                std::unordered_set<std::string> ExecutedInitHooks;
                std::unordered_set<std::string> RegisteredStaticExits;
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

        struct DeferredBatchLookup
        {
                jl::JITLinkContext::LookupMap Symbols;
                std::unique_ptr<jl::JITLinkAsyncLookupContinuation> Continuation;
        };

        class StagingJITLinkContext final : public jl::JITLinkContext
        {
            public:
                StagingJITLinkContext(jl::InProcessMemoryManager& MemMgr, std::unordered_set<std::string> ExternalizeWeakNames, const std::unordered_map<std::string, std::uintptr_t>& ExistingSymbols, std::unordered_map<std::string, std::uintptr_t>& OutBatchSymbols, std::vector<DeferredBatchLookup>& PendingLookups, std::vector<jl::JITLinkMemoryManager::FinalizedAlloc>& OutAllocs, std::string& OutError, bool& OutSucceeded, bool& OutFailed, target::TargetOS TargetOS)
                    : jl::JITLinkContext(nullptr),
                      MemMgr(MemMgr),
                      ExternalizeWeakNames(std::move(ExternalizeWeakNames)),
                      ExistingSymbols(ExistingSymbols),
                      OutBatchSymbols(OutBatchSymbols),
                      PendingLookups(PendingLookups),
                      OutAllocs(OutAllocs),
                      OutError(OutError),
                      OutSucceeded(OutSucceeded),
                      OutFailed(OutFailed),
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
                    OutFailed = true;
                }

                llvm::Error modifyPassConfig(jl::LinkGraph&, jl::PassConfiguration& Config) override
                {
                    Config.PrePrunePasses.push_back([this](jl::LinkGraph& Graph) -> llvm::Error
                                                    {
                                                        // Validate all relocations AND redirect duplicate shared/weak definitions to winning bindings!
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
                                                            if (Sym->getLinkage() == jl::Linkage::Weak && (ExistingSymbols.contains(Name) || ExternalizeWeakNames.contains(Name)))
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
                                                            // Promote COFF external CALL/JMP rel32 edges in executable sections to BranchPCRel32 so JITLink synthesizes 64-bit indirect jump stubs when host symbols reside >2 GiB away.
                                                            for (jl::Block* B : Graph.blocks())
                                                            {
                                                                if (B->isZeroFill() || (static_cast<unsigned>(B->getSection().getMemProt()) & static_cast<unsigned>(llvm::orc::MemProt::Exec)) == 0U)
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
                    PendingLookups.push_back(DeferredBatchLookup{Symbols, std::move(LC)});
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
                std::unordered_set<std::string> ExternalizeWeakNames;
                const std::unordered_map<std::string, std::uintptr_t>& ExistingSymbols;
                std::unordered_map<std::string, std::uintptr_t>& OutBatchSymbols;
                std::vector<DeferredBatchLookup>& PendingLookups;
                std::vector<jl::JITLinkMemoryManager::FinalizedAlloc>& OutAllocs;
                std::string& OutError;
                bool& OutSucceeded;
                bool& OutFailed;
                target::TargetOS TargetOSValue;
        };

        struct LoadedNativeArchive
        {
                std::string Path;
                std::unique_ptr<llvm::MemoryBuffer> Buffer;
                std::unique_ptr<llvm::object::Archive> Archive;
                std::unordered_set<std::uint64_t> LoadedMemberOffsets;
        };

        bool isAllocatorBridgeSymbolName(std::string_view Name) noexcept
        {
            return Name == "__ink_alloc" || Name == "__ink_free" || Name == "___ink_alloc" || Name == "___ink_free";
        }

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

            // 4. Load requested native libraries (shared libraries via DynamicLibrary, static archives via LLVMObject demand-loading).
            std::vector<LoadedNativeArchive> NativeArchives;
            {
                llvm::sys::DynamicLibrary::LoadLibraryPermanently(nullptr);
                for (const std::string& LibPath : Batch.NativeLibraries)
                {
                    auto BufOrErr = llvm::MemoryBuffer::getFile(LibPath);
                    if (BufOrErr && ((*BufOrErr)->getBuffer().starts_with("!<arch>\n") || (*BufOrErr)->getBuffer().starts_with("!<thin>\n")))
                    {
                        auto ArchOrErr = llvm::object::Archive::create((*BufOrErr)->getMemBufferRef());
                        if (!ArchOrErr)
                        {
                            return std::unexpected(makeLoaderErr(LibPath, "failed opening static native archive: " + llvm::toString(ArchOrErr.takeError())));
                        }
                        NativeArchives.push_back(LoadedNativeArchive{LibPath, std::move(*BufOrErr), std::move(*ArchOrErr), {}});
                        continue;
                    }
                    if (!BufOrErr)
                    {
                        // Still try dynamic library search path (e.g. system shared library names).
                    }
                    std::string ErrMsg;
                    if (llvm::sys::DynamicLibrary::LoadLibraryPermanently(LibPath.c_str(), &ErrMsg))
                    {
                        return std::unexpected(makeLoaderErr(LibPath, "failed loading native library: " + ErrMsg));
                    }
                }
            }

            // 6. Prepare LLVM JITLink memory manager, build ALL LinkGraphs (including demand-loaded static archive members),
            // and link them together so cross-object and mutual references resolve across the entire staged batch before finalization!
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

            struct StagedGraphEntry
            {
                    std::string DisplayName;
                    std::unique_ptr<jl::LinkGraph> Graph;
                    std::unordered_set<std::string> ExternalizeWeakNames;
            };
            std::vector<StagedGraphEntry> BatchGraphs;
            BatchGraphs.reserve(NewObjects.size());
            std::unordered_set<std::string> BatchStrongDefined;
            std::unordered_set<std::string> BatchWeakDefined;
            std::vector<std::string> ExternalWorklist;
            std::unordered_set<std::string> SeenExternalWork;

            auto IngestGraph = [&](std::string DisplayName, std::unique_ptr<jl::LinkGraph> Graph, bool FromArchive) -> std::expected<void, core::Diagnostic>
            {
                std::unordered_set<std::string> ToExternalize;
                for (jl::Symbol* Sym : Graph->defined_symbols())
                {
                    if (!Sym->hasName() || Sym->getScope() == jl::Scope::Local)
                    {
                        continue;
                    }
                    const std::string Name = (*Sym->getName()).str();
                    if (FromArchive && CandidateAllocPkg.has_value() && isAllocatorBridgeSymbolName(Name))
                    {
                        return std::unexpected(makeLoaderErr(DisplayName, "static archive member conflicts with active #[globalAllocator] bridge symbol '" + Name + "'"));
                    }
                    if (Sym->getLinkage() == jl::Linkage::Weak)
                    {
                        if (CommittedSyms.contains(Name) || BatchStrongDefined.contains(Name) || BatchWeakDefined.contains(Name))
                        {
                            ToExternalize.insert(Name);
                        }
                        else
                        {
                            BatchWeakDefined.insert(Name);
                        }
                    }
                    else
                    {
                        if (CommittedSyms.contains(Name) || BatchStrongDefined.contains(Name))
                        {
                            return std::unexpected(makeLoaderErr(DisplayName, "duplicate strong symbol definition '" + Name + "' across staged batch"));
                        }
                        BatchStrongDefined.insert(Name);
                    }
                }
                for (jl::Symbol* Ext : Graph->external_symbols())
                {
                    if (Ext->hasName())
                    {
                        const std::string Name = (*Ext->getName()).str();
                        if (SeenExternalWork.insert(Name).second)
                        {
                            ExternalWorklist.push_back(Name);
                        }
                    }
                }
                BatchGraphs.push_back(StagedGraphEntry{std::move(DisplayName), std::move(Graph), std::move(ToExternalize)});
                return {};
            };

            for (const auto& Obj : NewObjects)
            {
                auto GraphOrErr = jl::createLinkGraphFromObject(Obj.Buffer->getMemBufferRef(), SSP);
                if (!GraphOrErr)
                {
                    return std::unexpected(makeLoaderErr(Obj.DisplayName, "JITLink failed parsing object: " + llvm::toString(GraphOrErr.takeError())));
                }
                if (auto Ingested = IngestGraph(Obj.DisplayName, std::move(*GraphOrErr), false); !Ingested)
                {
                    return std::unexpected(std::move(Ingested.error()));
                }
            }

            // Iteratively demand-load referenced members from static archives in Batch.NativeLibraries.
            std::vector<std::unique_ptr<llvm::MemoryBuffer>> OwnedArchiveMemberBuffers;
            for (std::size_t WorkIdx = 0U; WorkIdx < ExternalWorklist.size(); ++WorkIdx)
            {
                const std::string SymName = ExternalWorklist[WorkIdx];
                if (CommittedSyms.contains(SymName) || BatchStrongDefined.contains(SymName) || BatchWeakDefined.contains(SymName))
                {
                    continue;
                }
                if (CandidateAllocPkg.has_value() && isAllocatorBridgeSymbolName(SymName))
                {
                    continue;
                }
                if (RuntimeSyms.contains(SymName) && !isAllocatorBridgeSymbolName(SymName))
                {
                    continue;
                }
                for (auto& Arch : NativeArchives)
                {
                    auto SymOrErr = Arch.Archive->findSym(SymName);
                    if (!SymOrErr)
                    {
                        return std::unexpected(makeLoaderErr(Arch.Path, "failed searching static archive symbol table: " + llvm::toString(SymOrErr.takeError())));
                    }
                    if (!SymOrErr->has_value())
                    {
                        continue;
                    }
                    const auto& Child = **SymOrErr;
                    const std::uint64_t Offset = Child.getChildOffset();
                    if (!Arch.LoadedMemberOffsets.insert(Offset).second)
                    {
                        break;
                    }
                    auto MemberName = Child.getName();
                    auto MemberBuf = Child.getBuffer();
                    if (!MemberName || !MemberBuf)
                    {
                        if (!MemberName)
                        {
                            llvm::consumeError(MemberName.takeError());
                        }
                        if (!MemberBuf)
                        {
                            llvm::consumeError(MemberBuf.takeError());
                        }
                        return std::unexpected(makeLoaderErr(Arch.Path, "failed reading archive member bytes for '" + SymName + "'"));
                    }
                    const std::string MemberDisplay = Arch.Path + "(" + MemberName->str() + ")";
                    auto CopyBuf = llvm::MemoryBuffer::getMemBufferCopy(*MemberBuf, MemberDisplay);
                    auto GraphOrErr = jl::createLinkGraphFromObject(CopyBuf->getMemBufferRef(), SSP);
                    if (!GraphOrErr)
                    {
                        return std::unexpected(makeLoaderErr(MemberDisplay, "JITLink failed parsing archive member: " + llvm::toString(GraphOrErr.takeError())));
                    }
                    OwnedArchiveMemberBuffers.push_back(std::move(CopyBuf));
                    if (auto Ingested = IngestGraph(MemberDisplay, std::move(*GraphOrErr), true); !Ingested)
                    {
                        return std::unexpected(std::move(Ingested.error()));
                    }
                    break;
                }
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

            struct GraphLinkStatus
            {
                    std::string DisplayName;
                    std::string Error;
                    bool Succeeded = false;
                    bool Failed = false;
            };
            std::vector<GraphLinkStatus> Statuses(BatchGraphs.size());
            std::vector<DeferredBatchLookup> PendingLookups;
            PendingLookups.reserve(BatchGraphs.size());

            // Phase 1+2: prune, allocate, and collect ALL defined symbol addresses across the batch before resolving externals.
            bool AnyPhase12Failed = false;
            std::string FirstPhase12Name;
            std::string FirstPhase12Err;
            for (std::size_t Idx = 0U; Idx < BatchGraphs.size(); ++Idx)
            {
                Statuses[Idx].DisplayName = BatchGraphs[Idx].DisplayName;
                auto Ctx = std::make_unique<StagingJITLinkContext>(*MemMgr, std::move(BatchGraphs[Idx].ExternalizeWeakNames), CommittedSyms, StagedSymbols, PendingLookups, StagedAllocs, Statuses[Idx].Error, Statuses[Idx].Succeeded, Statuses[Idx].Failed, Batch.Target.os());
                jl::link(std::move(BatchGraphs[Idx].Graph), std::move(Ctx));
                if (Statuses[Idx].Failed && !AnyPhase12Failed)
                {
                    AnyPhase12Failed = true;
                    FirstPhase12Name = Statuses[Idx].DisplayName;
                    FirstPhase12Err = Statuses[Idx].Error;
                }
            }

            if (AnyPhase12Failed)
            {
                for (auto& Pending : PendingLookups)
                {
                    Pending.Continuation->run(llvm::make_error<jl::JITLinkError>("batch link aborted"));
                }
                CleanupStagedAllocs();
                return std::unexpected(makeLoaderErr(FirstPhase12Name, FirstPhase12Err.empty() ? "JITLink phase 1/2 failed" : FirstPhase12Err));
            }

            // Phase 3+4: resolve every graph's external symbols against the complete batch symbol table + committed + runtime + host libs.
            std::deque<void*> StagedImportSlots;
            std::unordered_map<std::string, std::uintptr_t> StagedImportSlotAddrs;
            auto ResolveSymbolAddr = [&](const std::string& Name) -> std::uintptr_t
            {
                if (const auto It = CommittedSyms.find(Name); It != CommittedSyms.end())
                {
                    return It->second;
                }
                if (const auto It2 = StagedSymbols.find(Name); It2 != StagedSymbols.end())
                {
                    return It2->second;
                }
                if (!(CandidateAllocPkg.has_value() && isAllocatorBridgeSymbolName(Name)))
                {
                    if (const auto It3 = RuntimeSyms.find(Name); It3 != RuntimeSyms.end())
                    {
                        return It3->second;
                    }
                }
                if (void* HostPtr = llvm::sys::DynamicLibrary::SearchForAddressOfSymbol(Name); HostPtr != nullptr)
                {
                    return reinterpret_cast<std::uintptr_t>(HostPtr);
                }
                if (Batch.Target.os() == target::TargetOS::Windows && Name.starts_with("__imp_"))
                {
                    if (const auto SlotIt = StagedImportSlotAddrs.find(Name); SlotIt != StagedImportSlotAddrs.end())
                    {
                        return SlotIt->second;
                    }
                    const std::string Stripped = Name.substr(6U);
                    void* TargetPtr = nullptr;
                    if (const auto ItR = RuntimeSyms.find(Stripped); ItR != RuntimeSyms.end())
                    {
                        TargetPtr = reinterpret_cast<void*>(ItR->second);
                    }
                    else
                    {
                        TargetPtr = llvm::sys::DynamicLibrary::SearchForAddressOfSymbol(Stripped);
                    }
                    if (TargetPtr != nullptr)
                    {
                        // COFF __imp_* refers to an indirect pointer slot holding the target address (e.g. call qword ptr [rip + __imp_foo]).
                        StagedImportSlots.push_back(TargetPtr);
                        const std::uintptr_t SlotAddr = reinterpret_cast<std::uintptr_t>(&StagedImportSlots.back());
                        StagedImportSlotAddrs.emplace(Name, SlotAddr);
                        return SlotAddr;
                    }
                }
                return 0U;
            };

            bool LookupAborted = false;
            for (auto& Pending : PendingLookups)
            {
                if (LookupAborted)
                {
                    Pending.Continuation->run(llvm::make_error<jl::JITLinkError>("batch link aborted"));
                    continue;
                }
                jl::AsyncLookupResult Result;
                std::string UnresolvedName;
                for (const auto& [SymNamePtr, Flags] : Pending.Symbols)
                {
                    const std::string Name = (*SymNamePtr).str();
                    const std::uintptr_t Addr = ResolveSymbolAddr(Name);
                    if (Addr == 0U)
                    {
                        if (Flags == jl::SymbolLookupFlags::WeaklyReferencedSymbol)
                        {
                            Result[SymNamePtr] = orc::ExecutorSymbolDef();
                            continue;
                        }
                        UnresolvedName = Name;
                        break;
                    }
                    Result[SymNamePtr] = orc::ExecutorSymbolDef(orc::ExecutorAddr(Addr), llvm::JITSymbolFlags::Exported);
                }
                if (!UnresolvedName.empty())
                {
                    LookupAborted = true;
                    Pending.Continuation->run(llvm::make_error<jl::JITLinkError>("unresolved external symbol '" + UnresolvedName + "' during ProcessLoader link"));
                }
                else
                {
                    Pending.Continuation->run(std::move(Result));
                }
            }

            for (const auto& St : Statuses)
            {
                if (!St.Succeeded || St.Failed)
                {
                    CleanupStagedAllocs();
                    return std::unexpected(makeLoaderErr(St.DisplayName, St.Error.empty() ? "JITLink relocation failed" : St.Error));
                }
            }

            // 7. Compute incremental InitHookScheduler projection across CandidateReg (skipping already-executed hooks and already-registered static exits!).
            std::vector<inkmeta::PackageMetadataStore*> StorePtrs;
            StorePtrs.reserve(CandidateReg->stores().size());
            for (const auto& Store : CandidateReg->stores())
            {
                StorePtrs.push_back(Store.get());
            }
            auto PlanRes = inkmeta::ProgramLinkVerifier::scheduleProgramStartup(StorePtrs);
            if (!PlanRes)
            {
                CleanupStagedAllocs();
                if (const auto* Err = std::get_if<inkmeta::MetaError>(&PlanRes.error()))
                {
                    return std::unexpected(makeLoaderErr(Err->ArtifactPath.empty() ? std::string_view("startup") : std::string_view(Err->ArtifactPath), "failed reading startup manifest: " + Err->Message));
                }
                return std::unexpected(std::get<core::Diagnostic>(std::move(PlanRes.error())));
            }

            std::unordered_set<std::string> ExecutedHooks;
            std::unordered_set<std::string> RegisteredStaticExits;
            if (Baseline != nullptr)
            {
                ExecutedHooks = Baseline->ExecutedInitHooks;
                RegisteredStaticExits = Baseline->RegisteredStaticExits;
            }

            // Resolve every new static exit (storage + destructor) before registering or running any hook.
            using DropFnType = void (*)(void*);
            struct ResolvedStaticExit
            {
                    std::string Key;
                    void* StoragePtr = nullptr;
                    DropFnType DropFn = nullptr;
            };
            std::vector<ResolvedStaticExit> StaticExitsToRegister;
            auto LookupProgramSymbol = [&](const std::string& Name) -> std::uintptr_t
            {
                if (const auto Staged = StagedSymbols.find(Name); Staged != StagedSymbols.end())
                {
                    return Staged->second;
                }
                if (const auto Previous = CommittedSyms.find(Name); Previous != CommittedSyms.end())
                {
                    return Previous->second;
                }
                return 0U;
            };
            for (const auto& Exit : PlanRes->StaticExits)
            {
                std::string ExitKey = Exit.StorageSymbol;
                ExitKey.push_back('\0');
                ExitKey.append(Exit.DropSymbol);
                if (RegisteredStaticExits.contains(ExitKey))
                {
                    continue;
                }
                const std::uintptr_t StorageAddr = LookupProgramSymbol(Exit.StorageSymbol);
                const std::uintptr_t DropAddr = LookupProgramSymbol(Exit.DropSymbol);
                if (StorageAddr == 0U || DropAddr == 0U)
                {
                    CleanupStagedAllocs();
                    return std::unexpected(makeLoaderErr("ProcessLoader", "unresolved static exit symbol pair '" + Exit.StorageSymbol + "' / '" + Exit.DropSymbol + "'"));
                }
                StaticExitsToRegister.push_back(ResolvedStaticExit{std::move(ExitKey), reinterpret_cast<void*>(StorageAddr), reinterpret_cast<DropFnType>(DropAddr)});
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

            // Resolve the entire startup sequence before the first irreversible registration or user call.
            using InitFn = void (*)();
            std::vector<InitFn> Initializers;
            for (const std::string& HookSym : HooksToRun)
            {
                const std::uintptr_t Addr = LookupProgramSymbol(HookSym);
                if (Addr == 0U)
                {
                    CleanupStagedAllocs();
                    return std::unexpected(makeLoaderErr("ProcessLoader", "unresolved startup hook '" + HookSym + "'"));
                }
                Initializers.push_back(reinterpret_cast<InitFn>(Addr));
            }
            for (const auto& Exit : StaticExitsToRegister)
            {
                __ink_register_global_dtor(Exit.StoragePtr, Exit.DropFn);
                RegisteredStaticExits.insert(Exit.Key);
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
            NextSnap->RegisteredStaticExits = std::move(RegisteredStaticExits);
            NextSnap->LoadedPackageKeys = std::move(NextLoadedKeys);
            NextSnap->GlobalAllocatorPackage = std::move(CandidateAllocPkg);
            NextSnap->GlobalAllocatorSymbol = std::move(CandidateAllocSym);

            NextSnap->PreviousBatch = Baseline;
            NextSnap->Allocations = std::move(StagedAllocs);
            NextSnap->ImportSlots = std::move(StagedImportSlots);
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
        __ink_exit_service_reset();

        {
            std::unique_lock<std::shared_mutex> Lock(Cb.SnapshotMutex);
            Cb.Snapshot.reset();
            Cb.Initialized = false;
        }
        KeepAliveDuringDrain.reset();
        return {};
    }
} // namespace ink::toolchain::loader
