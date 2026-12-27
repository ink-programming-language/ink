#include "ink/sema/driver/sema_driver.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/graph_scc.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/layout.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/nominal_checker.h"
#include "phase_services.h"

#include <algorithm>
#include <unordered_map>

namespace ink::sema
{
    SemaCompileOutput::SemaCompileOutput() = default;
    SemaCompileOutput::SemaCompileOutput(SemaCompileOutput&&) noexcept = default;
    SemaCompileOutput& SemaCompileOutput::operator=(SemaCompileOutput&&) noexcept = default;
    SemaCompileOutput::~SemaCompileOutput() = default;

    namespace
    {
        // Preserve expansion order, including nested declarations, without
        // descending into generic bodies that have no concrete owner yet.
        std::vector<hir::DefId> concreteDeclarations(SemaSession& Session, const ExpandedContainer& Root)
        {
            std::vector<hir::DefId> Result;
            std::vector<hir::DefId> Work(Root.OrderedDecls.rbegin(), Root.OrderedDecls.rend());
            while (!Work.empty())
            {
                const auto Def = Work.back();
                Work.pop_back();
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (!Header || Header->IsTemplate)
                {
                    continue;
                }
                Result.push_back(Def);
                if (const auto* Members = Session.findExpandedContainer(Def, nullptr))
                {
                    Work.insert(Work.end(), Members->OrderedDecls.rbegin(), Members->OrderedDecls.rend());
                }
            }
            return Result;
        }

        // Input indices are canonical path ranks. Module IDs only identify graph vertices.
        std::vector<ModuleScc> buildTopologicalSccs(const ModuleGraph& Graph, std::span<const ModuleId> PackageModules)
        {
            const std::size_t N = PackageModules.size();
            std::unordered_map<ModuleId, std::size_t> IndexByMod;
            for (std::size_t I = 0; I < N; ++I)
            {
                IndexByMod[PackageModules[I]] = I;
            }

            // Intra-package edges (Dep -> User so dependencies come first).
            std::vector<std::vector<std::size_t>> Adj(N);
            for (std::size_t I = 0; I < N; ++I)
            {
                for (const ModuleDepEdge& Edge : Graph.dependenciesOf(PackageModules[I]))
                {
                    if (const auto It = IndexByMod.find(Edge.Target); It != IndexByMod.end() && It->second != I)
                    {
                        Adj[It->second].push_back(I);
                    }
                }
            }

            const core::CondensationGraph Condensation = core::computeCondensationGraph(N, Adj);
            const std::vector<std::size_t> CompOrder = core::topologicalOrderCondensation(Condensation, [&](std::size_t Left, std::size_t Right)
                                                                                          {
                                                                                              return Condensation.Components[Left].front() < Condensation.Components[Right].front();
                                                                                          });

            std::vector<ModuleScc> Ordered;
            Ordered.reserve(CompOrder.size());
            std::uint32_t SccIdx = 0U;
            for (const std::size_t Cid : CompOrder)
            {
                ModuleScc Scc;
                Scc.SccIndex = SccIdx++;
                for (const std::size_t M : Condensation.Components[Cid])
                {
                    Scc.Modules.push_back(PackageModules[M]);
                }
                Ordered.push_back(std::move(Scc));
            }
            return Ordered;
        }

        bool forEachHirModule(SemaSession& Session, const ModuleScc& Scc, auto& HirModulesById, const auto& ProcessModule)
        {
            bool AllOk = true;
            for (const ModuleId ModId : Scc.Modules)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                const SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
                if (SrcMod == nullptr)
                {
                    continue;
                }

                // Even a source module with no expanded declarations participates in package sealing.
                auto& HirMod = HirModulesById[ModId];
                if (HirMod == nullptr)
                {
                    HirMod = std::make_unique<hir::HirModule>(ModId.Index, std::string(SrcMod->canonicalPath()));
                }
                if (const ExpandedContainer* Container = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr))
                {
                    AllOk &= ProcessModule(*HirMod, concreteDeclarations(Session, *Container));
                }
            }
            return AllOk;
        }

        std::string paramStackBytesFailureReason(hir::ParamStackBytesError Error)
        {
            switch (Error)
            {
            case hir::ParamStackBytesError::MissingLayout:
                return "Win32 decorated parameter stack byte count requires resolved parameter layouts";
            case hir::ParamStackBytesError::UnsupportedCallingConvention:
                return "calling convention is not supported by the active target";
            case hir::ParamStackBytesError::InvalidType:
                return "Win32 decorated parameter signature contains an invalid runtime type";
            case hir::ParamStackBytesError::Overflow:
                return "Win32 decorated parameter stack byte count exceeds representable limit";
            }
            return "Win32 decorated parameter stack byte count exceeds representable limit";
        }
    } // namespace

    SemaDriver::SemaDriver(SemaSession& Session)
        : Session(Session),
          Services(std::make_unique<PhaseServices>(Session))
    {
    }

    SemaDriver::~SemaDriver() = default;

    const SymbolMangler& SemaDriver::mangler() const noexcept
    {
        return Services->Mangler;
    }

    SemaPhase SemaDriver::currentPhase() const noexcept
    {
        return CurrentPhase;
    }

    bool SemaDriver::shouldStop(SemaCompileOutput& Output) const noexcept
    {
        if (Session.options().Cancel.isCancelled())
        {
            Output.Cancelled = true;
            return true;
        }
        if (const ModuleLoadError* Err = Session.firstModuleLoadFailure())
        {
            Output.LoadFailure = *Err;
            return true;
        }
        return false;
    }

    SemaCompileOutput SemaDriver::compilePackage(std::span<const ModuleId> PackageModules)
    {
        // Resolve ties in every phase by canonical path, including import diagnostics and SCC ordering.
        std::vector<ModuleId> SortedMods(PackageModules.begin(), PackageModules.end());
        std::sort(SortedMods.begin(), SortedMods.end(), [&](ModuleId A, ModuleId B)
                  {
                      const ModuleInterface* MA = Session.getModule(A);
                      const ModuleInterface* MB = Session.getModule(B);
                      const std::string_view PA = MA != nullptr ? MA->canonicalPath() : std::string_view{};
                      const std::string_view PB = MB != nullptr ? MB->canonicalPath() : std::string_view{};
                      return InitHookScheduler::compareCanonicalModuleSegments(PA, PB) < 0;
                  });

        SemaCompileOutput Output = compilePackageImpl(SortedMods);
        const bool Cancelled = Output.Cancelled || Session.options().Cancel.isCancelled();
        Session.diagEmitter().finishRequest(Cancelled);
        if (Cancelled)
        {
            SemaCompileOutput Empty;
            Empty.Cancelled = true;
            return Empty;
        }
        return Output;
    }

    SemaCompileOutput SemaDriver::compilePackageImpl(std::span<const ModuleId> PackageModules)
    {
        SemaCompileOutput Output;
        HirModuleMap HirModulesById;

        INK_RETURN_IF(shouldStop(Output), Output);

        // Phase 0: Initialize session, verify bootstrap, compute SCCs.
        CurrentPhase = SemaPhase::SessionInit;
        std::vector<ModuleScc> Sccs;
        if (!runPhase0InitializeSession(PackageModules, Sccs))
        {
            static_cast<void>(shouldStop(Output));
            return Output;
        }

        // Accumulate semantic errors without short-circuiting later phases.
        bool AllOk = true;
        for (const ModuleScc& Scc : Sccs)
        {
            INK_RETURN_IF(shouldStop(Output), Output);

            CurrentPhase = SemaPhase::ExpandDecls;
            AllOk &= runPhase1ExpandDecls(Scc);
            INK_RETURN_IF(shouldStop(Output), Output);

            CurrentPhase = SemaPhase::CheckSignaturesAndLayouts;
            AllOk &= runPhase2CheckSignatures(Scc);
            INK_RETURN_IF(shouldStop(Output), Output);

            CurrentPhase = SemaPhase::LowerBodiesAndFlow;
            AllOk &= runPhase3LowerBodies(Scc, HirModulesById);
            INK_RETURN_IF(shouldStop(Output), Output);

            CurrentPhase = SemaPhase::EvalGlobalsAndStaticValidate;
            AllOk &= runPhase4EvalAndValidate(Scc, HirModulesById);
            INK_RETURN_IF(shouldStop(Output), Output);
        }

        INK_RETURN_IF(!AllOk || Session.diagEmitter().hardErrorCount() > 0U || Session.diagEmitter().deniedWarningCount() > 0U, Output);

        CurrentPhase = SemaPhase::SealPackage;
        if (!runPhase5SealPackage(PackageModules, HirModulesById, Output))
        {
            static_cast<void>(shouldStop(Output));
            return Output;
        }

        INK_RETURN_IF(shouldStop(Output), Output);

        CurrentPhase = SemaPhase::Completed;
        Output.Succeeded = Session.diagEmitter().hardErrorCount() == 0U && Session.diagEmitter().deniedWarningCount() == 0U && !Output.TargetFailure.has_value();
        if (Output.Succeeded)
        {
            Output.Owner = &Session;
        }
        return Output;
    }

    bool SemaDriver::runPhase0InitializeSession(std::span<const ModuleId> PackageModules, std::vector<ModuleScc>& OutSccs)
    {
        // Initialize Prelude -> ModuleRoot scopes for all package source modules first so std.builtin
        // gets the exact same root scope structure as every other module.
        for (const ModuleId ModId : PackageModules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
            if (SrcMod != nullptr && !SrcMod->rootScope().valid())
            {
                const ScopeId PreludeScope = Session.nameResolver().createScope({}, ModId, ScopeKind::Prelude);
                const ScopeId RootScope = Session.nameResolver().createScope(PreludeScope, ModId, ScopeKind::ModuleRoot, SrcMod->moduleDef());
                SrcMod->setRootScope(RootScope);
            }
        }

        if (const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath); BuiltinMod && Session.getSourceModule(*BuiltinMod))
        {
            DeclExpander::registerBuiltinAttributes(Session, *BuiltinMod);
        }

        // Ingest explicit dependency edges from already-loaded external/metadata modules so cross-package cycles are detected.
        for (const ModuleId DepModId : Session.loadedDependencyModules())
        {
            if (ModuleInterface* DepMod = Session.getModule(DepModId); DepMod != nullptr && DepMod->isConcreteModule())
            {
                const auto Edges = Session.unwrapModuleLoad(DepMod->moduleImportEdges());
                INK_RETURN_IF(!Edges, false);
                for (const ModuleImportEdgeSummary& Edge : *Edges)
                {
                    Session.moduleGraph().addDependency(DepModId, ModuleDepEdge{Edge.TargetModule, Edge.IsDisambiguationProbe ? ModuleDepKind::DisambiguationProbe : ModuleDepKind::ExplicitImport, {}, {}});
                }
            }
        }

        // Record implicit dependencies on std.builtin and std.core when present.
        const auto BuiltinMod = Session.findModuleByPath(BuiltinModulePath);
        const auto Mode = Session.options().Mode;
        const bool AttachCoreDeps = Mode == BootstrapMode::Normal || Mode == BootstrapMode::BuildingStdConcurrency;
        for (const ModuleId ModId : PackageModules)
        {
            if (BuiltinMod && *BuiltinMod != ModId)
            {
                Session.moduleGraph().addDependency(ModId, ModuleDepEdge{*BuiltinMod, ModuleDepKind::ImplicitBuiltin, {}, {}});
            }
            if (AttachCoreDeps)
            {
                for (const ModuleId CoreModId : Session.coreModules())
                {
                    if (CoreModId != ModId)
                    {
                        Session.moduleGraph().addDependency(ModId, ModuleDepEdge{CoreModId, ModuleDepKind::ImplicitCore, {}, {}});
                    }
                }
            }
        }

        // Verify cross-package DAG has no cycles & collect intra-package edges.
        bool ImportsValid = true;
        for (const ModuleId ModId : PackageModules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            ImportsValid = Services->Expander.collectModuleImports(ModId) && ImportsValid;
        }
        INK_RETURN_IF(!ImportsValid, false);

        std::vector<std::string> CyclePackages;
        if (Session.moduleGraph().hasPackageCycle(CyclePackages))
        {
            std::string CyclePath;
            for (std::size_t I = 0U; I < CyclePackages.size(); ++I)
            {
                if (I > 0U)
                {
                    CyclePath.append(" -> ");
                }
                CyclePath.append(CyclePackages[I]);
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaCrossPackageCycle>({}, {}, CyclePath);
            return false;
        }

        OutSccs = buildTopologicalSccs(Session.moduleGraph(), PackageModules);
        return true;
    }

    bool SemaDriver::runPhase1ExpandDecls(const ModuleScc& Scc)
    {
        return Services->Expander.expandModuleScc(Scc.Modules);
    }

    bool SemaDriver::runPhase2CheckSignatures(const ModuleScc& Scc)
    {
        std::vector<ModuleId> Modules;
        std::vector<const SemDeclHeader*> Decls;
        for (const ModuleId ModId : Scc.Modules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
            if (SrcMod == nullptr)
            {
                continue;
            }
            const ExpandedContainer* Container = Session.findExpandedContainer(SrcMod->moduleDef(), nullptr);
            if (Container == nullptr)
            {
                continue;
            }

            Modules.push_back(ModId);
            for (const hir::DefId DeclDef : concreteDeclarations(Session, *Container))
            {
                const auto* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header && !Header->IsTemplate)
                {
                    Decls.push_back(Header);
                }
            }
        }

        // Imports within an SCC can point in either direction. Finish each pass
        // across the entire component before consumers inspect cross-module data.
        bool AllOk = true;
        Services->Types.beginNominalResolution();
        for (const auto* Header : Decls)
        {
            if (Session.options().Cancel.isCancelled())
            {
                Services->Types.finishNominalResolution();
                return false;
            }
            if (Header->Kind == SemDeclKind::TypeAlias)
            {
                const auto* OwnerHdr = Header->OwnerDef.valid() ? Session.findLoadedDeclHeader(Header->OwnerDef) : nullptr;
                if (OwnerHdr == nullptr || OwnerHdr->Kind != SemDeclKind::Extend)
                {
                    const auto Target = Services->Types.resolveTypeAlias(Header->Def, nullptr, Header->Origin.Source, Header->Origin.Span);
                    AllOk &= Target != Session.typeTable().builtinError();
                }
            }
        }
        NominalChecker Nominals(Session, Services->Types);
        AllOk &= Nominals.checkDeclarations(Decls);
        for (const auto* Header : Decls)
        {
            if (const auto Type = Session.typeTable().findNominal(Header->Def); Type && Session.layoutTable().findNominalInfo(*Type))
            {
                AllOk &= Services->Layouts.validateLayout(*Type, Header->Origin.Source, Header->Origin.Span);
            }
        }
        AllOk &= Services->Types.finishNominalResolution();
        AllOk &= Nominals.validateExtensions(Decls);
        for (const auto* Header : Decls)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            if (Header->AstDecl && Header->AstDecl->getKind() == frontend::ast::DeclKind::Func)
            {
                AllOk &= Services->Types.resolveFuncSignature(Header->Def);
            }
            else if (Header->Kind == SemDeclKind::GlobalVar || Header->Kind == SemDeclKind::StaticField)
            {
                AllOk &= Services->Types.resolveGlobalDeclType(Header->Def);
            }
        }
        AllOk &= Nominals.checkHierarchies(Decls);
        AllOk &= Nominals.checkExtensionConflicts(Modules, Decls);
        const DeclAttrSummary EmptySummary;
        const PostSignatureFfiChecker FfiHooks{
            .CheckExternalFunc = [this](hir::DefId Def, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span)
            {
                return Services->Ffi.checkExternalFuncSignature(Def, Sig, Source, Span);
            },
            .CheckFfiType = [this](hir::TypeId Type, hir::AbiKind Abi, bool, core::SourceId Source, core::SourceRange Span)
            {
                return Services->Ffi.checkExternalGlobalType(Type, Abi, Source, Span);
            },
        };
        for (const auto* Header : Decls)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            if (Header->requiresAttributeDecode() && Header->DecodedAttrs == nullptr)
            {
                AllOk = false;
            }
            else
            {
                const auto& Summary = Header->DecodedAttrs ? *Header->DecodedAttrs : EmptySummary;
                AllOk &= Services->AttrDecoder.validatePostSignatureContext(Header->Def, nullptr, Summary, FfiHooks);
            }
            if (const auto* Members = Session.findExpandedContainer(Header->Def, nullptr))
            {
                AllOk &= Services->OverloadChecker.checkScopeOverloads(Members->ContainerScope);
            }
            AllOk &= Services->Visibility.checkPublicSignatureConsistency(InstantiatedDeclKey{Header->Def, nullptr});
        }
        for (const ModuleId ModId : Modules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            AllOk &= Services->OverloadChecker.checkModuleOverloads(ModId);
        }
        return AllOk;
    }

    bool SemaDriver::runPhase3LowerBodies(const ModuleScc& Scc, HirModuleMap& HirModulesById)
    {
        const auto IsConcreteFunction = [this](hir::DefId Def)
        {
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def);
            return Header && !Header->IsTemplate && Header->AstDecl && Header->AstDecl->getKind() == frontend::ast::DeclKind::Func;
        };
        const auto LowerBodies = [&](hir::HirModule& HirMod, std::span<const hir::DefId> Decls)
        {
            // Validate field and parameter defaults even when no call uses them.
            bool AllOk = true;
            for (const hir::DefId DeclDef : Decls)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                if (IsConcreteFunction(DeclDef))
                {
                    AllOk &= Services->Checker.checkDefaultArguments(DeclDef);
                }
                else if (const auto* Header = Session.findLoadedDeclHeader(DeclDef); Header && Header->Kind == SemDeclKind::Field)
                {
                    AllOk &= Services->Checker.checkFieldDefault(DeclDef);
                }
            }

            // Cleanup checks consume the actual receiver reads of a concrete
            // destructor. Make those bodies available independently of source
            // order, while retaining declaration order in the published HIR.
            std::vector<const hir::HirFuncBody*> Bodies(Decls.size());
            for (bool LowerDestructors : {true, false})
            {
                for (std::size_t I = 0; I < Decls.size(); ++I)
                {
                    INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                    const auto Def = Decls[I];
                    if (!IsConcreteFunction(Def) || (Session.findLoadedDeclHeader(Def)->Kind == SemDeclKind::DeinitMethod) != LowerDestructors)
                    {
                        continue;
                    }
                    const auto* Fn = Session.findFunctionDetail(Def);
                    if (Fn && Fn->HasBody)
                    {
                        Bodies[I] = Services->Checker.checkAndLowerFunctionBody(Def, nullptr);
                        AllOk &= Bodies[I] != nullptr;
                    }
                }
            }
            for (const auto* Body : Bodies)
            {
                if (Body)
                {
                    HirMod.addConcreteFunction(Body);
                }
            }
            AllOk &= Services->Checker.verifyConstructorDelegation(Decls);
            return AllOk;
        };
        return forEachHirModule(Session, Scc, HirModulesById, LowerBodies);
    }

    bool SemaDriver::runPhase4EvalAndValidate(const ModuleScc& Scc, HirModuleMap& HirModulesById)
    {
        const auto EvaluateGlobals = [this](hir::HirModule& HirMod, std::span<const hir::DefId> Decls)
        {
            // Evaluate all top-level constants before checking runtime initializers.
            bool AllOk = true;
            for (const hir::DefId DeclDef : Decls)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header != nullptr && (Header->Kind == SemDeclKind::GlobalVar || Header->Kind == SemDeclKind::StaticField) && Header->IsComptime)
                {
                    AllOk &= Services->Checker.evalComptimeConstDecl(DeclDef);
                }
            }

            for (const hir::DefId DeclDef : Decls)
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(DeclDef);
                if (Header == nullptr || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField) || Header->IsComptime)
                {
                    continue;
                }
                hir::HirGlobalVar GlobalVar;
                const hir::HirFuncBody* DynInit = nullptr;
                if (!Services->Checker.checkGlobalVarInit(DeclDef, GlobalVar, DynInit))
                {
                    AllOk = false;
                    continue;
                }
                HirMod.addGlobalVar(GlobalVar);
                if (DynInit != nullptr)
                {
                    HirMod.addConcreteFunction(DynInit);
                }
            }
            // Referencing a comptime constant by address, including from a
            // later initializer, requests one frozen copy. Plain value reads
            // remain immediate and do not allocate a global symbol.
            for (const auto Def : Decls)
            {
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (!Header || !Header->IsComptime || (Header->Kind != SemDeclKind::GlobalVar && Header->Kind != SemDeclKind::StaticField))
                {
                    continue;
                }
                if (const auto Value = Session.findMaterializedGlobalInit(Def, nullptr))
                {
                    const auto* Detail = Session.findVarDetail(Def);
                    INK_RETURN_IF(!Detail || !Detail->Type.valid(), false);
                    const auto* Attrs = Session.findDecodedHeaderAttrs(Def);
                    HirMod.addGlobalVar({.GlobalDef = Def, .DirectFieldOrdinal = Detail->DirectFieldOrdinal, .Type = Detail->Type, .ExplicitAlign = Attrs ? Attrs->ExplicitAlign : 0U, .IsConst = true, .MaterializedInit = *Value});
                }
            }
            for (const hir::HirFuncBody* ClosureBody : Session.closureBodiesInModule(ModuleId{HirMod.moduleId()}))
            {
                if (!std::ranges::contains(HirMod.functions(), ClosureBody))
                {
                    HirMod.addConcreteFunction(ClosureBody);
                }
            }
            return AllOk;
        };
        return forEachHirModule(Session, Scc, HirModulesById, EvaluateGlobals);
    }

    bool SemaDriver::runPhase5SealPackage(std::span<const ModuleId> PackageModules, HirModuleMap& HirModulesById, SemaCompileOutput& Output)
    {
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        INK_RETURN_IF(!Services->TypeKeys.prepareStableDeclKeys(PackageModules), false);
        // Resolve exactly the pre-visibility set observed by the caller. Looking
        // up the name again here could fingerprint a later expansion instead.
        const auto Digest = [this](std::span<const LookupDeclaration> Declarations) -> std::optional<std::uint64_t>
        {
            std::vector<std::pair<std::vector<std::uint8_t>, std::uint64_t>> Entries;
            Entries.reserve(Declarations.size());
            for (const auto& Declaration : Declarations)
            {
                INK_RETURN_IF(!Declaration.ContentVersion, std::nullopt);
                auto Key = Services->TypeKeys.encodeStableDeclKey(Declaration.Def);
                INK_RETURN_IF(Key.empty(), std::nullopt);
                Entries.emplace_back(std::move(Key), *Declaration.ContentVersion);
            }
            std::ranges::sort(Entries);
            std::vector<std::uint8_t> Bytes;
            core::appendLeb128(Bytes, Entries.size());
            for (const auto& [Key, Version] : Entries)
            {
                core::appendFramed(Bytes, Key);
                core::appendLeb128(Bytes, Version);
            }
            return TypeKeyEncoder::computeFnv1a64(Bytes);
        };
        Session.queryEngine().sealLookupProbes(Digest);
        // 0. Target capability pre-check: Win32 stdcall/fastcall/vectorcall parameter stack bytes overflow (arch-sema-target-failure).
        FfiSymbolConflictChecker::DecoratedFunctions Preflight;
        for (const ModuleId ModId : PackageModules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if ((Header.Kind != SemDeclKind::Function && !(Header.Kind == SemDeclKind::Method && Header.IsStatic)) || Header.IsTemplate || Header.IsComptime)
                {
                    continue;
                }
                const bool IsExplicitFfi = Header.Kind == SemDeclKind::Function && Services->Mangler.isExplicitFfiFunction(Header.Def, nullptr);
                const SemFunctionDetail* Detail = Session.findFunctionDetail(Header.Def, nullptr);
                const auto Cc = Detail != nullptr ? hir::toCallingConvention(Detail->Signature.CanonicalSig.Abi) : target::CallingConvention::Ink;
                const bool NeedsStackCheck = IsExplicitFfi || (Detail != nullptr && (!Session.target().supportsCallingConvention(Cc) || Session.target().needsParamStackBytes(Cc)));
                if (!NeedsStackCheck)
                {
                    continue;
                }
                auto Checked = Services->Mangler.checkFfiFunctionDecoration(Header.Def, nullptr);
                if (!Checked)
                {
                    Output.TargetFailure = TargetCapabilityFailure{Header.Origin.Source, Header.Origin.Span, paramStackBytesFailureReason(Checked.error())};
                    return false;
                }
                if (IsExplicitFfi)
                {
                    Preflight.emplace(Header.Def, Services->Mangler.mangleFfiFunction(*Checked).Name);
                }
            }
        }

        std::vector<const hir::HirModule*> HirModPtrs;
        HirModPtrs.reserve(HirModulesById.size());
        for (const ModuleId ModId : PackageModules)
        {
            if (const auto ModIt = HirModulesById.find(ModId); ModIt != HirModulesById.end() && ModIt->second != nullptr)
            {
                HirModPtrs.push_back(ModIt->second.get());
            }
        }

        INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
        // 1. Global allocator validation.
        GlobalAllocatorValidator AllocValidator(Session);
        const auto AllocRes = Session.diagEmitter().unwrapOrEmitError(AllocValidator.validatePackageAllocator(PackageModules, HirModPtrs));
        INK_RETURN_IF(!AllocRes || Session.firstModuleLoadFailure() != nullptr || Session.options().Cancel.isCancelled(), false);

        // 2. FFI symbol conflict validation.
        FfiSymbolConflictChecker FfiChecker(Session);
        auto ExplicitSymbols = FfiChecker.validatePackageFfiSymbols(PackageModules, Services->TypeKeys, Preflight);
        INK_RETURN_IF(!ExplicitSymbols || Session.options().Cancel.isCancelled(), false);
        Output.ExplicitSymbols = std::move(*ExplicitSymbols);

        // 3. Init hooks & dynamic init entries.
        InitHookScheduler Scheduler(Session);
        std::vector<InitHookCandidate> HookCandidates;
        for (const ModuleId ModId : PackageModules)
        {
            if (const auto ModIt = HirModulesById.find(ModId); ModIt != HirModulesById.end() && ModIt->second != nullptr)
            {
                std::vector<DynamicInitCandidate> DynCands;
                std::uint32_t FallbackOrd = 0U;
                for (const hir::HirGlobalVar& G : ModIt->second->globals())
                {
                    if (G.InitKind == hir::GlobalInitKind::DynamicRuntime && G.DynamicInitBody != nullptr)
                    {
                        std::vector<std::uint32_t> DeclPath;
                        hir::DefId Cursor = G.GlobalDef;
                        for (std::size_t Depth = 0U; Cursor.valid() && Depth < 64U; ++Depth)
                        {
                            const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Cursor);
                            if (Hdr == nullptr || Hdr->Kind == SemDeclKind::Module)
                            {
                                break;
                            }
                            DeclPath.push_back(Hdr->ExpandedOrder);
                            if (!Hdr->OwnerDef.valid() || Hdr->OwnerDef == Cursor)
                            {
                                break;
                            }
                            Cursor = Hdr->OwnerDef;
                        }
                        if (DeclPath.empty())
                        {
                            DeclPath.push_back(FallbackOrd);
                        }
                        else
                        {
                            std::reverse(DeclPath.begin(), DeclPath.end());
                        }
                        ++FallbackOrd;
                        DynCands.push_back(DynamicInitCandidate{&G, std::move(DeclPath)});
                    }
                }
                INK_RETURN_IF(!DynCands.empty() && !Session.diagEmitter().checkOrEmitError(Scheduler.buildModuleDynamicInitEntries(*ModIt->second, DynCands)), false);
            }

            for (const SemDeclHeader& Header : Session.declHeadersInModule(ModId))
            {
                if (Header.Kind == SemDeclKind::Function && Header.isInitHook())
                {
                    HookCandidates.push_back(InitHookCandidate{Header.Def, ModId, Header.DecodedAttrs->InitPriority, Header.ExpandedOrder, Header.Origin.Source, Header.Origin.Span});
                }
            }
        }

        const auto InitHooksRes = Session.diagEmitter().unwrapOrEmitError(Scheduler.validateAndCollectPackageInitHooks(PackageModules, HookCandidates, Output.InstanceStartupPlans));
        INK_RETURN_IF(!InitHooksRes, false);

        for (const hir::HirInitHookEntry& Hook : *InitHooksRes)
        {
            const ModuleId ModId{Hook.HookFuncDef.ModuleIndex};
            if (const auto It = HirModulesById.find(ModId); It != HirModulesById.end() && It->second != nullptr)
            {
                It->second->addInitHook(Hook);
            }
        }

        // 4. Reachability collection.
        Output.Reachability = std::make_unique<ReachabilityCollector>(Session);
        INK_RETURN_IF(!Output.Reachability->collectPackageReachability(PackageModules, HirModPtrs, *InitHooksRes, Output.InstanceStartupPlans, *AllocRes), false);

        // 5. Populate Stage 3 basic RuntimeReflectPlan (TypeDesc & sorted InterfaceIndex) & move HirModules into Output.
        Output.ReflectPlan = std::make_unique<RuntimeReflectPlan>();
        const auto ClassifyTypeKind = [&](hir::TypeId Type) -> ReflectTypeKind
        {
            const auto& T = Session.typeTable().get(Type);
            if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsOpaqueFfi))
            {
                return ReflectTypeKind::Opaque;
            }
            if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface))
            {
                return ReflectTypeKind::Interface;
            }
            if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass))
            {
                return ReflectTypeKind::Class;
            }
            switch (T.Kind)
            {
            case hir::SemTypeKind::Int:
            case hir::SemTypeKind::ISize:
                return ReflectTypeKind::Int;
            case hir::SemTypeKind::UInt:
            case hir::SemTypeKind::USize:
                return ReflectTypeKind::UInt;
            case hir::SemTypeKind::Float32:
            case hir::SemTypeKind::Float64:
                return ReflectTypeKind::Float;
            case hir::SemTypeKind::Bool:
                return ReflectTypeKind::Bool;
            case hir::SemTypeKind::Char:
                return ReflectTypeKind::Char;
            case hir::SemTypeKind::String:
                return ReflectTypeKind::String;
            case hir::SemTypeKind::Array:
                return ReflectTypeKind::Array;
            case hir::SemTypeKind::Slice:
                return T.IsConstQual ? ReflectTypeKind::Slice : ReflectTypeKind::MutSlice;
            case hir::SemTypeKind::Tuple:
                return ReflectTypeKind::Tuple;
            case hir::SemTypeKind::Pointer:
                return T.IsConstQual ? ReflectTypeKind::ConstPtr : ReflectTypeKind::Ptr;
            case hir::SemTypeKind::Reference:
                return T.IsConstQual ? ReflectTypeKind::ConstRef : ReflectTypeKind::Ref;
            case hir::SemTypeKind::Function:
                return ReflectTypeKind::Func;
            case hir::SemTypeKind::Closure:
                return ReflectTypeKind::Closure;
            case hir::SemTypeKind::Void:
                return ReflectTypeKind::Void;
            case hir::SemTypeKind::MetaType:
                return ReflectTypeKind::MetaType;
            case hir::SemTypeKind::CodeFragment:
                return ReflectTypeKind::Code;
            case hir::SemTypeKind::Nominal:
            case hir::SemTypeKind::NominalInstance:
                if (const auto* Hdr = T.NominalDef.valid() ? Session.findLoadedDeclHeader(T.NominalDef) : nullptr)
                {
                    if (Hdr->Kind == SemDeclKind::Union)
                    {
                        return ReflectTypeKind::Union;
                    }
                    if (Hdr->Kind == SemDeclKind::Enum)
                    {
                        return ReflectTypeKind::Enum;
                    }
                }
                return ReflectTypeKind::Struct;
            default:
                return ReflectTypeKind::Struct;
            }
        };
        const auto MapReflectLinkage = [](MachineLinkageKind Kind) -> ReflectMetadataLinkage
        {
            switch (Kind)
            {
            case MachineLinkageKind::ExternalStrong:
                return ReflectMetadataLinkage::ExternalStrong;
            case MachineLinkageKind::LinkOnceOdr:
                return ReflectMetadataLinkage::ExternalWeak;
            case MachineLinkageKind::ExternalDecl:
                return ReflectMetadataLinkage::ExternalDecl;
            default:
                return ReflectMetadataLinkage::LocalInternal;
            }
        };
        std::vector<TypeDescRecord> BuiltTypeDescs;
        for (const EmittedTypePlan& TypePlan : Output.Reachability->reachableRuntimeTypes())
        {
            const hir::TypeId Type = TypePlan.Type;
            const auto CachedKey = Services->TypeKeys.encodeAndCacheType(Type);
            TypeDescRecord Record;
            Record.TargetType = Type;
            Record.TypeKindOrdinal = static_cast<std::uint32_t>(ClassifyTypeKind(Type));
            Record.TypeKeyHash64 = CachedKey.Hash64;
            Record.TypeKeyBytes = CachedKey.Bytes;
            Record.Linkage = MapReflectLinkage(TypePlan.Linkage);
            if (const auto* Info = Session.layoutTable().findNominalInfo(Type))
            {
                Record.DirectBaseType = Info->DirectBaseType;
            }
            const bool IsIface = hir::hasTypeFlag(Session.typeTable().get(Type).Flags, hir::TypeFlags::IsInterface);
            if (!IsIface && Session.typeTable().requiresTargetLayout(Type))
            {
                const auto* Layout = Session.findComputedLayout(Type);
                if (!Layout)
                {
                    const auto* Hdr = Session.typeTable().get(Type).NominalDef.valid() ? Session.findLoadedDeclHeader(Session.typeTable().get(Type).NominalDef) : nullptr;
                    Layout = Services->Layouts.computeLayout(Type, Hdr ? Hdr->Origin.Source : core::SourceId{}, Hdr ? Hdr->Origin.Span : core::SourceRange{});
                }
                if (Layout)
                {
                    Record.Size = Layout->ByteSize;
                    Record.Align = Layout->ByteAlign;
                }
            }
            if (!IsIface)
            {
                if (const auto* Hier = Session.findNominalHierarchy(Type))
                {
                    for (const hir::TypeId Iface : Hier->AllInterfaces)
                    {
                        const auto IfaceKey = Services->TypeKeys.encodeAndCacheType(Iface);
                        Record.InterfaceIndex.push_back(InterfaceIndexEntryRecord{Iface, IfaceKey.Hash64, IfaceKey.Bytes});
                    }
                    std::sort(Record.InterfaceIndex.begin(), Record.InterfaceIndex.end(), [](const InterfaceIndexEntryRecord& A, const InterfaceIndexEntryRecord& B)
                              {
                                  INK_RETURN_IF(A.InterfaceTypeKeyHash64 != B.InterfaceTypeKeyHash64, A.InterfaceTypeKeyHash64 < B.InterfaceTypeKeyHash64);
                                  return A.InterfaceTypeKeyBytes < B.InterfaceTypeKeyBytes;
                              });
                }
            }
            BuiltTypeDescs.push_back(std::move(Record));
        }
        std::sort(BuiltTypeDescs.begin(), BuiltTypeDescs.end(), [](const TypeDescRecord& A, const TypeDescRecord& B)
                  {
                      INK_RETURN_IF(A.TypeKeyHash64 != B.TypeKeyHash64, A.TypeKeyHash64 < B.TypeKeyHash64);
                      return A.TypeKeyBytes < B.TypeKeyBytes;
                  });
        for (auto& Record : BuiltTypeDescs)
        {
            Output.ReflectPlan->addTypeDesc(std::move(Record));
        }
        Output.HirModules.reserve(HirModPtrs.size());
        for (const ModuleId ModId : PackageModules)
        {
            if (auto It = HirModulesById.find(ModId); It != HirModulesById.end() && It->second != nullptr)
            {
                Output.HirModules.push_back(std::move(It->second));
            }
        }

        // 6. Compact symbol table.
        Output.CompactSymbols = collectCompactSymbols(Session, Services->Mangler, Output.Reachability->symbolPlans());
        return true;
    }
} // namespace ink::sema
