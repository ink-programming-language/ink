#include "ink/codegen/package_emitter.h"

#include "local_name_allocator.h"
#include "target_checks.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/function_emitter.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Mangler.h>

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace ink::codegen
{
    namespace
    {
        struct PlannedSymbol
        {
                const sema::SemDeclHeader* Header;
                bool Import;
        };

        core::Diagnostic moduleDiagnostic(const llvm::Module& Module, std::string_view Reason, core::SourceId Source = {}, core::SourceRange Span = {})
        {
            return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Span, Module.getTargetTriple().str(), Reason).source(Source).build();
        }

        std::expected<void, core::Diagnostic> checkSymbolCollision(std::unordered_map<std::string, PlannedSymbol>& Index, const std::string& Symbol, const PlannedSymbol& Current)
        {
            const auto [It, Added] = Index.emplace(Symbol, Current);
            // Sema has already checked type equality for literal imports. Declarations also check the lowered LLVM type.
            const auto& Previous = It->second;
            INK_RETURN_IF(Added || (Previous.Import && Current.Import && Previous.Header->Kind == Current.Header->Kind), {});
            const auto& Origin = Current.Header->Origin;
            const auto& First = Previous.Header->Origin;
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(Origin.Span, Symbol, "multiple entities map to the same symbol").source(Origin.Source).related(core::DiagnosticRelatedKind::PreviousDeclaration, First.Source, First.Span).build());
        }

        std::expected<void, core::Diagnostic> validatePackage(const llvm::Module& Module, const sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, std::unordered_map<std::string, PlannedSymbol>& MachineNames)
        {
            INK_RETURN_UNEXPECTED_IF(!matchesConfiguredTarget(Session.target(), Module), moduleDiagnostic(Module, "module triple or data layout disagrees with the semantic target"));
            // Reserve names independently of reachability, without emitting unused declarations.
            for (const auto& Symbol : Output.ExplicitSymbols)
            {
                const auto* Header = Session.findLoadedDeclHeader(Symbol.Def);
                INK_RETURN_UNEXPECTED_IF(!Header, moduleDiagnostic(Module, "missing explicit symbol declaration"));
                MachineNames.emplace(Symbol.Name, PlannedSymbol{Header, !Symbol.IsExport});
            }
            std::unordered_map<std::string_view, const sema::CompactSymbol*> Compact;
            for (const auto& Symbol : Output.CompactSymbols)
            {
                const auto [It, Added] = Compact.emplace(Symbol.MangledName, &Symbol);
                const auto& Previous = *It->second;
                INK_RETURN_UNEXPECTED_IF(!Added && Previous.CanonicalPayload != Symbol.CanonicalPayload, core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(Symbol.Span, Symbol.MangledName, "distinct entities share a compact symbol").source(Symbol.Source).related(core::DiagnosticRelatedKind::PreviousDeclaration, Previous.Source, Previous.Span).build());
            }
            std::unordered_map<std::string, PlannedSymbol> LlvmNames;
            for (const auto& Plan : Output.Reachability->symbolPlans())
            {
                if (!Plan.EmitRuntimeMachineCode && Plan.Linkage != sema::MachineLinkageKind::ExternalDecl)
                {
                    continue;
                }
                const auto* Header = Session.findLoadedDeclHeader(Plan.Def);
                INK_RETURN_UNEXPECTED_IF(!Header, moduleDiagnostic(Module, "missing declaration for planned symbol"));
                const auto* Global = Plan.SynthTag == hir::SynthLifecycleTag::None ? Output.Reachability->findGlobal({Plan.Def, Plan.InstanceKey}) : nullptr;
                const sema::MangledSymbol Mangled = Global ? Mangler.mangleGlobalVarSymbol(Plan.Def, Plan.InstanceKey, Global->DirectFieldOrdinal) : Mangler.mangleFunctionSymbol(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag);
                const bool Ffi = Mangled.IsExplicitFfi;
                const std::string& Name = Mangled.Name;
                const auto& Origin = Header->Origin;
                INK_RETURN_UNEXPECTED_IF(Name.empty(), moduleDiagnostic(Module, "cannot mangle planned symbol", Origin.Source, Origin.Span));
                if (Plan.Linkage == sema::MachineLinkageKind::LocalInternal)
                {
                    continue;
                }
                const std::string LlvmName = formatAotLlvmGlobalName(Name, Ffi);
                const PlannedSymbol Current{Header, Ffi && Plan.Linkage == sema::MachineLinkageKind::ExternalDecl};
                INK_TRY(checkSymbolCollision(LlvmNames, LlvmName, Current));
            }
            return {};
        }
    } // namespace

    bool PackageSymbols::isSealedForSession() const noexcept
    {
        return Output.Succeeded && Output.belongsTo(Session) && Output.Reachability && Output.ReflectPlan && Output.Reachability->belongsTo(Session);
    }

    std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, std::span<const inkmeta::NativeProviderBinding> NativeImports)
    {
        const PackageSymbols Symbols{Session, Output};
        INK_RETURN_UNEXPECTED_IF(!Symbols.isSealedForSession() || !Mangler.belongsTo(Session), moduleDiagnostic(LlvmMod, "missing sealed semantic output or mismatched semantic session"));
        std::unordered_map<std::string, PlannedSymbol> MachineNames;
        INK_TRY(validatePackage(LlvmMod, Session, Mangler, Output, MachineNames));
        std::unordered_set<std::string> DllImports;
        for (const auto& Provider : NativeImports)
        {
            const auto It = MachineNames.find(Provider.SymbolName);
            INK_RETURN_UNEXPECTED_IF(!LlvmMod.getTargetTriple().isOSBinFormatCOFF() || It == MachineNames.end() || !It->second.Import, moduleDiagnostic(LlvmMod, "missing native import declaration"));
            if (Provider.ProviderKind == target::NativeProviderKind::Dylib && DllImports.insert(Provider.SymbolName).second)
            {
                // The import address slot occupies a second physical name. It must
                // not coalesce with an ordinary explicit import of the same name.
                INK_TRY(checkSymbolCollision(MachineNames, "__imp_" + Provider.SymbolName, {It->second.Header, false}));
            }
        }
        AbiLowering Abi(LlvmMod.getContext(), Session.typeTable(), Session.layoutTable());
        GlobalDataEmitter Globals(LlvmMod, Session, Mangler, Abi, *Output.ReflectPlan);
        FunctionEmitter Functions(LlvmMod, Session, Mangler, Abi, Globals);
        auto& LocalNames = Globals.localNames();
        LocalNames.reservePackageContext(Output, NativeImports);
        const auto FunctionFailure = [&](std::string_view Reason, core::SourceId Source = {}, core::SourceRange Span = {})
        {
            const auto& Error = Functions.error();
            return Error ? *Error : moduleDiagnostic(LlvmMod, Reason, Source, Span);
        };

        struct PlannedGlobalEmit
        {
                llvm::GlobalVariable& Declaration;
                const hir::HirGlobalVar& Global;
                sema::MachineLinkageKind Linkage;
        };

        struct PlannedFuncEmit
        {
                llvm::Function& Declaration;
                const hir::HirFuncBody& Body;
                sema::MachineLinkageKind Linkage;
        };

        std::vector<PlannedGlobalEmit> Initializers;
        std::vector<PlannedFuncEmit> Definitions;
        llvm::Mangler LlvmMangler;
        const auto CheckMachineName = [&](llvm::GlobalValue& Value, const sema::SemDeclHeader* Header, sema::MachineLinkageKind Linkage) -> std::expected<void, core::Diagnostic>
        {
            INK_RETURN_IF(Value.hasLocalLinkage(), {});
            llvm::SmallString<128> MachineName;
            LlvmMangler.getNameWithPrefix(MachineName, &Value, false);
            const std::string Name = MachineName.str().str();
            const bool Literal = isAotLlvmLiteralName(Value.getName());
            if (Literal && Linkage == sema::MachineLinkageKind::ExternalDecl && DllImports.contains(Name))
            {
                Value.setDLLStorageClass(llvm::GlobalValue::DLLImportStorageClass);
            }
            // A planned literal export is the very same declaration that Sema reserved.
            if (const auto It = MachineNames.find(Name); Literal && It != MachineNames.end() && It->second.Header == Header)
            {
                return {};
            }
            return checkSymbolCollision(MachineNames, Name, {Header, Literal && Linkage == sema::MachineLinkageKind::ExternalDecl});
        };

        // Check known generated definitions against final, decorated names before creating shells.
        const auto CheckGenerated = [&](const std::string& LlvmName, hir::DefId Owner) -> std::expected<void, core::Diagnostic>
        {
            const auto PhysicalName = LocalNames.machineNameForLlvmName(LlvmName);
            if (const auto It = MachineNames.find(PhysicalName); It != MachineNames.end())
            {
                const auto& First = It->second.Header->Origin;
                auto Diagnostic = core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(First.Span, PhysicalName, "explicit symbol collides with a generated definition");
                Diagnostic.source(First.Source);
                if (const auto* Header = Owner.valid() ? Session.findLoadedDeclHeader(Owner) : nullptr)
                {
                    Diagnostic.related(core::DiagnosticRelatedKind::PreviousDeclaration, Header->Origin.Source, Header->Origin.Span);
                }
                return std::unexpected(std::move(Diagnostic).build());
            }
            LocalNames.reserveLlvmAndMachineName(LlvmName, PhysicalName);
            return {};
        };
        for (const auto& Record : Output.ReflectPlan->typeDescs())
        {
            if (Record.Linkage == sema::ReflectMetadataLinkage::LocalInternal || Record.Linkage == sema::ReflectMetadataLinkage::ExternalDecl)
            {
                continue;
            }
            const auto Type = Record.TargetType;
            const auto& Info = Session.typeTable().get(Type);
            const auto Owner = Info.NominalDef;
            INK_TRY(CheckGenerated(Mangler.mangleTypeDesc(Type), Owner));
            if (Output.ReflectPlan->findTypeMetadata(Type))
            {
                INK_TRY(CheckGenerated(Mangler.mangleRuntimeTypeMetadata(Type), Owner));
            }
            const bool IsClass = hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsClass);
            if (IsClass)
            {
                INK_TRY(CheckGenerated(Mangler.mangleClassVTable(Type), Owner));
            }
            if (IsClass || (!Record.InterfaceIndex.empty() && !hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsInterface)))
            {
                INK_TRY(CheckGenerated(Mangler.mangleDropInPlace(Type), Owner));
                INK_TRY(CheckGenerated(Mangler.mangleDeleteThunk(Type), Owner));
                INK_TRY(CheckGenerated(Mangler.mangleInterfaceIndex(Type), Owner));
                for (const auto& Interface : Record.InterfaceIndex)
                {
                    INK_TRY(CheckGenerated(Mangler.mangleInterfaceTable(Type, Interface.InterfaceType), Owner));
                }
            }
        }
        for (const auto& Entry : Output.Reachability->closureEntryPlans())
        {
            if (Entry.Linkage != sema::MachineLinkageKind::LocalInternal)
            {
                INK_TRY(CheckGenerated(Mangler.mangleClosureEntry(Entry.Key), Entry.CallTarget));
            }
        }

        // Reserve module dynamic init names before allocating any local names.
        for (const auto& Module : Output.HirModules)
        {
            if (Module && !Module->dynamicInitEntries().empty())
            {
                const auto InitName = Mangler.mangleModuleDynamicGlobalInit(sema::ModuleId{Module->moduleId()});
                if (!InitName.empty())
                {
                    INK_TRY(CheckGenerated(InitName, {}));
                }
            }
        }

        // Validate and reserve global allocator bridge machine names when defined in this package.
        if (const auto Alloc = Output.Reachability->globalAllocator(); Alloc && Alloc->DefinedInCurrentPackage)
        {
            const auto* AllocHeader = Session.findLoadedDeclHeader(Alloc->DeclDef);
            INK_RETURN_UNEXPECTED_IF(!AllocHeader, moduleDiagnostic(LlvmMod, "missing global allocator declaration"));
            for (const hir::RuntimeEntry& Entry : {hir::runtime::HeapAlloc, hir::runtime::HeapFree})
            {
                const std::string MachineName = Session.target().decorateExternalSymbol(Entry.SymbolName, hir::toCallingConvention(Entry.Signature.Abi), true);
                if (const auto It = MachineNames.find(MachineName); It != MachineNames.end() && !It->second.Import)
                {
                    const auto& First = It->second.Header->Origin;
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(AllocHeader->Origin.Span, MachineName, "global allocator bridge collides with another external definition").source(AllocHeader->Origin.Source).related(core::DiagnosticRelatedKind::PreviousDeclaration, First.Source, First.Span).build());
                }
                // A compatible explicit import denotes this same fixed runtime entry.
                MachineNames.try_emplace(MachineName, PlannedSymbol{AllocHeader, false});
            }
        }

        struct LocalPlanItem
        {
                const sema::EmittedSymbolPlan* Plan = nullptr;
                const sema::SemDeclHeader* Header = nullptr;
                const hir::HirGlobalVar* Global = nullptr;
                std::string CandidateName;
                std::string AssignedName;
                std::string ModulePath;
                std::size_t PlanIndex = 0;
        };
        std::vector<LocalPlanItem> LocalPlans;

        const auto DeclarePlan = [&](const sema::EmittedSymbolPlan& Plan, const sema::SemDeclHeader* Header, const hir::HirGlobalVar* Global, std::string_view NameOverride) -> std::expected<void, core::Diagnostic>
        {
            if (Global != nullptr)
            {
                llvm::GlobalVariable* Gv = Globals.getOrDeclareGlobalVar(*Global, Plan.Linkage, Plan.SourceVisibility, NameOverride);
                INK_RETURN_UNEXPECTED_IF(!Gv, moduleDiagnostic(LlvmMod, "cannot declare planned global"));
                INK_TRY(CheckMachineName(*Gv, Header, Plan.Linkage));
                if (!Gv->hasLocalLinkage())
                {
                    LocalNames.reserveGlobalValue(*Gv);
                }
                if (Plan.EmitRuntimeMachineCode)
                {
                    Initializers.push_back({*Gv, *Global, Plan.Linkage});
                }
                return {};
            }

            const auto* Body = Output.Reachability->findBody({Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag});
            const auto* Detail = Body ? nullptr : Session.findFunctionDetail(Plan.Def, Plan.InstanceKey);
            INK_RETURN_UNEXPECTED_IF(Body && !Functions.checkFunctionBody(*Body), FunctionFailure("invalid planned function body"));
            const bool MissingDefinition = Plan.EmitRuntimeMachineCode && (!Body || Body->IsComptimeOnly);
            if (MissingDefinition || (!Body && !Detail))
            {
                const std::string SymLabel = Header->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header->Name)) : std::string("<anon>");
                return std::unexpected(moduleDiagnostic(LlvmMod, "missing finalized HIR for planned symbol '" + SymLabel + "'", Header->Origin.Source, Header->Origin.Span));
            }
            const auto& Sig = Body != nullptr ? Body->Signature : Detail->Signature.CanonicalSig;
            llvm::Function* Fn = Functions.getOrDeclareFunction(Plan.Def, Plan.InstanceKey, Sig, Plan.Linkage, Plan.WrapLayerDepth, Plan.SynthTag, Body != nullptr && Body->HasClosureEnvParam, Plan.SourceVisibility, NameOverride);
            INK_RETURN_UNEXPECTED_IF(!Fn, FunctionFailure("cannot lower planned function signature"));
            INK_TRY(CheckMachineName(*Fn, Header, Plan.Linkage));
            if (!Fn->hasLocalLinkage())
            {
                LocalNames.reserveGlobalValue(*Fn);
            }
            if (Plan.EmitRuntimeMachineCode)
            {
                Definitions.push_back({*Fn, *Body, Plan.Linkage});
            }
            return {};
        };

        // Pass 1: Declare all non-local planned symbols first so external names are fixed and verified.
        const auto AllPlans = Output.Reachability->symbolPlans();
        for (std::size_t PlanIdx = 0U; PlanIdx < AllPlans.size(); ++PlanIdx)
        {
            const auto& Plan = AllPlans[PlanIdx];
            if (!Plan.EmitRuntimeMachineCode && Plan.Linkage != sema::MachineLinkageKind::ExternalDecl)
            {
                continue;
            }
            const auto* Header = Session.findLoadedDeclHeader(Plan.Def);
            INK_RETURN_UNEXPECTED_IF(!Header, moduleDiagnostic(LlvmMod, "missing declaration for planned symbol"));
            const auto* Global = Plan.SynthTag == hir::SynthLifecycleTag::None ? Output.Reachability->findGlobal({Plan.Def, Plan.InstanceKey}) : nullptr;
            if (Plan.Linkage == sema::MachineLinkageKind::LocalInternal)
            {
                const sema::MangledSymbol Mangled = Global ? Mangler.mangleGlobalVarSymbol(Plan.Def, Plan.InstanceKey, Global->DirectFieldOrdinal) : Mangler.mangleFunctionSymbol(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag);
                INK_RETURN_UNEXPECTED_IF(Mangled.empty(), moduleDiagnostic(LlvmMod, "cannot mangle local planned symbol", Header->Origin.Source, Header->Origin.Span));
                const sema::ModuleInterface* Mod = Session.getModule(Plan.EmittingModule);
                LocalPlans.push_back({&Plan, Header, Global, formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi), {}, Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string{}, PlanIdx});
                continue;
            }
            INK_TRY(DeclarePlan(Plan, Header, Global, {}));
        }

        // Pass 2: Deterministically allocate `.local.N` names for LocalInternal definitions avoiding all reserved LLVM & machine names.
        std::sort(LocalPlans.begin(), LocalPlans.end(), [](const LocalPlanItem& Left, const LocalPlanItem& Right)
                  {
                      if (Left.CandidateName != Right.CandidateName)
                      {
                          return Left.CandidateName < Right.CandidateName;
                      }
                      if (const int Cmp = sema::InitHookScheduler::compareCanonicalModuleSegments(Left.ModulePath, Right.ModulePath); Cmp != 0)
                      {
                          return Cmp < 0;
                      }
                      if (Left.Header->ExpandedOrder != Right.Header->ExpandedOrder)
                      {
                          return Left.Header->ExpandedOrder < Right.Header->ExpandedOrder;
                      }
                      if (Left.Plan->WrapLayerDepth != Right.Plan->WrapLayerDepth)
                      {
                          return Left.Plan->WrapLayerDepth < Right.Plan->WrapLayerDepth;
                      }
                      if (Left.Plan->SynthTag != Right.Plan->SynthTag)
                      {
                          return static_cast<std::uint8_t>(Left.Plan->SynthTag) < static_cast<std::uint8_t>(Right.Plan->SynthTag);
                      }
                      return Left.PlanIndex < Right.PlanIndex;
                  });
        for (LocalPlanItem& Item : LocalPlans)
        {
            if (LocalNames.isAvailable(Item.CandidateName))
            {
                Item.AssignedName = Item.CandidateName;
                LocalNames.reserveLlvmName(Item.AssignedName);
            }
        }
        for (LocalPlanItem& Item : LocalPlans)
        {
            if (Item.AssignedName.empty())
            {
                Item.AssignedName = LocalNames.allocate(Item.CandidateName);
            }
            INK_TRY(DeclarePlan(*Item.Plan, Item.Header, Item.Global, Item.AssignedName));
        }

        std::vector<llvm::Constant*> CompilerUsed;
        for (const auto& Entry : Initializers)
        {
            INK_RETURN_UNEXPECTED_IF(!Globals.emitGlobalInitializer(Entry.Declaration, Entry.Global, Entry.Linkage), moduleDiagnostic(LlvmMod, "cannot lower planned global initializer"));
            if (Entry.Global.InitKind == hir::GlobalInitKind::StaticMaterialized && Entry.Global.NeedsExitDestructor)
            {
                CompilerUsed.push_back(&Entry.Declaration);
                const auto DropName = Mangler.mangleDropInPlace(Entry.Global.Type);
                INK_RETURN_UNEXPECTED_IF(DropName.empty(), FunctionFailure("invalid static global cleanup entry"));
                auto* DropType = llvm::FunctionType::get(llvm::Type::getVoidTy(LlvmMod.getContext()), {llvm::PointerType::getUnqual(LlvmMod.getContext())}, false);
                auto* Drop = LlvmMod.getFunction(DropName);
                INK_RETURN_UNEXPECTED_IF(Drop && Drop->getFunctionType() != DropType, moduleDiagnostic(LlvmMod, "incompatible static global cleanup entry"));
                if (!Drop)
                {
                    Drop = llvm::Function::Create(DropType, llvm::GlobalValue::LinkOnceODRLinkage, DropName, &LlvmMod);
                    Drop->setVisibility(llvm::GlobalValue::HiddenVisibility);
                    if (LlvmMod.getTargetTriple().isOSBinFormatCOFF())
                    {
                        Drop->setComdat(LlvmMod.getOrInsertComdat(DropName));
                    }
                    Drop->addFnAttr(llvm::Attribute::NoUnwind);
                    llvm::IRBuilder<> DropBuilder(llvm::BasicBlock::Create(LlvmMod.getContext(), "entry", Drop));
                    Functions.ActiveFunction = Drop;
                    Functions.emitDrop(Entry.Global.Type, {Drop->getArg(0U), Functions.alignmentOfType(Entry.Global.Type)}, DropBuilder);
                    Functions.ActiveFunction = nullptr;
                    INK_RETURN_UNEXPECTED_IF(Functions.Failed, FunctionFailure("cannot emit static global cleanup entry"));
                    if (Functions.canEmit(DropBuilder))
                    {
                        DropBuilder.CreateRetVoid();
                    }
                }
                else if (Drop->hasLocalLinkage())
                {
                    Drop->setLinkage(llvm::GlobalValue::LinkOnceODRLinkage);
                    Drop->setVisibility(llvm::GlobalValue::HiddenVisibility);
                    if (LlvmMod.getTargetTriple().isOSBinFormatCOFF())
                    {
                        Drop->setComdat(LlvmMod.getOrInsertComdat(DropName));
                    }
                }
                CompilerUsed.push_back(Drop);
            }
        }
        for (const auto& Entry : Definitions)
        {
            INK_RETURN_UNEXPECTED_IF(!Functions.emitDeclaredBody(Entry.Declaration, Entry.Body, Entry.Linkage), FunctionFailure("cannot lower planned function body", Entry.Body.Source, Entry.Body.Span));
            const auto* Header = Session.findLoadedDeclHeader(Entry.Body.OwnerDef);
            if (Header != nullptr && Header->isInitHook())
            {
                CompilerUsed.push_back(&Entry.Declaration);
            }
        }
        if (const auto Alloc = Output.Reachability->globalAllocator(); Alloc && Alloc->DefinedInCurrentPackage)
        {
            INK_RETURN_UNEXPECTED_IF(!Functions.emitGlobalAllocatorBridge(*Alloc), FunctionFailure("cannot emit global allocator bridge"));
        }
        INK_RETURN_UNEXPECTED_IF(!Globals.emitAllPlannedRuntimeTables(), moduleDiagnostic(LlvmMod, "cannot emit runtime type descriptors and virtual tables"));
        for (const auto& EntryPlan : Output.Reachability->closureEntryPlans())
        {
            INK_RETURN_UNEXPECTED_IF(!Globals.getOrDeclareClosureEntry(EntryPlan.Key, EntryPlan.Linkage), moduleDiagnostic(LlvmMod, "cannot declare planned closure forwarding stub"));
        }
        INK_RETURN_UNEXPECTED_IF(!Functions.emitPendingRuntimeThunks(), FunctionFailure("cannot emit runtime drop/delete thunks and interface adapters"));
        INK_RETURN_UNEXPECTED_IF(!Functions.emitPendingClosureAndFuncThunks(), FunctionFailure("cannot emit closure forwarding stubs and function value dispatch thunks"));
        const auto RegisterCleanup = [&](llvm::IRBuilder<>& Builder, hir::DefId Def, const hir::MonomorphKey* Key) -> std::expected<void, core::Diagnostic>
        {
            const auto* Global = Output.Reachability->findGlobal({Def, Key});
            INK_RETURN_UNEXPECTED_IF(!Global || !Global->DynamicInitBody, moduleDiagnostic(LlvmMod, "missing dynamic global storage plan"));
            if (!Global->NeedsExitDestructor)
            {
                return {};
            }
            llvm::GlobalVariable* Storage = Globals.findDeclaredGlobal(Def, Key);
            if (!Storage)
            {
                const auto Symbol = Mangler.mangleGlobalVarSymbol(Def, Key, Global->DirectFieldOrdinal);
                Storage = LlvmMod.getNamedGlobal(formatAotLlvmGlobalName(Symbol.Name, Symbol.IsExplicitFfi));
            }
            auto* Register = Functions.getOrDeclareRuntime(hir::runtime::RegisterGlobalDtor);
            const auto DropName = Mangler.mangleDropInPlace(Global->Type);
            INK_RETURN_UNEXPECTED_IF(!Storage || !Register || DropName.empty(), FunctionFailure("invalid global cleanup registration"));
            auto* DropType = llvm::FunctionType::get(Builder.getVoidTy(), {Builder.getPtrTy()}, false);
            auto* Drop = LlvmMod.getFunction(DropName);
            INK_RETURN_UNEXPECTED_IF(Drop && Drop->getFunctionType() != DropType, moduleDiagnostic(LlvmMod, "incompatible global cleanup entry"));
            if (!Drop)
            {
                // Use one adapter per actual type. The cleanup emitter follows
                // the same field/element order as a local object's destructor.
                Drop = llvm::Function::Create(DropType, llvm::GlobalValue::InternalLinkage, DropName, &LlvmMod);
                llvm::IRBuilder<> DropBuilder(llvm::BasicBlock::Create(LlvmMod.getContext(), "entry", Drop));
                Functions.ActiveBody = Global->DynamicInitBody;
                Functions.ActiveFunction = Drop;
                Functions.emitDrop(Global->Type, {Drop->getArg(0U), Functions.alignmentOfType(Global->Type)}, DropBuilder);
                Functions.ActiveFunction = nullptr;
                Functions.ActiveBody = nullptr;
                INK_RETURN_UNEXPECTED_IF(Functions.Failed, FunctionFailure("cannot emit global cleanup entry"));
                if (Functions.canEmit(DropBuilder))
                {
                    DropBuilder.CreateRetVoid();
                }
            }
            Builder.CreateCall(Register, {Storage, Drop});
            return {};
        };

        // The scheduler invokes instance bodies directly. Register cleanup only on normal completion.
        for (const auto& Startup : Output.InstanceStartupPlans)
        {
            for (const auto& Action : Startup.Actions)
            {
                auto* Fn = LlvmMod.getFunction(Action.MangledActionSymbol);
                INK_RETURN_UNEXPECTED_IF(!Fn || Fn->isDeclaration() || !Fn->arg_empty() || !Fn->getReturnType()->isVoidTy(), moduleDiagnostic(LlvmMod, "missing instance startup definition"));
                if (Action.Priority)
                {
                    continue;
                }
                CompilerUsed.push_back(Fn);
                const auto* Header = Session.findLoadedDeclHeader(Action.TargetDecl);
                INK_RETURN_UNEXPECTED_IF(!Header, moduleDiagnostic(LlvmMod, "missing instance initializer declaration"));
                for (auto& Block : *Fn)
                {
                    if (auto* Return = llvm::dyn_cast<llvm::ReturnInst>(Block.getTerminator()))
                    {
                        llvm::IRBuilder<> Builder(Return);
                        INK_TRY(RegisterCleanup(Builder, Action.TargetDecl, Header->Origin.HostInstanceKey));
                    }
                }
            }
        }
        for (const auto& Module : Output.HirModules)
        {
            if (!Module || Module->dynamicInitEntries().empty())
            {
                continue;
            }
            const auto Name = Mangler.mangleModuleDynamicGlobalInit(sema::ModuleId{Module->moduleId()});
            INK_RETURN_UNEXPECTED_IF(Name.empty(), moduleDiagnostic(LlvmMod, "invalid module initializer symbol"));
            const std::string MachineInitName = LocalNames.machineNameForLlvmName(Name);
            if (LlvmMod.getNamedValue(Name) || MachineNames.contains(MachineInitName))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, MachineInitName, "module dynamic initializer symbol collides with an existing symbol"));
            }
            auto* Signature = llvm::FunctionType::get(llvm::Type::getVoidTy(LlvmMod.getContext()), false);
            auto* Init = llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage, Name, &LlvmMod);
            Init->setVisibility(llvm::GlobalValue::HiddenVisibility);
            Init->addFnAttr(llvm::Attribute::NoUnwind);
            CompilerUsed.push_back(Init);
            llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(LlvmMod.getContext(), "entry", Init));
            for (const auto& Entry : Module->dynamicInitEntries())
            {
                llvm::Function* Body = Globals.findDeclaredFunction({Entry.TargetDecl, Entry.InstanceKey, 0U, hir::SynthLifecycleTag::DynamicGlobalInit});
                if (!Body)
                {
                    const auto BodyName = Mangler.mangleFunction(Entry.TargetDecl, Entry.InstanceKey, 0U, hir::SynthLifecycleTag::DynamicGlobalInit);
                    Body = LlvmMod.getFunction(BodyName);
                }
                INK_RETURN_UNEXPECTED_IF(!Body || Body->getFunctionType() != Signature || Body->isDeclaration(), moduleDiagnostic(LlvmMod, "missing dynamic global initializer body"));
                Builder.CreateCall(Body);
                INK_TRY(RegisterCleanup(Builder, Entry.TargetDecl, Entry.InstanceKey));
            }
            Builder.CreateRetVoid();
        }
        // ABI-dependent adapters and thunks can be requested lazily while lowering bodies.
        // Check their actual names too, including against imports that emitted no declaration.
        if (!Output.ExplicitSymbols.empty())
        {
            for (const auto& Value : LlvmMod.global_values())
            {
                if (Value.hasLocalLinkage() || Value.isDeclaration() || isAotLlvmLiteralName(Value.getName()))
                {
                    continue;
                }
                const auto Name = LocalNames.machineNameForGlobalValue(Value);
                if (const auto It = MachineNames.find(Name); It != MachineNames.end())
                {
                    const auto* Decl = It->second.Header;
                    if (Decl->DecodedAttrs && (Decl->DecodedAttrs->IsLinkImport || Decl->DecodedAttrs->IsLinkExport))
                    {
                        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(Decl->Origin.Span, Name, "explicit symbol collides with a generated definition").source(Decl->Origin.Source).build());
                    }
                }
            }
        }
        if (!CompilerUsed.empty())
        {
            std::vector<llvm::Constant*> UniqueUsed;
            std::unordered_set<llvm::Constant*> SeenUsed;
            for (llvm::Constant* Item : CompilerUsed)
            {
                if (SeenUsed.insert(Item).second)
                {
                    UniqueUsed.push_back(Item);
                }
            }
            auto* PtrTy = llvm::PointerType::getUnqual(LlvmMod.getContext());
            auto* ArrTy = llvm::ArrayType::get(PtrTy, UniqueUsed.size());
            auto* UsedVar = new llvm::GlobalVariable(LlvmMod, ArrTy, false, llvm::GlobalValue::AppendingLinkage, llvm::ConstantArray::get(ArrTy, UniqueUsed), "llvm.compiler.used");
            UsedVar->setSection("llvm.metadata");
        }
        return {};
    }

    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine)
    {
        INK_RETURN_UNEXPECTED_IF(Session.target() != Options.Target, core::makeDiagnostic<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Options.NormalizedTriple, "semantic session disagrees with the backend target"));
        const PackageSymbols Symbols{Session, Output};
        INK_TRY_ASSIGN(auto Backend, BackendEmitter::create(Options, &Symbols));
        llvm::LLVMContext Context;
        llvm::Module Module(PackageName, Context);
        Backend->configureModule(Module);
        INK_TRY(emitCheckedModules(Module, Session, Mangler, Output, Backend->options().NativeProviders));
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), BackendEmitResult{});
        return Backend->emitAotObjectFile(Module, Paths, DiagEngine, &Symbols);
    }
    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine)
    {
        const sema::TypeKeyEncoder TypeKeys(Session);
        const sema::SymbolMangler Mangler(Session, TypeKeys);
        return emitCheckedPackage(PackageName, Session, Mangler, Output, Options, Paths, DiagEngine);
    }
} // namespace ink::codegen
