#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/testing/test_runner.h"

#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/package_compiler.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/subprocess.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_module.h"
#include "ink/inkmeta/inkmeta_serializer.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/runtime/trap_event.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/reflect/runtime_reflect_planner.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/toolchain/docgen/doc_builder.h"
#include "ink/toolchain/driver/compiler_driver.h"
#include "ink/toolchain/driver/program_linker.h"
#include "ink/toolchain/workspace/build_scheduler.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::testing
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr std::uint32_t MaxKnownTrapCode = []() constexpr noexcept
        {
            std::uint32_t MaxCode = 0U;
#define INK_TRAP_CODE(Name, CName, Code, Spelling)  \
    if (static_cast<std::uint32_t>(Code) > MaxCode) \
    {                                               \
        MaxCode = static_cast<std::uint32_t>(Code); \
    }
#include "ink/core/support/trap_codes.def"
#undef INK_TRAP_CODE
            return MaxCode;
        }();

        void appendPreprocConfigEntries(const frontend::preprocessor::PreprocessorStandardOptions& PreprocOpts, std::vector<driver::DriverConfigEntry>& Out)
        {
            for (const auto& [K, V] : PreprocOpts.ConfigEntries)
            {
                driver::DriverConfigEntry Entry;
                Entry.Key = K;
                if (const auto* B = std::get_if<bool>(&V.Storage))
                {
                    Entry.Value = *B;
                }
                else if (const auto* I = std::get_if<std::int64_t>(&V.Storage))
                {
                    Entry.Value = *I;
                }
                else if (const auto* S = std::get_if<std::string>(&V.Storage))
                {
                    Entry.Value = *S;
                }
                Out.push_back(std::move(Entry));
            }
        }

        std::expected<void, core::Diagnostic> ensureTestDirectory(const fs::path& Directory)
        {
            std::error_code Ec;
            fs::create_directories(Directory, Ec);
            if (Ec)
            {
                INK_TRY_ASSIGN(const auto Path, cli::formatPath(Directory));
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, Path, "failed to create test directory: " + Ec.message()));
            }
            return {};
        }

        std::string sanitizePackageSegment(std::string_view Input)
        {
            std::string Out;
            Out.reserve(Input.size());
            for (const unsigned char Ch : Input)
            {
                if ((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_')
                {
                    Out.push_back(static_cast<char>(Ch));
                }
                else
                {
                    Out.push_back('_');
                }
            }
            if (Out.empty() || (Out[0] >= '0' && Out[0] <= '9'))
            {
                Out.insert(Out.begin(), '_');
            }
            return Out;
        }

        std::string deriveUniquePackageName(std::string_view Base, std::unordered_set<std::string>& Reserved)
        {
            const std::string Clean = sanitizePackageSegment(Base);
            if (Reserved.insert(Clean).second)
            {
                return Clean;
            }
            for (std::uint32_t Suffix = 1U;; ++Suffix)
            {
                const std::string Candidate = Clean + "_" + std::to_string(Suffix);
                if (Reserved.insert(Candidate).second)
                {
                    return Candidate;
                }
            }
        }

        bool matchesFilters(std::string_view Name, std::span<const std::string> Filters, bool Exact)
        {
            if (Filters.empty())
            {
                return true;
            }
            for (const auto& F : Filters)
            {
                if (Exact)
                {
                    if (Name == F)
                    {
                        return true;
                    }
                }
                else
                {
                    if (Name.find(F) != std::string_view::npos)
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        bool suiteEnabledForKind(const TestRunRequest& Req, workspace::TestGraphKind Kind) noexcept
        {
            switch (Kind)
            {
            case workspace::TestGraphKind::Unit:
                return Req.RunUnit;
            case workspace::TestGraphKind::Integration:
                return Req.RunIntegration;
            case workspace::TestGraphKind::DocTest:
                return Req.RunDocTests;
            case workspace::TestGraphKind::CompileFailUi:
                return Req.RunCompileFailUi;
            }
            return false;
        }

        // Split an external runner command prefix (like "qemu-aarch64 -L /sysroot") into argv tokens.
        std::vector<std::string> splitRunnerPrefix(std::string_view Prefix)
        {
            std::vector<std::string> Tokens;
            std::string Current;
            bool InQuotes = false;
            for (std::size_t I = 0U; I < Prefix.size(); ++I)
            {
                const char Ch = Prefix[I];
                if (Ch == '"')
                {
                    InQuotes = !InQuotes;
                    continue;
                }
                if (!InQuotes && (Ch == ' ' || Ch == '\t'))
                {
                    if (!Current.empty())
                    {
                        Tokens.push_back(std::move(Current));
                        Current.clear();
                    }
                    continue;
                }
                Current.push_back(Ch);
            }
            if (!Current.empty())
            {
                Tokens.push_back(std::move(Current));
            }
            return Tokens;
        }

        core::SubprocessResult runTestChildProcess(const std::vector<std::string>& Argv, std::uint64_t TimeoutMillis, bool InheritStdout, bool InheritStderr)
        {
            core::SubprocessResult Out;
            if (Argv.empty())
            {
                Out.SpawnFailed = true;
                Out.ErrorMessage = "empty test command";
                return Out;
            }
            const auto ExePath = core::pathFromUtf8(Argv.front());
            if (!ExePath)
            {
                Out.SpawnFailed = true;
                Out.ErrorMessage = "invalid UTF-8 test executable path";
                return Out;
            }
            core::SubprocessOptions Opts;
            Opts.Executable = *ExePath;
            Opts.Args.assign(Argv.begin() + 1, Argv.end());
            Opts.ResolveInPath = Argv.front().find_first_of("/\\") == std::string::npos;
            Opts.CaptureStdout = !InheritStdout;
            Opts.CaptureStderr = !InheritStderr;
            Opts.CaptureExtraPipe = true;
#if INK_PLATFORM_WINDOWS
            Opts.ExtraPipeEnvVar = INK_TEST_EVENT_ENV_WIN;
            Opts.EnvOverrides.emplace_back(INK_TEST_EVENT_ENV_POSIX, std::nullopt);
#else
            Opts.ExtraPipeEnvVar = INK_TEST_EVENT_ENV_POSIX;
            Opts.EnvOverrides.emplace_back(INK_TEST_EVENT_ENV_WIN, std::nullopt);
#endif
            Opts.TimeoutMillis = TimeoutMillis;
            return core::runSubprocess(Opts);
        }

        // Evaluate child exit status + binary TRAP event channel per testing.md#测试进程事件.
        void evaluateChildOutcome(const core::SubprocessResult& Child, const TestCaseDescriptor& Desc, TestCaseOutcome& Out)
        {
            Out.CapturedStdout = Child.Stdout;
            Out.CapturedStderr = Child.Stderr;

            if (Child.SpawnFailed)
            {
                Out.Status = TestStatus::Crashed;
                Out.FailureSummary = Child.ErrorMessage;
                return;
            }
            if (Child.TimedOut)
            {
                Out.Status = TestStatus::TimedOut;
                Out.FailureSummary = "test process timed out";
                return;
            }

            // Parse strict 8-byte binary event packet: 'T','R','A','P' + little-endian uint32_t TrapKind.
            const bool HasAnyEventBytes = !Child.ExtraPipeBytes.empty();
            std::optional<std::uint32_t> ValidTrapCode;
            bool EventMalformed = false;
            if (HasAnyEventBytes)
            {
                if (Child.ExtraPipeBytes.size() == INK_TRAP_EVENT_PACKET_BYTES && Child.ExtraPipeBytes[0] == INK_TRAP_EVENT_MAGIC_0 && Child.ExtraPipeBytes[1] == INK_TRAP_EVENT_MAGIC_1 && Child.ExtraPipeBytes[2] == INK_TRAP_EVENT_MAGIC_2 && Child.ExtraPipeBytes[3] == INK_TRAP_EVENT_MAGIC_3)
                {
                    const std::uint32_t Reason = static_cast<std::uint32_t>(Child.ExtraPipeBytes[4]) | (static_cast<std::uint32_t>(Child.ExtraPipeBytes[5]) << 8U) | (static_cast<std::uint32_t>(Child.ExtraPipeBytes[6]) << 16U) | (static_cast<std::uint32_t>(Child.ExtraPipeBytes[7]) << 24U);
                    if (Reason <= MaxKnownTrapCode)
                    {
                        ValidTrapCode = Reason;
                    }
                    else
                    {
                        EventMalformed = true;
                    }
                }
                else
                {
                    EventMalformed = true;
                }
            }

            if (EventMalformed)
            {
                Out.Status = TestStatus::Failed;
                Out.FailureSummary = "corrupt or duplicate binary test trap event (" + std::to_string(Child.ExtraPipeBytes.size()) + " bytes)";
                return;
            }

            if (ValidTrapCode.has_value())
            {
                Out.TrapReason = *ValidTrapCode;
                if (Child.ExitCode == 0)
                {
                    Out.Status = TestStatus::Failed;
                    Out.FailureSummary = "contradictory trap event with zero exit code";
                    return;
                }
                if (Desc.ExpectTrap)
                {
                    Out.Status = TestStatus::Passed;
                }
                else
                {
                    Out.Status = TestStatus::Failed;
                    Out.FailureSummary = "unexpected runtime trap (code=" + std::to_string(*ValidTrapCode) + ")";
                }
                return;
            }

            if (Child.ExitCode == 0)
            {
                if (Desc.ExpectTrap)
                {
                    Out.Status = TestStatus::Failed;
                    Out.FailureSummary = "expected runtime trap, but test exited normally with code 0";
                }
                else
                {
                    Out.Status = TestStatus::Passed;
                }
            }
            else
            {
                Out.Status = TestStatus::Failed;
                if (Desc.ExpectTrap)
                {
                    Out.FailureSummary = "expected runtime trap event, but test exited with code " + std::to_string(Child.ExitCode) + " without valid TRAP event";
                }
                else
                {
                    Out.FailureSummary = "test process exited with non-zero code " + std::to_string(Child.ExitCode);
                }
            }
        }

        core::Diagnostic metaErrToDiag(const inkmeta::MetaError& Err)
        {
            return inkmeta::metaErrorToDiagnostic(Err);
        }

        // Synthesize and link an independent executable root harness package for a unit-test package.
        // Verifies every UnitDispatchSymbol against the pinned unit-test .inkmeta RuntimeSymbol table and resolves WireEntityRef directly.
        std::expected<std::string, core::Diagnostic> buildUnitTestHarness(const workspace::WorkspaceGraph& Graph, const workspace::ArtifactCacheStore& Cache, const workspace::BuildPlanOptions& PlanOpts, const std::string& OwnerPackageName, const std::string& UnitMetaPath, const std::vector<std::pair<std::string, std::string>>& TransitiveDepMetas, std::span<const TestCaseDescriptor> AllUnitCases, core::DiagnosticEngine& Diagnostics)
        {
            INK_TRY_ASSIGN(const auto CacheRoot, cli::parsePath(Cache.cacheRootDir()));
            const fs::path HarnessDir = CacheRoot / "test-harnesses" / sanitizePackageSegment(OwnerPackageName);
            INK_TRY(ensureTestDirectory(HarnessDir));

            // 1. Mount pinned unit-test package and its full dependency closure into a single PackageStoreRegistry.
            auto Registry = std::make_unique<inkmeta::PackageStoreRegistry>();
            std::vector<driver::LinkPackageInput> LinkInputs;
            std::unordered_set<std::string> LoadedNames;

            auto LoadDep = [&](const std::string& PkgName, const std::string& MetaPath) -> std::expected<inkmeta::PackageMetadataStore*, core::Diagnostic>
            {
                if (!LoadedNames.insert(PkgName).second)
                {
                    return Registry->findPackage(PkgName);
                }
                auto Res = Registry->loadAndRegisterPackage(PkgName, MetaPath);
                if (!Res)
                {
                    return std::unexpected(metaErrToDiag(Res.error()));
                }
                LinkInputs.push_back({PkgName, MetaPath});
                return *Res;
            };

            if (Graph.Sysroot.has_value())
            {
                for (const auto& [StdName, StdPath] : Graph.Sysroot->StdPackages)
                {
                    INK_TRY_ASSIGN(const auto StdMetadata, cli::formatPath(StdPath));
                    INK_TRY(LoadDep(StdName, StdMetadata));
                }
            }
            for (const auto& [DepName, DepPath] : TransitiveDepMetas)
            {
                if (auto R = LoadDep(DepName, DepPath); !R)
                {
                    return std::unexpected(std::move(R.error()));
                }
            }
            auto OwnerStoreRes = LoadDep(OwnerPackageName, UnitMetaPath);
            if (!OwnerStoreRes)
            {
                return std::unexpected(std::move(OwnerStoreRes.error()));
            }
            inkmeta::PackageMetadataStore* OwnerStore = *OwnerStoreRes;
            if (auto WireRes = Registry->wireAndVerifyAllDependencies(); !WireRes)
            {
                return std::unexpected(metaErrToDiag(WireRes.error()));
            }

            // 2. Verify every required UnitDispatchSymbol in OwnerStore's RuntimeSymbol table.
            auto SymsRes = OwnerStore->readAllRuntimeSymbols();
            if (!SymsRes)
            {
                return std::unexpected(metaErrToDiag(SymsRes.error()));
            }
            std::unordered_map<std::string, inkmeta::DecodedRuntimeSymbol> RuntimeSymByName;
            for (const auto& Sym : *SymsRes)
            {
                RuntimeSymByName.emplace(Sym.MangledSymbolName, Sym);
            }

            // 3. Create harness SemaSession and resolve each WireEntityRef -> DefId directly.
            core::SourceManager HarnessSources;
            core::CollectingDiagnosticConsumer LocalSink;
            core::DiagnosticEngine HarnessDiag(HarnessSources);
            core::ScopedDiagnosticConsumer SubDiag(HarnessDiag, LocalSink);

            const std::string HarnessPkgName = "__ink_unit_harness_" + sanitizePackageSegment(OwnerPackageName);
            frontend::FrontendContext HarnessFrontend(HarnessSources, HarnessDiag);
            sema::SemaContext SemaCtx(HarnessFrontend, core::SemaConfigLimits{}, sema::LintRegistry::defaultInstance());
            sema::SemaSessionOptions SessOpts;
            SessOpts.CurrentPackageName = HarnessPkgName;
            SessOpts.PackageSemVer = "0.0.0";
            SessOpts.IsExecutableRoot = true;
            SessOpts.Mode = OwnerStore->manifest().Mode;
            sema::SemaSession Session(SemaCtx, Graph.EffectiveTarget.Target, std::move(SessOpts));

            // Attach all loaded dependency modules into harness session so WireEntityRef resolution and well-known items hydrate cleanly.
            for (const auto& Inp : LinkInputs)
            {
                if (inkmeta::PackageMetadataStore* DepStore = Registry->findPackage(Inp.PackageName); DepStore != nullptr)
                {
                    if (auto Att = DepStore->attachModulesToSession(Session); !Att)
                    {
                        return std::unexpected(metaErrToDiag(Att.error()));
                    }
                    if (Inp.PackageName == "std.builtin" || Inp.PackageName == "std.core")
                    {
                        static_cast<void>(DepStore->hydrateWellKnownItems(Session, Session.wellKnownItems()));
                    }
                }
            }

            const hir::TypeId U32Type = hir::TypeTable::builtin(hir::BuiltinType::U32);
            const hir::TypeId I32Type = hir::TypeTable::builtin(hir::BuiltinType::I32);
            const hir::TypeId UsizeType = hir::TypeTable::builtin(hir::BuiltinType::USize);
            const hir::TypeId BoolType = hir::TypeTable::builtin(hir::BuiltinType::Bool);
            const hir::TypeId VoidType = hir::TypeTable::builtin(hir::BuiltinType::Void);
            const hir::TypeId StringType = Session.typeTable().builtinString();
            const hir::TypeId SliceStringType = Session.typeTable().internSlice(StringType, hir::Qualifier::Const);

            std::unordered_map<std::string, hir::DefId> ResolvedDispatchDefs;
            for (const auto& Case : AllUnitCases)
            {
                if (ResolvedDispatchDefs.contains(Case.UnitDispatchSymbol))
                {
                    continue;
                }
                const auto SymIt = RuntimeSymByName.find(Case.UnitDispatchSymbol);
                if (SymIt == RuntimeSymByName.end() || SymIt->second.SymbolKind != "Function")
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, Case.UnitDispatchSymbol, "unit test dispatch symbol missing from pinned package metadata"));
                }
                auto ResolvedDef = OwnerStore->resolveWireEntityRef(Session, SymIt->second.Entity);
                if (!ResolvedDef || !ResolvedDef->valid())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, Case.UnitDispatchSymbol, "failed to resolve unit test dispatch EntityRef"));
                }
                auto FnDetailRes = Session.getFunctionDetail(*ResolvedDef);
                if (!FnDetailRes || *FnDetailRes == nullptr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, Case.UnitDispatchSymbol, "failed to load unit test dispatch function signature"));
                }
                const auto& Sig = (*FnDetailRes)->Signature.CanonicalSig;
                if (Sig.Abi != hir::AbiKind::Ink || Sig.Params.size() != 1U || Sig.Params[0].Type != U32Type || Sig.ReturnType != VoidType)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, Case.UnitDispatchSymbol, "unit test dispatch signature mismatch; expected func(u32) -> void"));
                }
                ResolvedDispatchDefs.emplace(Case.UnitDispatchSymbol, *ResolvedDef);
            }

            // 4. Register synthetic root module for harness and construct `func main(args: slice[string]) -> i32`.
            INK_TRY_ASSIGN(const auto HarnessSourcePath, cli::formatPath(HarnessDir / "harness.ink"));
            auto SynthSrc = HarnessSources.tryAddSource(HarnessSourcePath, "// synthesized unit test harness\n");
            if (!SynthSrc)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, HarnessPkgName, "failed to register synthetic harness source"));
            }
            auto ModIdRes = Session.registerSourceModule(HarnessPkgName, HarnessPkgName, HarnessSourcePath, false, *SynthSrc, nullptr);
            if (!ModIdRes)
            {
                return std::unexpected(std::move(ModIdRes.error()));
            }
            const sema::ModuleId HarnessModId = *ModIdRes;
            const auto* SrcMod = Session.getSourceModule(HarnessModId);
            const sema::ScopeId RootScope = Session.nameResolver().createScope({}, HarnessModId, sema::ScopeKind::ModuleRoot, SrcMod->moduleDef());
            const_cast<sema::SourceModuleProvider*>(SrcMod)->setRootScope(RootScope);

            sema::SemDeclHeader MainHdr;
            MainHdr.Kind = sema::SemDeclKind::Function;
            MainHdr.Name = core::NamePool::instance().intern("main");
            MainHdr.Visibility = frontend::ast::VisibilityKind::Public;
            MainHdr.IsSynthesized = true;
            MainHdr.OwnerDef = SrcMod->moduleDef();
            MainHdr.LexicalScope = RootScope;
            MainHdr.Origin.Source = *SynthSrc;
            MainHdr.Origin.KeywordOriginModule = HarnessModId;
            MainHdr.ExpandedOrder = 1U;
            const hir::DefId MainDef = Session.allocateDefId(HarnessModId, MainHdr);
            sema::ScopeBindingEntry MainBind;
            MainBind.Def = MainDef;
            static_cast<void>(Session.nameResolver().declareSymbol(RootScope, MainHdr.Name, MainBind, *SynthSrc, {}));

            const std::array<hir::SemFuncParam, 1U> MainParams{hir::SemFuncParam{SliceStringType}};
            sema::SemFunctionDetail MainDetail;
            MainDetail.Signature.CanonicalSig.Abi = hir::AbiKind::Ink;
            MainDetail.Signature.CanonicalSig.Spelling = frontend::ast::FuncTypeSpelling::Func;
            MainDetail.Signature.CanonicalSig.Params = Session.hirArena().copySlice(std::span<const hir::SemFuncParam>(MainParams));
            MainDetail.Signature.CanonicalSig.ReturnType = I32Type;
            sema::SemParamDetail ArgsParam;
            ArgsParam.Name = core::NamePool::instance().intern("args");
            ArgsParam.Type = SliceStringType;
            MainDetail.Signature.Params.push_back(ArgsParam);
            MainDetail.HasBody = true;
            Session.storeFunctionDetail(MainDef, MainDetail);

            // Build `main(args: slice[string]) -> i32` HIR body:
            //   if (args.len >= 2) {
            //       switch (args[1]) {
            //           case "0": dispatch0(ord0); return 0;
            //           ...
            //       }
            //   }
            //   return 1;
            hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
            hir::HirFunctionHeader FuncHdr;
            FuncHdr.OwnerDef = MainDef;
            FuncHdr.Signature = MainDetail.Signature.CanonicalSig;
            FuncHdr.Source = *SynthSrc;
            const hir::CleanupScopeId ParamScope = Builder.beginFunction(FuncHdr);
            Builder.setCurrentSource(*SynthSrc, {});

            hir::HirSlotDesc ArgsSlotDesc;
            ArgsSlotDesc.Kind = hir::LocalSlotKind::Param;
            ArgsSlotDesc.Name = ArgsParam.Name;
            ArgsSlotDesc.Type = SliceStringType;
            ArgsSlotDesc.DeclarationScope = ParamScope;
            const hir::LocalSlotId ArgsSlot = Builder.allocateSlot(ArgsSlotDesc);

            const hir::CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
            const std::uint32_t PtrBits = static_cast<std::uint32_t>(Graph.EffectiveTarget.Target.pointerByteWidth() * 8U);

            // args.len >= 1
            const std::array<std::uint32_t, 1U> SingleArgMap{0U};
            const hir::HirExpr* ArgsRefForLen = Builder.buildSlotRef(ArgsSlot, SliceStringType, hir::PlaceCategory::ConstPlace, {});
            hir::HirCallDesc LenCallDesc;
            LenCallDesc.Target = hir::HirIntrinsicCallTarget{hir::HirIntrinsicKind::SliceLength, std::monostate{}, SliceStringType, nullptr, {}, nullptr};
            const std::array<const hir::HirExpr*, 1U> LenArgs{ArgsRefForLen};
            LenCallDesc.OrderedEvalArgs = LenArgs;
            LenCallDesc.ParamToEvalOrderMap = SingleArgMap;
            LenCallDesc.ResultType = UsizeType;
            const hir::HirExpr* LenExpr = Builder.buildCall(LenCallDesc);
            const hir::ConstValId OneLenConst = Session.constValPool().intern(sema::ComptimeValue::makeUnsignedInt(UsizeType, *core::IntegerBits::fromUnsigned(PtrBits, 1U)));
            const hir::HirExpr* OneLenExpr = Builder.buildConstVal(OneLenConst, UsizeType, hir::PlaceCategory::Rvalue, {});
            const hir::HirExpr* HasArgCond = Builder.buildBinaryArith(hir::HirBinaryOpKind::Ge, LenExpr, OneLenExpr, BoolType, {});

            // Then block: switch (args[0]) { case "<i>": DispatchDef(Ord); return 0; }
            const hir::CleanupScopeId ThenScope = Builder.pushCleanupScope(BodyScope);
            const hir::HirExpr* ArgsRefForIdx = Builder.buildSlotRef(ArgsSlot, SliceStringType, hir::PlaceCategory::ConstPlace, {});
            const hir::ConstValId ZeroIdxConst = Session.constValPool().intern(sema::ComptimeValue::makeUnsignedInt(UsizeType, *core::IntegerBits::fromUnsigned(PtrBits, 0U)));
            const hir::HirExpr* ZeroIdxExpr = Builder.buildConstVal(ZeroIdxConst, UsizeType, hir::PlaceCategory::Rvalue, {});
            const hir::HirExpr* SelectorExpr = Builder.buildArrayOrSliceIndex(ArgsRefForIdx, ZeroIdxExpr, StringType, hir::PlaceCategory::ConstPlace, hir::BoundsCheckMode::Unchecked, hir::PackedAccess::Aligned, {});

            const hir::ConstValId ZeroI32 = Session.constValPool().intern(sema::ComptimeValue::makeSignedInt(I32Type, *core::IntegerBits::fromSigned(32U, 0)));
            const hir::ConstValId OneI32 = Session.constValPool().intern(sema::ComptimeValue::makeSignedInt(I32Type, *core::IntegerBits::fromSigned(32U, 1)));

            std::vector<hir::HirSwitchPattern> AllPatterns(AllUnitCases.size());
            std::vector<hir::HirSwitchArm> SwitchArms;
            SwitchArms.reserve(AllUnitCases.size());

            for (std::size_t Idx = 0U; Idx < AllUnitCases.size(); ++Idx)
            {
                const auto& Case = AllUnitCases[Idx];
                const std::string CaseIdxStr = std::to_string(Idx);
                const hir::ConstValId StrConst = Session.constValPool().intern(sema::ComptimeValue::makeString(StringType, CaseIdxStr));
                AllPatterns[Idx] = hir::HirSwitchPattern{hir::SwitchPatternKind::SingleValue, StrConst, {}};

                const hir::CleanupScopeId ArmScope = Builder.pushCleanupScope(ThenScope);
                const hir::ConstValId OrdConst = Session.constValPool().intern(sema::ComptimeValue::makeUnsignedInt(U32Type, *core::IntegerBits::fromUnsigned(32U, Case.UnitOrdinal)));
                const hir::HirExpr* OrdArg = Builder.buildConstVal(OrdConst, U32Type, hir::PlaceCategory::Rvalue, {});
                const std::array<const hir::HirExpr*, 1U> CallArgs{OrdArg};
                hir::HirCallDesc DispatchCall;
                DispatchCall.Target = hir::HirDirectCallTarget{ResolvedDispatchDefs.at(Case.UnitDispatchSymbol), nullptr, nullptr};
                DispatchCall.OrderedEvalArgs = CallArgs;
                DispatchCall.ParamToEvalOrderMap = SingleArgMap;
                DispatchCall.ResultType = VoidType;
                const hir::HirExpr* CallExpr = Builder.buildCall(DispatchCall);
                const hir::HirStmt* CallStmt = Builder.buildExprStmt(CallExpr, {}, {});
                const hir::HirStmt* RetZero = Builder.buildReturn(ArmScope, Builder.buildConstVal(ZeroI32, I32Type, hir::PlaceCategory::Rvalue, {}), {}, {});
                const std::array<const hir::HirStmt*, 2U> ArmStmts{CallStmt, RetZero};
                const hir::HirBlockStmt* ArmBlock = Builder.buildBlock(ArmScope, ArmStmts, {});
                SwitchArms.push_back(hir::HirSwitchArm{std::span<const hir::HirSwitchPattern>(&AllPatterns[Idx], 1U), ArmBlock});
            }

            const hir::HirStmt* SwitchStmt = Builder.buildSwitch(ThenScope, {}, ThenScope, SelectorExpr, hir::SwitchDomainKind::String, hir::SwitchExhaustiveness::Partial, SwitchArms, nullptr, 1U, {});
            const std::array<const hir::HirStmt*, 1U> ThenStmts{SwitchStmt};
            const hir::HirBlockStmt* ThenBlock = Builder.buildBlock(ThenScope, ThenStmts, {});
            const hir::HirStmt* IfStmt = Builder.buildIf(HasArgCond, {}, ThenBlock, nullptr, {});
            const hir::HirStmt* FallbackRet = Builder.buildReturn(BodyScope, Builder.buildConstVal(OneI32, I32Type, hir::PlaceCategory::Rvalue, {}), {}, {});
            const std::array<const hir::HirStmt*, 2U> RootStmts{IfStmt, FallbackRet};
            const hir::HirBlockStmt* RootBlock = Builder.buildBlock(BodyScope, RootStmts, {});

            hir::MutableHirFuncBody MutableBody = Builder.sealBeforeFlow(RootBlock);
            const hir::HirFuncBody* FinalBody = Builder.finalizeAfterFlow(std::move(MutableBody));
            Session.registerLoweredBody({MainDef}, FinalBody);

            auto HarnessHirMod = std::make_unique<hir::HirModule>(HarnessModId.Index, HarnessPkgName);
            HarnessHirMod->addConcreteFunction(FinalBody);

            const std::array<sema::ModuleId, 1U> HarnessMods{HarnessModId};
            std::vector<std::unique_ptr<hir::HirModule>> HarnessHirList;
            HarnessHirList.push_back(std::move(HarnessHirMod));
            auto CompileOut = sema::SemaDriver::sealSyntheticPackage(Session, HarnessMods, std::move(HarnessHirList));
            if (!CompileOut.Succeeded)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, HarnessPkgName, "reachability failed for synthesized unit-test harness"));
            }

            // 5. Emit object file & .inkmeta for harness, then link executable with ProgramLinker!
            INK_TRY_ASSIGN(const auto HarnessObjPath, cli::formatPath(HarnessDir / (HarnessPkgName + (Graph.EffectiveTarget.Target.os() == target::TargetOS::Windows ? ".obj" : ".o"))));
            INK_TRY_ASSIGN(const auto HarnessMetaPath, cli::formatPath(HarnessDir / (HarnessPkgName + ".inkmeta")));
            INK_TRY_ASSIGN(const auto HarnessExePath, cli::formatPath(HarnessDir / (HarnessPkgName + (Graph.EffectiveTarget.Target.os() == target::TargetOS::Windows ? ".exe" : ""))));

            auto PubRes = inkmeta::PackagePublication::begin(HarnessMetaPath, HarnessObjPath);
            if (!PubRes)
            {
                return std::unexpected(metaErrToDiag(PubRes.error()));
            }

            codegen::BackendOptions BackOpts;
            BackOpts.Target = Graph.EffectiveTarget.Target;
            BackOpts.NormalizedTriple = Graph.EffectiveTarget.NormalizedTriple;
            BackOpts.OptLevel = PlanOpts.ProfileOptions.OptLevel.value_or(codegen::CodeGenOptLevel::O0);
            BackOpts.DebugInfo = PlanOpts.ProfileOptions.DebugInfo.value_or(codegen::DebugInfoLevel::None);
            BackOpts.RelocModel = PlanOpts.ProfileOptions.RelocModel.value_or(codegen::RelocModelKind::Default);
            BackOpts.CodeModel = PlanOpts.ProfileOptions.CodeModel.value_or(codegen::CodeModelKind::Small);

            codegen::BackendOutputPaths BackPaths;
            INK_TRY_ASSIGN(BackPaths.ObjectFilePath, cli::parsePath((*PubRes)->codeArtifactPath()));

            sema::TypeKeyEncoder TypeKeys(Session);
            if (!TypeKeys.prepareStableDeclKeys(HarnessMods))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, HarnessPkgName, "failed to prepare stable declaration keys for unit-test harness"));
            }
            sema::SymbolMangler Mangler(Session, TypeKeys);
            auto EmitRes = codegen::emitCheckedPackage(HarnessPkgName, Session, Mangler, CompileOut, BackOpts, BackPaths, &HarnessDiag);
            if (!EmitRes || !EmitRes->Succeeded)
            {
                return std::unexpected(EmitRes ? core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, HarnessPkgName, "failed to emit synthesized unit-test harness object") : std::move(EmitRes.error()));
            }

            inkmeta::InkMetaSerializer Serializer(Session, CompileOut, Mangler);
            auto SerRes = Serializer.emitPackageMetadata(HarnessPkgName, HarnessMods, **PubRes, inkmeta::CompanionArtifactKind::ObjectFile, EmitRes->BuildKey, {}, {}, EmitRes->GeneratedSymbols, EmitRes->RequiredCompilerSupport, {}, *Registry, nullptr);
            if (!SerRes)
            {
                return std::unexpected(metaErrToDiag(SerRes.error()));
            }

            LinkInputs.push_back({HarnessPkgName, HarnessMetaPath});
            driver::ProgramLinkRequest LinkReq;
            LinkReq.Kind = driver::LinkOutputKind::Executable;
            LinkReq.Target = Graph.EffectiveTarget;
            LinkReq.PinnedPackages = Registry.get();
            LinkReq.PreparedSysroot = Graph.Sysroot;
            LinkReq.DebugInfo = BackOpts.DebugInfo;
            LinkReq.OptLevel = BackOpts.OptLevel;
            LinkReq.RelocModel = BackOpts.RelocModel;
            LinkReq.CodeModel = BackOpts.CodeModel;
            LinkReq.ExplicitSysroot = PlanOpts.ExplicitSysroot;
            LinkReq.NativeToolchainPath = PlanOpts.NativeToolchainPath;
            LinkReq.ParticipatingPackages = std::move(LinkInputs);
            LinkReq.LinkerChoice = PlanOpts.LinkerChoice;
            LinkReq.OutputPath = HarnessExePath;
            LinkReq.Cancel = PlanOpts.Cancel;

            // Add owner package's native libraries/search dirs if any.
            for (const auto& N : Graph.Nodes)
            {
                for (const auto& Dir : N.Manifest.NativeSearchDirs)
                {
                    LinkReq.NativeSearchDirs.push_back(Dir);
                }
                for (const auto& Lib : N.Manifest.NativeLibraries)
                {
                    LinkReq.NativeLibraries.push_back(Lib);
                }
                for (const auto& Arg : N.Manifest.NativeLinkArgs)
                {
                    LinkReq.ExtraLinkerArgs.push_back(Arg);
                }
            }

            driver::ProgramLinker Linker(Diagnostics);
            auto LinkRes = Linker.linkProgram(LinkReq);
            if (!LinkRes)
            {
                return std::unexpected(std::move(LinkRes.error()));
            }
            if (LinkRes->Status == driver::LinkStatus::Cancelled)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, HarnessPkgName, "unit-test harness link cancelled"));
            }
            return HarnessExePath;
        }

        // Compile & link a single standalone executable test file (integration test or doc test) against pinned dependency .inkmetas.
        std::expected<std::string, core::Diagnostic> buildStandaloneTestExecutable(const workspace::WorkspaceGraph& Graph, const workspace::ArtifactCacheStore& Cache, const workspace::BuildPlanOptions& PlanOpts, const std::string& DerivedPkgName, const fs::path& SourceFilePath, const std::vector<std::pair<std::string, std::string>>& DepMetas, const std::vector<std::string>& DirectDepNames, bool NoCore, const frontend::preprocessor::PreprocessorStandardOptions& PreprocOpts, core::DiagnosticEngine& Diagnostics)
        {
            INK_TRY_ASSIGN(const auto CacheRoot, cli::parsePath(Cache.cacheRootDir()));
            const fs::path OutDir = CacheRoot / "test-bins" / sanitizePackageSegment(DerivedPkgName);
            INK_TRY(ensureTestDirectory(OutDir));

            const fs::path ExePath = OutDir / (DerivedPkgName + (Graph.EffectiveTarget.Target.os() == target::TargetOS::Windows ? ".exe" : ""));
            const fs::path MetaPath = OutDir / (DerivedPkgName + ".inkmeta");

            driver::DriverCompileRequest Req;
            Req.InputFiles.push_back(SourceFilePath);
            Req.OutputFile = ExePath;
            Req.OutputInkMetaFile = MetaPath;
            Req.PackageName = DerivedPkgName;
            Req.PackageSemVer = "0.0.0";
            Req.BootstrapMode = NoCore ? driver::DriverBootstrapMode::NoCore : driver::DriverBootstrapMode::Normal;
            Req.OutputCrateType = driver::CrateType::Bin;
            Req.HasExplicitCrateType = true;
            Req.EmitKinds.push_back(driver::EmitKind::Link);
            Req.Features = PreprocOpts.FeatureEntries;
            appendPreprocConfigEntries(PreprocOpts, Req.ConfigEntries);
            std::unordered_set<std::string> DirectSet(DirectDepNames.begin(), DirectDepNames.end());
            for (const auto& [PkgName, Path] : DepMetas)
            {
                driver::DriverExternDep Dep;
                Dep.PackageName = PkgName;
                INK_TRY_ASSIGN(Dep.InkMetaPath, cli::parsePath(Path));
                Dep.IsDirect = DirectSet.contains(PkgName);
                Req.ExternDeps.push_back(std::move(Dep));
            }
            Req.TargetInput.Triple = Graph.EffectiveTarget.NormalizedTriple;
            Req.OptLevel = PlanOpts.ProfileOptions.OptLevel.value_or(codegen::CodeGenOptLevel::O0);
            Req.DebugInfo = PlanOpts.ProfileOptions.DebugInfo.value_or(codegen::DebugInfoLevel::None);
            Req.RelocModel = PlanOpts.ProfileOptions.RelocModel.value_or(codegen::RelocModelKind::Default);
            Req.CodeModel = PlanOpts.ProfileOptions.CodeModel.value_or(codegen::CodeModelKind::Small);
            if (!PlanOpts.ExplicitSysroot.empty())
            {
                INK_TRY_ASSIGN(Req.ExplicitSysroot, cli::parsePath(PlanOpts.ExplicitSysroot));
            }
            else if (Graph.Sysroot.has_value())
            {
                Req.ExplicitSysroot = Graph.Sysroot->RootDir;
            }
            if (PlanOpts.NativeToolchainPath.has_value())
            {
                INK_TRY_ASSIGN(Req.NativeToolchainPath, cli::parsePath(*PlanOpts.NativeToolchainPath));
            }
            Req.LinkerChoice = PlanOpts.LinkerChoice;
            Req.Cancel = PlanOpts.Cancel;
            Req.ExecutablePath = PlanOpts.ExecutablePath;
            Req.EnableIncremental = false;

            core::SourceManager LocalSources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine LocalDiag(LocalSources);
            core::ScopedDiagnosticConsumer Sub(LocalDiag, Collector);

            driver::CompilerDriver Driver(LocalSources, LocalDiag);
            auto Exec = Driver.compile(Req);
            if (!Exec.Succeeded)
            {
                for (const auto& D : Collector.takeDiagnostics())
                {
                    Diagnostics.report(D);
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, DerivedPkgName, "failed to compile standalone test executable"));
            }
            return cli::formatPath(ExePath);
        }
    } // namespace

    std::expected<std::vector<UiCaseInput>, core::Diagnostic> buildUiCaseInputsFromGraph(const workspace::WorkspaceGraph& Graph, const workspace::ArtifactCacheStore& Cache, const workspace::BuildPlanOptions& Options)
    {
        std::vector<UiCaseInput> Out;
        for (const auto& Spec : Graph.TestGraphs)
        {
            if (Spec.Kind != workspace::TestGraphKind::CompileFailUi || Spec.Graph == nullptr)
            {
                continue;
            }
            const auto& SubGraph = *Spec.Graph;
            const auto OwnerOpt = SubGraph.findNode(Spec.OwnerPackageName);
            if (!OwnerOpt)
            {
                continue;
            }
            const workspace::PackageNode& Owner = SubGraph.Nodes[*OwnerOpt];
            auto Check = workspace::makeCheckRequest(SubGraph, Owner, Options, {}, false, SubGraph.Sysroot);
            if (!Check)
            {
                return std::unexpected(std::move(Check.error()));
            }
            const auto& PreprocOpts = *Check->Preprocessor;
            for (const auto& Group : Owner.UiGroups)
            {
                UiCaseInput Case;
                Case.Descriptor.PackageName = Owner.Manifest.Name;
                Case.Descriptor.CanonicalTestName = Owner.Manifest.Name + "::ui::" + Group.PackageName;
                Case.Descriptor.Kind = TestSuiteKind::CompileFailUi;
                if (!Group.SourceFiles.empty())
                {
                    Case.Descriptor.SourcePath = Group.SourceFiles.front();
                }

                Case.Compile.PackageName = Group.PackageName;
                Case.Compile.PackageSemVer = "0.0.0";
                Case.Compile.VerifyDiagnostics = true;
                Case.Compile.EnableIncremental = false;
                Case.Compile.BootstrapMode = Owner.BootstrapMode;
                Case.Compile.TargetInput.Triple = SubGraph.EffectiveTarget.NormalizedTriple;
                if (!Options.ExplicitSysroot.empty())
                {
                    INK_TRY_ASSIGN(Case.Compile.ExplicitSysroot, cli::parsePath(Options.ExplicitSysroot));
                }
                else if (SubGraph.Sysroot.has_value())
                {
                    Case.Compile.ExplicitSysroot = SubGraph.Sysroot->RootDir;
                }
                Case.Compile.Features = PreprocOpts.FeatureEntries;
                appendPreprocConfigEntries(PreprocOpts, Case.Compile.ConfigEntries);

                for (const std::string& Src : Group.SourceFiles)
                {
                    INK_TRY_ASSIGN(auto SourcePath, cli::parsePath(Src));
                    Case.Compile.InputFiles.push_back(std::move(SourcePath));
                }
                // Directory UI group specifies explicit PackageRoot; single top-level file uses single-file mapping.
                if (Owner.UiRootDir.has_value() && Group.RootDir != *Owner.UiRootDir)
                {
                    INK_TRY_ASSIGN(Case.Compile.PackageRoot, cli::parsePath(Group.RootDir));
                }

                // Wire dependency .inkmetas built by the CompileFailUi test graph closure (if present in cache).
                const std::string ProfileDir = SubGraph.EffectiveProfile.Name;
                for (const std::uint32_t DepIdx : SubGraph.TopologicalOrder)
                {
                    const workspace::PackageNode& DepNode = SubGraph.Nodes[DepIdx];
                    const std::string MetaPath = DepNode.PrebuiltInkMetaPath.has_value() ? *DepNode.PrebuiltInkMetaPath : Cache.packageInkMetaPath(DepNode, SubGraph.EffectiveTarget.NormalizedTriple, ProfileDir, false);
                    std::error_code Ec;
                    INK_TRY_ASSIGN(const auto NativeMeta, cli::parsePath(MetaPath));
                    if (fs::is_regular_file(NativeMeta, Ec) && !Ec)
                    {
                        driver::DriverExternDep Ext;
                        Ext.PackageName = DepNode.Manifest.Name;
                        Ext.InkMetaPath = NativeMeta;
                        Ext.IsDirect = (DepIdx == *OwnerOpt) || std::ranges::contains(Spec.DirectDepIndices, DepIdx) || std::ranges::contains(Owner.DirectDepIndices, DepIdx);
                        Case.Compile.ExternDeps.push_back(std::move(Ext));
                    }
                }

                Out.push_back(std::move(Case));
            }
        }
        std::sort(Out.begin(), Out.end(), [](const UiCaseInput& A, const UiCaseInput& B)
                  {
                      return A.Descriptor.CanonicalTestName < B.Descriptor.CanonicalTestName;
                  });
        return Out;
    }

    TestRunner::TestRunner(const workspace::WorkspaceGraph& Graph, workspace::ArtifactCacheStore& Cache, core::DiagnosticEngine& Diagnostics, const TestDiscoveryHook& Discovery, const docgen::DocCommentExtractor* Extractor)
        : Graph(Graph),
          Cache(Cache),
          Diagnostics(Diagnostics),
          Discovery(Discovery),
          Extractor(Extractor)
    {
    }

    std::expected<TestRunResult, core::Diagnostic> TestRunner::execute(const TestRunRequest& Request)
    {
        if (auto Ch = precheckTestChannels(Request); !Ch)
        {
            return std::unexpected(std::move(Ch.error()));
        }
        if (Request.RunCompileFailUi && !Request.UiCases.has_value())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, "ink-test --ui", "UI test cases were requested but UI discovery input (UiCases) was not provided"));
        }

        // Track discovered cases, executable launchers, and UI compile requests.
        struct PlannedExecution
        {
                TestCaseDescriptor Descriptor;
                std::string ExecutablePath;
                std::optional<std::string> UnitSelectorArg;
                std::optional<driver::DriverCompileRequest> UiCompileReq;
                bool IsDocTest = false;
                std::optional<DocTestSnippet> DocSnippet;
                std::uint32_t OwnerNodeIndex = 0U;
        };

        std::vector<PlannedExecution> Discovered;
        std::unordered_map<std::string, std::string> BuiltLibMetas;
        std::unordered_map<std::string, std::string> BuiltUnitMetas;

        // Build normal dependency/owner library closure once if Integration, DocTest, or CompileFailUi needs it.
        const bool NeedsNormalLibs = Request.RunIntegration || Request.RunDocTests;
        if (NeedsNormalLibs)
        {
            workspace::BuildPlanOptions LibPlan = Request.BuildOptions;
            LibPlan.CheckOnly = false;
            LibPlan.AllWorkspaceMembers = true;
            core::SourceManager BuildSources;
            core::CollectingDiagnosticConsumer BuildSink;
            core::DiagnosticEngine BuildDiag(BuildSources);
            core::ScopedDiagnosticConsumer SubBuild(BuildDiag, BuildSink);

            workspace::ParallelBuildScheduler Scheduler(Graph, Cache, BuildSources, BuildDiag);
            Scheduler.setSkipFinalLink(true);
            auto LibExec = Scheduler.execute(LibPlan);
            if (!LibExec)
            {
                return std::unexpected(std::move(LibExec.error()));
            }
            for (const auto& Out : LibExec->Outcomes)
            {
                if (!Out.Succeeded)
                {
                    for (const auto& D : BuildSink.takeDiagnostics())
                    {
                        Diagnostics.report(D);
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Out.PackageName, "failed to build library package for testing"));
                }
                if (!Out.IsExecutableRoot && !Out.OutputInkMetaPath.empty())
                {
                    BuiltLibMetas[Out.PackageName] = Out.OutputInkMetaPath;
                }
            }
            // Also include prebuilt-only nodes.
            for (const auto& Node : Graph.Nodes)
            {
                if (Node.PrebuiltInkMetaPath.has_value())
                {
                    BuiltLibMetas.try_emplace(Node.Manifest.Name, *Node.PrebuiltInkMetaPath);
                }
            }
        }

        // 1. UNIT TEST DISCOVERY & BUILD
        struct UnitPkgData
        {
                std::uint32_t OwnerNodeIndex = 0U;
                std::string OwnerPkgName;
                std::string UnitMetaPath;
                std::vector<std::pair<std::string, std::string>> TransitiveMetas;
                std::vector<TestCaseDescriptor> AllCases;
        };
        std::vector<UnitPkgData> UnitPackages;

        if (Request.RunUnit)
        {
            for (const auto& Spec : Graph.TestGraphs)
            {
                if (Spec.Kind != workspace::TestGraphKind::Unit || Spec.Graph == nullptr)
                {
                    continue;
                }
                const auto& UnitSubGraph = *Spec.Graph;
                const auto OwnerSubIdxOpt = UnitSubGraph.findNode(Spec.OwnerPackageName);
                if (!OwnerSubIdxOpt)
                {
                    continue;
                }
                const workspace::PackageNode& Owner = UnitSubGraph.Nodes[*OwnerSubIdxOpt];
                if (Owner.isPrebuilt())
                {
                    continue;
                }
                const std::uint32_t MainOwnerIdx = Graph.findNode(Spec.OwnerPackageName).value_or(0U);

                // Build dependency packages in UnitSubGraph (including dev-deps!) as normal libraries.
                std::vector<std::pair<std::string, std::string>> DepMetas;
                std::unordered_set<std::string> DirectDepNames;
                for (const std::uint32_t DepIdx : Owner.DirectDepIndices)
                {
                    DirectDepNames.insert(UnitSubGraph.Nodes[DepIdx].Manifest.Name);
                }
                for (const std::uint32_t ExtraIdx : Spec.DirectDepIndices)
                {
                    DirectDepNames.insert(UnitSubGraph.Nodes[ExtraIdx].Manifest.Name);
                }

                std::vector<std::uint32_t> NeededDeps;
                for (const std::uint32_t PIdx : UnitSubGraph.TopologicalOrder)
                {
                    if (PIdx == *OwnerSubIdxOpt)
                    {
                        continue;
                    }
                    const auto& DepNode = UnitSubGraph.Nodes[PIdx];
                    if (DepNode.PrebuiltInkMetaPath.has_value())
                    {
                        DepMetas.emplace_back(DepNode.Manifest.Name, *DepNode.PrebuiltInkMetaPath);
                    }
                    else if (const auto It = BuiltLibMetas.find(DepNode.Manifest.Name); It != BuiltLibMetas.end())
                    {
                        DepMetas.emplace_back(DepNode.Manifest.Name, It->second);
                    }
                    else
                    {
                        NeededDeps.push_back(PIdx);
                    }
                }
                if (!NeededDeps.empty())
                {
                    workspace::BuildPlanOptions DepPlan = Request.BuildOptions;
                    DepPlan.CheckOnly = false;
                    DepPlan.AllWorkspaceMembers = false;
                    DepPlan.SelectedPackages.clear();
                    for (const std::uint32_t DIdx : NeededDeps)
                    {
                        DepPlan.SelectedPackages.push_back(UnitSubGraph.Nodes[DIdx].Manifest.Name);
                    }
                    core::SourceManager DepSources;
                    core::CollectingDiagnosticConsumer DepSink;
                    core::DiagnosticEngine DepDiag(DepSources);
                    core::ScopedDiagnosticConsumer SubDep(DepDiag, DepSink);
                    workspace::ParallelBuildScheduler DepSched(UnitSubGraph, Cache, DepSources, DepDiag);
                    DepSched.setSkipFinalLink(true);
                    auto DepExec = DepSched.execute(DepPlan);
                    if (!DepExec)
                    {
                        return std::unexpected(std::move(DepExec.error()));
                    }
                    for (const auto& O : DepExec->Outcomes)
                    {
                        if (!O.Succeeded)
                        {
                            for (const auto& D : DepSink.takeDiagnostics())
                            {
                                Diagnostics.report(D);
                            }
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, O.PackageName, "failed to build unit-test dependency"));
                        }
                        if (!O.IsExecutableRoot && !O.OutputInkMetaPath.empty())
                        {
                            BuiltLibMetas[O.PackageName] = O.OutputInkMetaPath;
                        }
                    }
                    for (const std::uint32_t DIdx : NeededDeps)
                    {
                        const auto& Name = UnitSubGraph.Nodes[DIdx].Manifest.Name;
                        if (const auto It = BuiltLibMetas.find(Name); It != BuiltLibMetas.end())
                        {
                            DepMetas.emplace_back(Name, It->second);
                        }
                    }
                }

                // Now compile the owner package itself with `IsUnitTestBuild = true` (isolated unit-test cache paths!) and capture UnitDiscovery!
                class UnitSink final : public codegen::PackageOutputSink
                {
                    public:
                        explicit UnitSink(const TestDiscoveryHook& Hook)
                            : Hook(Hook)
                        {
                        }

                        bool onTokens(const frontend::tokenizer::TokenizedBuffer&) override
                        {
                            return true;
                        }

                        bool onPreprocessed(const frontend::preprocessor::PreprocessedBuffer&) override
                        {
                            return true;
                        }

                        bool onParsed(const frontend::parser::ParsedUnit&) override
                        {
                            return true;
                        }

                        bool onChecked(sema::SemaSession& Session, const sema::SemaCompileOutput&) override
                        {
                            std::vector<sema::ModuleId> PkgMods;
                            for (std::size_t I = 0U; I < Session.moduleCount(); ++I)
                            {
                                const sema::ModuleId Id{static_cast<std::uint32_t>(I)};
                                if (Session.getSourceModule(Id) != nullptr)
                                {
                                    PkgMods.push_back(Id);
                                }
                            }
                            DiscoveredCases = Hook.discoverUnitTests(Session, PkgMods);
                            return true;
                        }

                        void discardAttempt() noexcept override
                        {
                            DiscoveredCases.clear();
                        }

                        std::vector<TestCaseDescriptor> DiscoveredCases;

                    private:
                        const TestDiscoveryHook& Hook;
                };

                const std::string Triple = UnitSubGraph.EffectiveTarget.NormalizedTriple;
                const std::string ProfileName = UnitSubGraph.EffectiveProfile.Name;
                INK_TRY_ASSIGN(const auto CacheRoot, cli::parsePath(Cache.cacheRootDir()));
                const fs::path UnitCacheDir = CacheRoot / "unit-builds" / sanitizePackageSegment(Owner.Manifest.Name);
                INK_TRY(ensureTestDirectory(UnitCacheDir));
                INK_TRY_ASSIGN(const auto UnitMetaName, cli::parsePath(Owner.Manifest.Name + ".unit.inkmeta"));
                INK_TRY_ASSIGN(const auto UnitObjName, cli::parsePath(Owner.Manifest.Name + (UnitSubGraph.EffectiveTarget.Target.os() == target::TargetOS::Windows ? ".unit.obj" : ".unit.o")));
                INK_TRY_ASSIGN(const auto UnitMetaPath, cli::formatPath(UnitCacheDir / UnitMetaName));
                const auto UnitObjFile = UnitCacheDir / UnitObjName;
                INK_TRY_ASSIGN(const auto UnitObjPath, cli::formatPath(UnitObjFile));

                core::SourceManager UnitSources;
                core::CollectingDiagnosticConsumer UnitDiagSink;
                core::DiagnosticEngine UnitDiag(UnitSources);
                core::ScopedDiagnosticConsumer SubUnitDiag(UnitDiag, UnitDiagSink);
                frontend::FrontendContext Frontend(UnitSources, UnitDiag);

                UnitSink Sink(Discovery);
                codegen::PackageBuildOptions BuildOpts;
                BuildOpts.PackageName = Owner.Manifest.Name;
                BuildOpts.PackageSemVer = Owner.Manifest.Version.toString();
                BuildOpts.PackageRootDir = Owner.Manifest.RootDir;
                BuildOpts.SourceFilePaths = Owner.SourceFiles;
                auto Check = workspace::makeCheckRequest(UnitSubGraph, Owner, Request.BuildOptions, {}, false, UnitSubGraph.Sysroot);
                if (!Check)
                {
                    return std::unexpected(std::move(Check.error()));
                }
                for (const auto& SrcFile : Check->Node.SourceFiles)
                {
                    INK_TRY_ASSIGN(auto PhysicalPath, cli::formatPath(SrcFile.PhysicalPath));
                    BuildOpts.SourceInputs.push_back({std::move(PhysicalPath), SrcFile.CanonicalModulePath, SrcFile.IsDirectoryMod});
                }
                BuildOpts.Target = UnitSubGraph.EffectiveTarget.Target;
                BuildOpts.NormalizedTriple = Triple;
                BuildOpts.PreprocOptions = *Check->Preprocessor;
                BuildOpts.SessionOptions.CurrentPackageName = Owner.Manifest.Name;
                BuildOpts.SessionOptions.PackageSemVer = Owner.Manifest.Version.toString();
                BuildOpts.SessionOptions.PackageRootDir = Owner.Manifest.RootDir;
                BuildOpts.SessionOptions.IsExecutableRoot = false;
                BuildOpts.SessionOptions.IsUnitTestBuild = true;
                BuildOpts.SessionOptions.Mode = Owner.Manifest.NoCore ? sema::BootstrapMode::NoCore : sema::BootstrapMode::Normal;
                BuildOpts.SessionOptions.ComptimeFileRequest = {Owner.Manifest.ComptimeFileRequest.AllowComptimeAbsIo, Owner.Manifest.ComptimeFileRequest.AllowComptimeOutsideIo};
                for (const auto& [Pkg, Grant] : UnitSubGraph.BuildFileAccess)
                {
                    BuildOpts.SessionOptions.PackageFileAccess.emplace(Pkg, sema::PackageFilePermission{Grant.AllowComptimeAbsIo, Grant.AllowComptimeOutsideIo});
                }
                BuildOpts.SessionOptions.Cancel = Request.BuildOptions.Cancel;
                BuildOpts.Lints = sema::LintRegistry::defaultInstance();
                BuildOpts.EnableIncremental = false;
                BuildOpts.PublishPackage = !Request.ListOnly;
                BuildOpts.IntermediateOutputs = &Sink;
                BuildOpts.DebugInfo = Request.BuildOptions.ProfileOptions.DebugInfo.value_or(codegen::DebugInfoLevel::None);
                BuildOpts.OptLevel = Request.BuildOptions.ProfileOptions.OptLevel.value_or(codegen::CodeGenOptLevel::O0);
                BuildOpts.RelocModel = Request.BuildOptions.ProfileOptions.RelocModel.value_or(codegen::RelocModelKind::Default);
                BuildOpts.CodeModel = Request.BuildOptions.ProfileOptions.CodeModel.value_or(codegen::CodeModelKind::Small);
                BuildOpts.OutputInkMetaPath = UnitMetaPath;
                BuildOpts.OutputCodeArtifactPath = UnitObjPath;
                BuildOpts.BackendOutputs.ObjectFilePath = UnitObjFile;

                if (UnitSubGraph.Sysroot.has_value())
                {
                    for (const auto& [StdName, StdPath] : UnitSubGraph.Sysroot->StdPackages)
                    {
                        INK_TRY_ASSIGN(auto StdMetadata, cli::formatPath(StdPath));
                        BuildOpts.Dependencies.push_back({StdName, std::move(StdMetadata), StdName == "std.builtin" || StdName == "std.core"});
                    }
                }
                for (const auto& [DName, DPath] : DepMetas)
                {
                    BuildOpts.Dependencies.push_back({DName, DPath, DirectDepNames.contains(DName)});
                }

                codegen::PackageCompiler Compiler(Frontend);
                auto UnitBuildRes = Compiler.compilePackage(BuildOpts);
                if (!UnitBuildRes.Succeeded)
                {
                    for (const auto& D : UnitDiagSink.takeDiagnostics())
                    {
                        Diagnostics.report(D);
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Owner.Manifest.Name, "failed to compile unit-test package"));
                }

                UnitPkgData PkgData;
                PkgData.OwnerNodeIndex = MainOwnerIdx;
                PkgData.OwnerPkgName = Owner.Manifest.Name;
                PkgData.UnitMetaPath = UnitMetaPath;
                PkgData.TransitiveMetas = std::move(DepMetas);
                PkgData.AllCases = std::move(Sink.DiscoveredCases);

                for (std::size_t Idx = 0U; Idx < PkgData.AllCases.size(); ++Idx)
                {
                    PlannedExecution Exec;
                    Exec.Descriptor = PkgData.AllCases[Idx];
                    Exec.UnitSelectorArg = std::to_string(Idx);
                    Exec.OwnerNodeIndex = MainOwnerIdx;
                    Discovered.push_back(std::move(Exec));
                }
                UnitPackages.push_back(std::move(PkgData));
            }
        }

        // 2. INTEGRATION TEST DISCOVERY
        if (Request.RunIntegration)
        {
            for (const auto& Spec : Graph.TestGraphs)
            {
                if (Spec.Kind != workspace::TestGraphKind::Integration || Spec.Graph == nullptr)
                {
                    continue;
                }
                const auto MainOwnerIdxOpt = Graph.findNode(Spec.OwnerPackageName);
                if (!MainOwnerIdxOpt)
                {
                    continue;
                }
                const workspace::PackageNode& Owner = Graph.Nodes[*MainOwnerIdxOpt];
                if (!Owner.IntegrationRootDir.has_value())
                {
                    continue;
                }
                INK_TRY_ASSIGN(const fs::path RootFs, cli::parsePath(*Owner.IntegrationRootDir));
                for (const std::string& FilePath : Owner.IntegrationSourceFiles)
                {
                    std::error_code Ec;
                    INK_TRY_ASSIGN(const auto NativeFile, cli::parsePath(FilePath));
                    const fs::path Rel = fs::relative(NativeFile, RootFs, Ec);
                    INK_TRY_ASSIGN(auto RelStr, cli::formatPath(Ec ? NativeFile.filename() : Rel));
                    std::replace(RelStr.begin(), RelStr.end(), '\\', '/');

                    PlannedExecution Exec;
                    Exec.Descriptor.PackageName = Owner.Manifest.Name;
                    Exec.Descriptor.CanonicalTestName = Owner.Manifest.Name + "::integration::" + RelStr;
                    Exec.Descriptor.Kind = TestSuiteKind::Integration;
                    Exec.Descriptor.SourcePath = FilePath;
                    Exec.OwnerNodeIndex = *MainOwnerIdxOpt;
                    Discovered.push_back(std::move(Exec));
                }
            }
        }

        // 3. DOC TEST DISCOVERY
        if (Request.RunDocTests)
        {
            for (const auto& Spec : Graph.TestGraphs)
            {
                if (Spec.Kind != workspace::TestGraphKind::DocTest || Spec.Graph == nullptr)
                {
                    continue;
                }
                const auto MainOwnerIdxOpt = Graph.findNode(Spec.OwnerPackageName);
                if (!MainOwnerIdxOpt)
                {
                    continue;
                }
                const workspace::PackageNode& Owner = Graph.Nodes[*MainOwnerIdxOpt];
                if (Owner.isPrebuilt())
                {
                    continue;
                }

                // Check owner package to get SemaSession + SourceManager, then call DocModelBuilder::buildFromSession.
                const auto& DocGraph = *Spec.Graph;
                const auto DocOwner = DocGraph.findNode(Spec.OwnerPackageName);
                if (!DocOwner)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, Owner.Manifest.Name, "missing doc-test owner in test graph"));
                }
                auto CheckReq = workspace::makeCheckRequest(DocGraph, DocGraph.Nodes[*DocOwner], Request.BuildOptions, {}, false, DocGraph.Sysroot);
                if (!CheckReq)
                {
                    return std::unexpected(std::move(CheckReq.error()));
                }
                // Source dependencies have already been compiled by the test build. Preserve the
                // graph's direct/transitive visibility when substituting their published metadata.
                for (const auto DepIdx : DocGraph.transitiveClosure(*DocOwner))
                {
                    const auto& Dep = DocGraph.Nodes[DepIdx];
                    if (Dep.isPrebuilt() || DepIdx == *DocOwner)
                    {
                        continue;
                    }
                    if (const auto It = BuiltLibMetas.find(Dep.Manifest.Name); It != BuiltLibMetas.end())
                    {
                        CheckReq->ExternalMetadataDeps.push_back({Dep.Manifest.Name, It->second, std::ranges::contains(CheckReq->DirectDependencyNames, Dep.Manifest.Name), std::nullopt});
                    }
                }
                auto CheckOut = workspace::WorkspaceChecker::checkPackage(*CheckReq);
                if (!CheckOut.Succeeded || CheckOut.Snapshot == nullptr)
                {
                    for (const auto& D : CheckOut.Diagnostics)
                    {
                        Diagnostics.report(D);
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Owner.Manifest.Name, "failed to check package for doc test discovery"));
                }

                const auto& Snap = *CheckOut.Snapshot;
                std::vector<sema::ModuleId> ModIds;
                std::vector<std::vector<core::SourceRange>> PerSrcComments;
                std::vector<docgen::DocSourceInput> DocInputs;

                core::SourceManager TokSources;
                core::CollectingDiagnosticConsumer TokSink;
                core::DiagnosticEngine TokDiag(TokSources);
                core::ScopedDiagnosticConsumer SubTok(TokDiag, TokSink);
                frontend::FrontendContext TokFrontend(TokSources, TokDiag);

                std::unordered_set<std::uint64_t> SeenSrc;
                for (const std::string& MP : Snap.modulePaths())
                {
                    if (auto M = Snap.session().findModuleByPath(MP))
                    {
                        ModIds.push_back(*M);
                        if (const auto* SrcMod = Snap.session().getSourceModule(*M); SrcMod != nullptr && SrcMod->sourceId().valid() && SeenSrc.insert(SrcMod->sourceId().value()).second)
                        {
                            if (const auto Buf = Snap.sourceManager().findSource(SrcMod->sourceId()); Buf != nullptr && Buf->hasSourceText())
                            {
                                if (auto TmpId = TokSources.tryAddSource(std::string(Buf->name()), std::string(Buf->text())))
                                {
                                    frontend::tokenizer::CollectingLineCommentReceiver Rec;
                                    frontend::tokenizer::TokenizeOptions TO;
                                    TO.LineComments = &Rec;
                                    static_cast<void>(frontend::tokenizer::tokenizeSource(TokFrontend, *TmpId, TO));
                                    std::vector<core::SourceRange> Ranges;
                                    for (const auto& C : Rec.comments())
                                    {
                                        Ranges.push_back(C.Span);
                                    }
                                    PerSrcComments.push_back(std::move(Ranges));
                                    DocInputs.push_back(docgen::DocSourceInput{SrcMod->sourceId(), PerSrcComments.back()});
                                }
                            }
                        }
                    }
                }

                std::optional<docgen::DocCommentExtractor> LocalExtractor;
                const docgen::DocCommentExtractor* ActiveExtractor = Extractor;
                if (ActiveExtractor == nullptr)
                {
                    LocalExtractor.emplace(Snap.sourceManager(), DocInputs);
                    ActiveExtractor = &*LocalExtractor;
                }

                docgen::DocModelBuilder DocBuilder(ActiveExtractor);
                docgen::DocBuildOptions DocOpts;
                DocOpts.IncludePrivateItems = true;
                auto DocModelRes = DocBuilder.buildFromSession(const_cast<sema::SemaSession&>(Snap.session()), ModIds, DocOpts);
                if (!DocModelRes)
                {
                    return std::unexpected(std::move(DocModelRes.error()));
                }
                if (!DocModelRes->UnverifiedItems.empty() && Extractor != nullptr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolDocCheckIncomplete>({}, Owner.Manifest.Name, "doc comment body unavailable during doc test extraction"));
                }

                auto SnippetsRes = extractDocTestSnippets(*DocModelRes, &Snap.sourceManager());
                if (!SnippetsRes)
                {
                    return std::unexpected(std::move(SnippetsRes.error()));
                }
                for (auto& Snip : *SnippetsRes)
                {
                    PlannedExecution Exec;
                    Exec.Descriptor.PackageName = Owner.Manifest.Name;
                    Exec.Descriptor.CanonicalTestName = Snip.CanonicalTestName;
                    Exec.Descriptor.Kind = TestSuiteKind::DocTest;
                    Exec.Descriptor.SourcePath = Snip.SourcePath;
                    Exec.Descriptor.OriginalLines = Snip.OriginalLines;
                    Exec.IsDocTest = true;
                    Exec.DocSnippet = std::move(Snip);
                    Exec.OwnerNodeIndex = *MainOwnerIdxOpt;
                    Discovered.push_back(std::move(Exec));
                }
            }
        }

        // 4. COMPILE-FAIL UI DISCOVERY
        if (Request.RunCompileFailUi && Request.UiCases.has_value())
        {
            for (const auto& Ui : *Request.UiCases)
            {
                PlannedExecution Exec;
                Exec.Descriptor = Ui.Descriptor;
                Exec.Descriptor.Kind = TestSuiteKind::CompileFailUi;
                Exec.UiCompileReq = Ui.Compile;
                Discovered.push_back(std::move(Exec));
            }
        }

        // Sort discovered cases deterministically by CanonicalTestName.
        std::sort(Discovered.begin(), Discovered.end(), [](const PlannedExecution& A, const PlannedExecution& B)
                  {
                      return A.Descriptor.CanonicalTestName < B.Descriptor.CanonicalTestName;
                  });

        // 5. BIND AND VALIDATE `[test.cases.*]` POLICIES BEFORE APPLYING NAME FILTERS!
        std::unordered_map<std::string, std::vector<std::size_t>> IndicesByCanonicalName;
        for (std::size_t I = 0U; I < Discovered.size(); ++I)
        {
            IndicesByCanonicalName[Discovered[I].Descriptor.CanonicalTestName].push_back(I);
        }

        for (const std::uint32_t SelIdx : Graph.SelectedRootIndices)
        {
            const workspace::PackageNode& Node = Graph.Nodes[SelIdx];
            for (const auto& [KeyName, Policy] : Node.Manifest.TestCasePolicies)
            {
                std::optional<workspace::TestGraphKind> PolicyKind;
                if (!workspace::isValidCanonicalTestName(KeyName, &PolicyKind) || !PolicyKind.has_value())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "invalid [test.cases] key '" + KeyName + "'"));
                }
                if (!suiteEnabledForKind(Request, *PolicyKind))
                {
                    continue;
                }
                if (*PolicyKind == workspace::TestGraphKind::CompileFailUi && Policy.ExpectTrap)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "expect-trap = true is invalid on compile-fail UI test '" + KeyName + "'"));
                }
                const auto It = IndicesByCanonicalName.find(KeyName);
                if (It == IndicesByCanonicalName.end() || It->second.empty())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "unknown test case in [test.cases]: '" + KeyName + "'"));
                }
                if (It->second.size() > 1U)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "ambiguous test case in [test.cases]: '" + KeyName + "'"));
                }
                auto& Desc = Discovered[It->second.front()].Descriptor;
                Desc.Ignored = Policy.Ignored;
                Desc.ExpectTrap = Policy.ExpectTrap;
            }
        }

        // 6. FILTER BY NAME AND IGNORED POLICY
        std::vector<PlannedExecution> Selected;
        for (auto& Item : Discovered)
        {
            if (!matchesFilters(Item.Descriptor.CanonicalTestName, Request.Filters, Request.ExactFilter))
            {
                continue;
            }
            if (Request.OnlyIgnored && !Item.Descriptor.Ignored)
            {
                continue;
            }
            if (!Request.OnlyIgnored && !Request.IncludeIgnored && Item.Descriptor.Ignored)
            {
                continue;
            }
            Selected.push_back(std::move(Item));
        }

        TestRunResult Result;
        if (Request.ListOnly)
        {
            Result.Outcomes.reserve(Selected.size());
            for (const auto& Item : Selected)
            {
                TestCaseOutcome O;
                O.Descriptor = Item.Descriptor;
                O.Status = TestStatus::Passed;
                Result.Outcomes.push_back(std::move(O));
            }
            return Result;
        }

        // 7. COMPILE & LINK HARNESSES / STANDALONE TEST EXECUTABLES
        // Build unit-test harness once per unit-test package that has at least 1 selected unit case.
        std::unordered_map<std::string, std::string> HarnessExeByOwnerPkg;
        for (const auto& UPkg : UnitPackages)
        {
            const bool HasSelected = std::ranges::any_of(Selected, [&](const PlannedExecution& E)
                                                         {
                                                             return E.Descriptor.Kind == TestSuiteKind::Unit && E.Descriptor.PackageName == UPkg.OwnerPkgName;
                                                         });
            if (!HasSelected)
            {
                continue;
            }
            auto ExeRes = buildUnitTestHarness(Graph, Cache, Request.BuildOptions, UPkg.OwnerPkgName, UPkg.UnitMetaPath, UPkg.TransitiveMetas, UPkg.AllCases, Diagnostics);
            if (!ExeRes)
            {
                return std::unexpected(std::move(ExeRes.error()));
            }
            HarnessExeByOwnerPkg.emplace(UPkg.OwnerPkgName, std::move(*ExeRes));
        }

        // Reserve all existing package names so derived test package names never collide.
        std::unordered_set<std::string> ReservedPkgNames;
        for (const auto& N : Graph.Nodes)
        {
            ReservedPkgNames.insert(N.Manifest.Name);
        }

        // Prepare executable paths for selected Unit, Integration, and DocTest cases.
        for (auto& Item : Selected)
        {
            if (Item.Descriptor.Kind == TestSuiteKind::Unit)
            {
                Item.ExecutablePath = HarnessExeByOwnerPkg.at(Item.Descriptor.PackageName);
            }
            else if (Item.Descriptor.Kind == TestSuiteKind::Integration || Item.Descriptor.Kind == TestSuiteKind::DocTest)
            {
                const workspace::PackageNode& Owner = Graph.Nodes[Item.OwnerNodeIndex];
                const auto NameHash = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Item.Descriptor.CanonicalTestName.data()), Item.Descriptor.CanonicalTestName.size()));
                const std::string DerivedPkg = deriveUniquePackageName("__ink_t_" + core::toLowerHex(std::span<const std::uint8_t>(NameHash.data(), 8U)), ReservedPkgNames);

                std::vector<std::pair<std::string, std::string>> DepMetas;
                std::vector<std::string> DirectDeps;
                DirectDeps.push_back(Owner.Manifest.Name);
                for (const auto& [Name, Path] : BuiltLibMetas)
                {
                    DepMetas.emplace_back(Name, Path);
                }
                for (const auto& Spec : Graph.TestGraphs)
                {
                    if (Spec.OwnerPackageName == Owner.Manifest.Name && Spec.Graph != nullptr && ((Item.Descriptor.Kind == TestSuiteKind::Integration && Spec.Kind == workspace::TestGraphKind::Integration) || (Item.Descriptor.Kind == TestSuiteKind::DocTest && Spec.Kind == workspace::TestGraphKind::DocTest)))
                    {
                        for (const std::uint32_t ExtraIdx : Spec.DirectDepIndices)
                        {
                            DirectDeps.push_back(Spec.Graph->Nodes[ExtraIdx].Manifest.Name);
                        }
                    }
                }

                fs::path SourcePathFs;
                if (Item.Descriptor.Kind == TestSuiteKind::Integration)
                {
                    INK_TRY_ASSIGN(SourcePathFs, cli::parsePath(Item.Descriptor.SourcePath));
                }
                else
                {
                    INK_TRY_ASSIGN(const auto CacheRoot, cli::parsePath(Cache.cacheRootDir()));
                    const fs::path DocSrcDir = CacheRoot / "test-doctests";
                    INK_TRY(ensureTestDirectory(DocSrcDir));
                    SourcePathFs = DocSrcDir / (DerivedPkg + ".ink");
                    std::ofstream Out(SourcePathFs, std::ios::binary | std::ios::trunc);
                    Out << Item.DocSnippet->SynthesizedSource;
                    Out.close();
                    if (!Out)
                    {
                        INK_TRY_ASSIGN(const auto DocPath, cli::formatPath(SourcePathFs));
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, DocPath, "failed to write doctest source"));
                    }
                }

                auto Check = workspace::makeCheckRequest(Graph, Owner, Request.BuildOptions, {}, false, Graph.Sysroot);
                if (!Check)
                {
                    return std::unexpected(std::move(Check.error()));
                }
                auto ExeRes = buildStandaloneTestExecutable(Graph, Cache, Request.BuildOptions, DerivedPkg, SourcePathFs, DepMetas, DirectDeps, Owner.Manifest.NoCore, *Check->Preprocessor, Diagnostics);
                if (!ExeRes)
                {
                    return std::unexpected(std::move(ExeRes.error()));
                }
                Item.ExecutablePath = std::move(*ExeRes);
            }
        }

        // 8. EXECUTE SELECTED CASES (CompileFailUi ALWAYS runs even under --no-run; process cases skip execution under --no-run)
        Result.Outcomes.resize(Selected.size());
        std::vector<bool> Committed(Selected.size(), false);
        std::atomic<std::size_t> NextIndex{0U};
        std::atomic<bool> CancelFlag{false};
        const bool InheritStdout = Request.NoCapture && !Request.StdoutCapturePath.has_value();
        const bool InheritStderr = Request.NoCapture && !Request.StderrCapturePath.has_value();

        const std::uint32_t ThreadCount = Request.TestThreads > 0U ? Request.TestThreads : std::max<std::uint32_t>(1U, std::min<std::uint32_t>(4U, std::thread::hardware_concurrency()));
        const std::uint32_t Workers = std::min<std::uint32_t>(ThreadCount, static_cast<std::uint32_t>(std::max<std::size_t>(1U, Selected.size())));

        auto RunOne = [&](std::size_t Idx)
        {
            const auto& Item = Selected[Idx];
            TestCaseOutcome Out;
            Out.Descriptor = Item.Descriptor;
            const auto Start = std::chrono::steady_clock::now();

            if (Item.Descriptor.Kind == TestSuiteKind::CompileFailUi)
            {
                core::SourceManager UiSources;
                core::CollectingDiagnosticConsumer UiSink;
                core::DiagnosticEngine UiDiag(UiSources);
                core::ScopedDiagnosticConsumer SubUi(UiDiag, UiSink);
                driver::CompilerDriver Driver(UiSources, UiDiag);
                auto Res = Driver.compile(*Item.UiCompileReq);
                if (Res.Succeeded)
                {
                    Out.Status = TestStatus::Passed;
                }
                else
                {
                    Out.Status = TestStatus::Failed;
                    std::ostringstream Msg;
                    for (const auto& D : UiSink.takeDiagnostics())
                    {
                        if (!Msg.str().empty())
                        {
                            Msg << "; ";
                        }
                        Msg << core::diagnosticCode(D.Kind) << ": " << core::formatDiagnosticMessage(D).Message;
                    }
                    Out.FailureSummary = Msg.str().empty() ? "UI diagnostic verification failed" : Msg.str();
                }
            }
            else if (Request.CompileOnly)
            {
                Out.Status = TestStatus::Passed;
            }
            else
            {
                std::vector<std::string> Argv;
                if (Request.ExternalRunnerPrefix.has_value() && !Request.ExternalRunnerPrefix->empty())
                {
                    Argv = splitRunnerPrefix(*Request.ExternalRunnerPrefix);
                }
                Argv.push_back(Item.ExecutablePath);
                if (Item.UnitSelectorArg.has_value())
                {
                    Argv.push_back(*Item.UnitSelectorArg);
                }
                for (const auto& HArg : Request.HarnessArgs)
                {
                    Argv.push_back(HArg);
                }

                const auto Child = runTestChildProcess(Argv, Request.TimeoutMillis, InheritStdout, InheritStderr);
                evaluateChildOutcome(Child, Item.Descriptor, Out);
            }

            const auto End = std::chrono::steady_clock::now();
            Out.DurationMicros = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(End - Start).count());

            const bool Failed = (Out.Status != TestStatus::Passed && Out.Status != TestStatus::Skipped);
            Result.Outcomes[Idx] = std::move(Out);
            Committed[Idx] = true;
            if (Failed && Request.FailFast)
            {
                CancelFlag.store(true, std::memory_order_release);
            }
        };

        if (Workers <= 1U)
        {
            for (std::size_t I = 0U; I < Selected.size(); ++I)
            {
                if (CancelFlag.load(std::memory_order_acquire) || Request.BuildOptions.Cancel.isCancelled())
                {
                    Result.Cancelled = true;
                    break;
                }
                RunOne(I);
            }
        }
        else
        {
            std::vector<std::thread> Pool;
            Pool.reserve(Workers);
            for (std::uint32_t W = 0U; W < Workers; ++W)
            {
                Pool.emplace_back([&]()
                                  {
                                      while (true)
                                      {
                                          if (CancelFlag.load(std::memory_order_acquire) || Request.BuildOptions.Cancel.isCancelled())
                                          {
                                              return;
                                          }
                                          const std::size_t Idx = NextIndex.fetch_add(1U, std::memory_order_relaxed);
                                          if (Idx >= Selected.size())
                                          {
                                              return;
                                          }
                                          RunOne(Idx);
                                      }
                                  });
            }
            for (auto& T : Pool)
            {
                if (T.joinable())
                {
                    T.join();
                }
            }
            if (CancelFlag.load(std::memory_order_acquire) || Request.BuildOptions.Cancel.isCancelled())
            {
                Result.Cancelled = true;
            }
        }

        // Compact Result.Outcomes to only committed cases (preserving discovery order; unrun cases under cancel are never marked Passed!).
        std::vector<TestCaseOutcome> FinalOutcomes;
        FinalOutcomes.reserve(Selected.size());
        for (std::size_t I = 0U; I < Selected.size(); ++I)
        {
            if (Committed[I])
            {
                FinalOutcomes.push_back(std::move(Result.Outcomes[I]));
            }
        }
        Result.Outcomes = std::move(FinalOutcomes);

        // Preserve discovery order in each independent capture stream.
        const auto WriteCapture = [&](const std::optional<std::string>& CapturePath, std::string TestCaseOutcome::* Stream) -> std::expected<void, core::Diagnostic>
        {
            if (!CapturePath || CapturePath->empty())
            {
                return {};
            }
            INK_TRY_ASSIGN(const auto Path, cli::parsePath(*CapturePath));
            if (Path.has_parent_path())
            {
                std::error_code Ec;
                fs::create_directories(Path.parent_path(), Ec);
                INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, *CapturePath, Ec.message()));
            }
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            for (const auto& Outcome : Result.Outcomes)
            {
                const auto& Text = Outcome.*Stream;
                Out.write(Text.data(), static_cast<std::streamsize>(Text.size()));
            }
            Out.close();
            INK_RETURN_UNEXPECTED_IF(!Out, core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, *CapturePath, "failed to save captured output"));
            return {};
        };
        INK_TRY(WriteCapture(Request.StdoutCapturePath, &TestCaseOutcome::CapturedStdout));
        INK_TRY(WriteCapture(Request.StderrCapturePath, &TestCaseOutcome::CapturedStderr));

        return Result;
    }
} // namespace ink::toolchain::testing
