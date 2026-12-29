#include "ink/codegen/package_emitter.h"

#include "local_name_allocator.h"
#include "target_checks.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/debug_info_emitter.h"
#include "ink/codegen/function_emitter.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/target_abi.h"
#include "ink/inkmeta/container_writer.h"
#include "ink/inkmeta/program_link_verifier.h"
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

    std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, std::span<const inkmeta::NativeProviderBinding> NativeImports, DebugInfoEmitter* DebugInfo, std::vector<inkmeta::GeneratedLinkSymbol>* OutGeneratedSymbols)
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
        FunctionEmitter Functions(LlvmMod, Session, Mangler, Abi, Globals, DebugInfo);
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
            if (OutGeneratedSymbols != nullptr)
            {
                const auto* AllocHeader = Session.findLoadedDeclHeader(Alloc->DeclDef);
                const sema::TypeKeyEncoder TypeKeys(Session);
                const std::vector<std::uint8_t> DeclKeyBytes = TypeKeys.encodeStableDeclKey(Alloc->DeclDef);
                const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                const hir::TypeId VoidTy = hir::TypeTable::builtin(hir::BuiltinType::Void);
                const hir::TypeId USizeTy = hir::TypeTable::builtin(hir::BuiltinType::USize);
                const hir::TypeId U8PtrTy = Session.typeTable().internPointer(hir::TypeTable::builtin(hir::BuiltinType::U8), hir::Qualifier::Mut);

                const auto RecordBridge = [&](const hir::RuntimeEntry& Entry, hir::TypeId RetTy, std::span<const hir::SemFuncParam> Params)
                {
                    hir::SemFuncSig Sig;
                    Sig.Abi = hir::AbiKind::C;
                    Sig.ReturnType = RetTy;
                    Sig.Params = Params;
                    const auto Phys = Classifier.classifyFunctionSignature(Sig, false);
                    inkmeta::RecordPayloadWriter KeyWriter;
                    KeyWriter.writeFramedString("AllocatorBridge");
                    KeyWriter.writeFramedBytes(DeclKeyBytes);
                    KeyWriter.writeFramedString(Entry.SymbolName);
                    inkmeta::GeneratedLinkSymbol Sym;
                    Sym.FinalSymbolName = Session.target().decorateExternalSymbol(Entry.SymbolName, hir::toCallingConvention(Entry.Signature.Abi), true);
                    Sym.DefinitionKey = KeyWriter.takeBytes();
                    Sym.ProviderRole = inkmeta::GeneratedLinkSymbol::Role::AllocatorBridge;
                    Sym.SymbolKind = inkmeta::GeneratedLinkSymbol::Kind::Function;
                    if (Phys.has_value())
                    {
                        Sym.PhysicalContract = inkmeta::ProgramLinkVerifier::encodeFunctionPhysicalContract(*Phys, Session.typeTable(), Session.layoutTable(), &TypeKeys);
                    }
                    if (AllocHeader != nullptr)
                    {
                        Sym.Source = AllocHeader->Origin.Source;
                        Sym.Span = AllocHeader->Origin.Span;
                    }
                    OutGeneratedSymbols->push_back(std::move(Sym));
                };
                const std::array<hir::SemFuncParam, 2> AllocParams = {hir::SemFuncParam{USizeTy}, hir::SemFuncParam{USizeTy}};
                const std::array<hir::SemFuncParam, 3> FreeParams = {hir::SemFuncParam{U8PtrTy}, hir::SemFuncParam{USizeTy}, hir::SemFuncParam{USizeTy}};
                RecordBridge(hir::runtime::HeapAlloc, U8PtrTy, AllocParams);
                RecordBridge(hir::runtime::HeapFree, VoidTy, FreeParams);
            }
        }
        if (const auto MainDefOpt = Output.Reachability->programEntry(); MainDefOpt.has_value())
        {
            const hir::DefId MainDef = *MainDefOpt;
            const auto* MainHeader = Session.findLoadedDeclHeader(MainDef);
            const auto* MainDetail = Session.findFunctionDetail(MainDef);
            llvm::Function* InkMainFn = Globals.findDeclaredFunction({MainDef, nullptr, 0U, hir::SynthLifecycleTag::None});
            INK_RETURN_UNEXPECTED_IF(!MainHeader || !MainDetail || !InkMainFn, moduleDiagnostic(LlvmMod, "missing executable program entry declaration"));
            const hir::SemFuncSig& InkMainSig = MainDetail->Signature.CanonicalSig;
            const auto InkMainAbi = Abi.lowerFunctionSignature(InkMainSig, false);
            INK_RETURN_UNEXPECTED_IF(!InkMainAbi, moduleDiagnostic(LlvmMod, "cannot lower program entry signature"));
            const bool HasArgs = InkMainSig.Params.size() == 1U;
            const bool UseWideMain = HasArgs && LlvmMod.getTargetTriple().isWindowsMSVCEnvironment();
            const std::string_view RawHostName = UseWideMain ? "wmain" : "main";
            const std::string FinalHostName = Session.target().decorateExternalSymbol(RawHostName, target::CallingConvention::DefaultC, true);
            if (const auto It = MachineNames.find(FinalHostName); It != MachineNames.end())
            {
                const auto& First = It->second.Header->Origin;
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(MainHeader->Origin.Span, FinalHostName, "host program entry adapter collides with an explicit external symbol").source(MainHeader->Origin.Source).related(core::DiagnosticRelatedKind::PreviousDeclaration, First.Source, First.Span).build());
            }
            const std::string LlvmHostName = formatAotLlvmGlobalName(FinalHostName, true);
            INK_RETURN_UNEXPECTED_IF(LlvmMod.getNamedValue(LlvmHostName) != nullptr, core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(MainHeader->Origin.Span, FinalHostName, "host program entry adapter collides with an existing symbol").source(MainHeader->Origin.Source).build());
            MachineNames.try_emplace(FinalHostName, PlannedSymbol{MainHeader, false});
            LocalNames.reserveLlvmAndMachineName(LlvmHostName, FinalHostName);

            llvm::LLVMContext& Ctx = LlvmMod.getContext();
            llvm::Type* I8Ty = llvm::Type::getInt8Ty(Ctx);
            llvm::Type* I16Ty = llvm::Type::getInt16Ty(Ctx);
            llvm::Type* I32Ty = llvm::Type::getInt32Ty(Ctx);
            llvm::Type* USizeTy = Abi.pointerSizedIntType();
            llvm::Type* PtrTy = llvm::PointerType::getUnqual(Ctx);
            const std::uint64_t PtrBytes = static_cast<std::uint64_t>(Session.target().pointerWidth()) / 8U;
            const std::uint64_t StrBytes = PtrBytes * 2U;
            llvm::StructType* StrLlvmTy = llvm::StructType::get(Ctx, {PtrTy, USizeTy});
            llvm::StructType* SliceLlvmTy = llvm::StructType::get(Ctx, {PtrTy, USizeTy});
            llvm::FunctionType* HostFnTy = llvm::FunctionType::get(I32Ty, {I32Ty, PtrTy}, false);
            llvm::Function* HostFn = llvm::Function::Create(HostFnTy, llvm::GlobalValue::ExternalLinkage, LlvmHostName, &LlvmMod);
            HostFn->setCallingConv(llvm::CallingConv::C);
            HostFn->setVisibility(llvm::GlobalValue::DefaultVisibility);
            HostFn->addFnAttr(llvm::Attribute::NoUnwind);
            HostFn->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::None);
            CompilerUsed.push_back(HostFn);

            if (DebugInfo != nullptr && DebugInfo->enabled())
            {
                DebugInfo->attachSyntheticFunction(*HostFn, RawHostName, MainHeader->Origin.Source, MainHeader->Origin.Span);
            }

            const auto CallInkMainWithSlice = [&](llvm::IRBuilder<>& Builder, llvm::Value* SliceData, llvm::Value* SliceCount) -> llvm::Value*
            {
                llvm::SmallVector<llvm::Value*, 4> CallArgs;
                if (HasArgs)
                {
                    llvm::AllocaInst* SliceSlot = Builder.CreateAlloca(SliceLlvmTy, nullptr, "args.slice");
                    SliceSlot->setAlignment(llvm::Align(PtrBytes));
                    llvm::Value* Field0 = Builder.CreateStructGEP(SliceLlvmTy, SliceSlot, 0U);
                    llvm::Value* Field1 = Builder.CreateStructGEP(SliceLlvmTy, SliceSlot, 1U);
                    Builder.CreateAlignedStore(SliceData, Field0, llvm::Align(PtrBytes));
                    Builder.CreateAlignedStore(SliceCount, Field1, llvm::Align(PtrBytes));
                    const auto& Mapping = InkMainAbi->ParamMappings[0U];
                    if (Mapping.Role == hir::LoweredParamRole::IndirectByValPtr || Mapping.Role == hir::LoweredParamRole::IndirectCallerCopyPtr || Mapping.Role == hir::LoweredParamRole::IndirectOwnedParamPtr)
                    {
                        CallArgs.push_back(SliceSlot);
                    }
                    else if (Mapping.Role == hir::LoweredParamRole::DirectScalarOrPtr)
                    {
                        CallArgs.push_back(Builder.CreateAlignedLoad(SliceLlvmTy, SliceSlot, llvm::Align(PtrBytes)));
                    }
                    else
                    {
                        const ResultAddress SliceAddr{SliceSlot, llvm::Align(PtrBytes)};
                        for (std::uint32_t Part = 0U; Part < Mapping.LlvmArgCount; ++Part)
                        {
                            const auto& PhysParam = InkMainAbi->Physical.Params[Mapping.FirstLlvmArgIndex + Part];
                            CallArgs.push_back(Functions.packComponent(SliceAddr, PhysParam.Type, Builder));
                        }
                    }
                }
                llvm::CallInst* Call = Builder.CreateCall(InkMainFn, CallArgs, "main.ret");
                Call->setCallingConv(InkMainAbi->CallingConv);
                return Call;
            };

            llvm::BasicBlock* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", HostFn);
            llvm::IRBuilder<> Builder(EntryBB);
            if (!HasArgs)
            {
                llvm::Value* RetVal = CallInkMainWithSlice(Builder, nullptr, nullptr);
                Builder.CreateRet(RetVal);
            }
            else
            {
                llvm::Function* HeapAllocFn = Functions.getOrDeclareRuntime(hir::runtime::HeapAlloc);
                llvm::Function* HeapFreeFn = Functions.getOrDeclareRuntime(hir::runtime::HeapFree);
                llvm::Function* StrFreeFn = Functions.getOrDeclareRuntime(hir::runtime::StringFree);
                llvm::Function* ReportInvalidFn = Functions.getOrDeclareRuntime(hir::runtime::ReportInvalidArgv);
                INK_RETURN_UNEXPECTED_IF(!HeapAllocFn || !HeapFreeFn || !StrFreeFn || !ReportInvalidFn, FunctionFailure("missing runtime entries for host entry adapter"));

                llvm::Value* Argc = HostFn->getArg(0U);
                llvm::Value* Argv = HostFn->getArg(1U);
                llvm::Value* HasUser = Builder.CreateICmpSGT(Argc, llvm::ConstantInt::get(I32Ty, 1));
                llvm::Value* UserCount32 = Builder.CreateSelect(HasUser, Builder.CreateSub(Argc, llvm::ConstantInt::get(I32Ty, 1)), llvm::ConstantInt::get(I32Ty, 0));
                llvm::Value* UserCount = Builder.CreateZExt(UserCount32, USizeTy);

                llvm::BasicBlock* EmptyBB = llvm::BasicBlock::Create(Ctx, "args.empty", HostFn);
                llvm::BasicBlock* AllocBB = llvm::BasicBlock::Create(Ctx, "args.alloc", HostFn);
                llvm::BasicBlock* LoopCondBB = llvm::BasicBlock::Create(Ctx, "args.loop.cond", HostFn);
                llvm::BasicBlock* LoopBodyBB = llvm::BasicBlock::Create(Ctx, "args.loop.body", HostFn);
                llvm::BasicBlock* StoreStrBB = llvm::BasicBlock::Create(Ctx, "args.store", HostFn);
                llvm::BasicBlock* InvalidBB = llvm::BasicBlock::Create(Ctx, "args.invalid", HostFn);
                llvm::BasicBlock* CallMainBB = llvm::BasicBlock::Create(Ctx, "args.call", HostFn);

                Builder.CreateCondBr(Builder.CreateICmpEQ(UserCount, llvm::ConstantInt::get(USizeTy, 0U)), EmptyBB, AllocBB);

                Builder.SetInsertPoint(EmptyBB);
                llvm::Value* EmptyRet = CallInkMainWithSlice(Builder, llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(PtrTy)), llvm::ConstantInt::get(USizeTy, 0U));
                Builder.CreateRet(EmptyRet);

                Builder.SetInsertPoint(AllocBB);
                llvm::Value* ArrBytes = Builder.CreateMul(UserCount, llvm::ConstantInt::get(USizeTy, StrBytes));
                llvm::Value* ArrPtr = Builder.CreateCall(HeapAllocFn, {ArrBytes, llvm::ConstantInt::get(USizeTy, PtrBytes)});
                llvm::AllocaInst* IdxSlot = Builder.CreateAlloca(USizeTy, nullptr, "arg.idx");
                Builder.CreateStore(llvm::ConstantInt::get(USizeTy, 0U), IdxSlot);
                llvm::AllocaInst* DecodedBufSlot = Builder.CreateAlloca(PtrTy, nullptr, "dec.buf");
                llvm::AllocaInst* DecodedLenSlot = Builder.CreateAlloca(USizeTy, nullptr, "dec.len");
                Builder.CreateBr(LoopCondBB);

                Builder.SetInsertPoint(LoopCondBB);
                llvm::Value* CurIdx = Builder.CreateLoad(USizeTy, IdxSlot);
                Builder.CreateCondBr(Builder.CreateICmpULT(CurIdx, UserCount), LoopBodyBB, CallMainBB);

                Builder.SetInsertPoint(LoopBodyBB);
                llvm::Value* ArgvIdx = Builder.CreateAdd(CurIdx, llvm::ConstantInt::get(USizeTy, 1U));
                llvm::Value* RawSlotPtr = Builder.CreateGEP(PtrTy, Argv, ArgvIdx);
                llvm::Value* RawStrPtr = Builder.CreateLoad(PtrTy, RawSlotPtr);

                if (!UseWideMain)
                {
                    // Strict UTF-8 validation and byte-length scan.
                    llvm::AllocaInst* PosSlot = Builder.CreateAlloca(USizeTy, nullptr, "utf8.pos");
                    Builder.CreateStore(llvm::ConstantInt::get(USizeTy, 0U), PosSlot);
                    llvm::BasicBlock* ScanBB = llvm::BasicBlock::Create(Ctx, "utf8.scan", HostFn);
                    llvm::BasicBlock* Check2BB = llvm::BasicBlock::Create(Ctx, "utf8.c2", HostFn);
                    llvm::BasicBlock* Check3BB = llvm::BasicBlock::Create(Ctx, "utf8.c3", HostFn);
                    llvm::BasicBlock* Check4BB = llvm::BasicBlock::Create(Ctx, "utf8.c4", HostFn);
                    llvm::BasicBlock* ValidCopyBB = llvm::BasicBlock::Create(Ctx, "utf8.copy", HostFn);
                    Builder.CreateBr(ScanBB);

                    const auto InRange = [&](llvm::IRBuilder<>& B, llvm::Value* Val, std::uint8_t Lo, std::uint8_t Hi) -> llvm::Value*
                    {
                        return B.CreateAnd(B.CreateICmpUGE(Val, llvm::ConstantInt::get(I8Ty, Lo)), B.CreateICmpULE(Val, llvm::ConstantInt::get(I8Ty, Hi)));
                    };

                    Builder.SetInsertPoint(ScanBB);
                    llvm::Value* Pos = Builder.CreateLoad(USizeTy, PosSlot);
                    llvm::Value* B0 = Builder.CreateLoad(I8Ty, Builder.CreateGEP(I8Ty, RawStrPtr, Pos));
                    llvm::BasicBlock* NonZeroBB = llvm::BasicBlock::Create(Ctx, "utf8.nz", HostFn);
                    Builder.CreateCondBr(Builder.CreateICmpEQ(B0, llvm::ConstantInt::get(I8Ty, 0U)), ValidCopyBB, NonZeroBB);

                    Builder.SetInsertPoint(NonZeroBB);
                    llvm::BasicBlock* AsciiBB = llvm::BasicBlock::Create(Ctx, "utf8.ascii", HostFn);
                    Builder.CreateCondBr(Builder.CreateICmpULT(B0, llvm::ConstantInt::get(I8Ty, 0x80U)), AsciiBB, Check2BB);

                    Builder.SetInsertPoint(AsciiBB);
                    Builder.CreateStore(Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 1U)), PosSlot);
                    Builder.CreateBr(ScanBB);

                    Builder.SetInsertPoint(Check2BB);
                    llvm::BasicBlock* Lead2BB = llvm::BasicBlock::Create(Ctx, "utf8.l2", HostFn);
                    Builder.CreateCondBr(InRange(Builder, B0, 0xC2U, 0xDFU), Lead2BB, Check3BB);

                    Builder.SetInsertPoint(Lead2BB);
                    llvm::Value* B1_2 = Builder.CreateLoad(I8Ty, Builder.CreateGEP(I8Ty, RawStrPtr, Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 1U))));
                    llvm::BasicBlock* Ok2BB = llvm::BasicBlock::Create(Ctx, "utf8.ok2", HostFn);
                    Builder.CreateCondBr(InRange(Builder, B1_2, 0x80U, 0xBFU), Ok2BB, InvalidBB);
                    Builder.SetInsertPoint(Ok2BB);
                    Builder.CreateStore(Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 2U)), PosSlot);
                    Builder.CreateBr(ScanBB);

                    Builder.SetInsertPoint(Check3BB);
                    llvm::BasicBlock* Lead3BB = llvm::BasicBlock::Create(Ctx, "utf8.l3", HostFn);
                    Builder.CreateCondBr(InRange(Builder, B0, 0xE0U, 0xEFU), Lead3BB, Check4BB);

                    Builder.SetInsertPoint(Lead3BB);
                    llvm::Value* B1_3 = Builder.CreateLoad(I8Ty, Builder.CreateGEP(I8Ty, RawStrPtr, Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 1U))));
                    llvm::Value* B1Lo3 = Builder.CreateSelect(Builder.CreateICmpEQ(B0, llvm::ConstantInt::get(I8Ty, 0xE0U)), llvm::ConstantInt::get(I8Ty, 0xA0U), llvm::ConstantInt::get(I8Ty, 0x80U));
                    llvm::Value* B1Hi3 = Builder.CreateSelect(Builder.CreateICmpEQ(B0, llvm::ConstantInt::get(I8Ty, 0xEDU)), llvm::ConstantInt::get(I8Ty, 0x9FU), llvm::ConstantInt::get(I8Ty, 0xBFU));
                    llvm::Value* B1Ok3 = Builder.CreateAnd(Builder.CreateICmpUGE(B1_3, B1Lo3), Builder.CreateICmpULE(B1_3, B1Hi3));
                    llvm::BasicBlock* Check3B2BB = llvm::BasicBlock::Create(Ctx, "utf8.l3b2", HostFn);
                    Builder.CreateCondBr(B1Ok3, Check3B2BB, InvalidBB);

                    Builder.SetInsertPoint(Check3B2BB);
                    llvm::Value* B2_3 = Builder.CreateLoad(I8Ty, Builder.CreateGEP(I8Ty, RawStrPtr, Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 2U))));
                    llvm::BasicBlock* Ok3BB = llvm::BasicBlock::Create(Ctx, "utf8.ok3", HostFn);
                    Builder.CreateCondBr(InRange(Builder, B2_3, 0x80U, 0xBFU), Ok3BB, InvalidBB);
                    Builder.SetInsertPoint(Ok3BB);
                    Builder.CreateStore(Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 3U)), PosSlot);
                    Builder.CreateBr(ScanBB);

                    Builder.SetInsertPoint(Check4BB);
                    llvm::BasicBlock* Lead4BB = llvm::BasicBlock::Create(Ctx, "utf8.l4", HostFn);
                    Builder.CreateCondBr(InRange(Builder, B0, 0xF0U, 0xF4U), Lead4BB, InvalidBB);

                    Builder.SetInsertPoint(Lead4BB);
                    llvm::Value* B1_4 = Builder.CreateLoad(I8Ty, Builder.CreateGEP(I8Ty, RawStrPtr, Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 1U))));
                    llvm::Value* B1Lo4 = Builder.CreateSelect(Builder.CreateICmpEQ(B0, llvm::ConstantInt::get(I8Ty, 0xF0U)), llvm::ConstantInt::get(I8Ty, 0x90U), llvm::ConstantInt::get(I8Ty, 0x80U));
                    llvm::Value* B1Hi4 = Builder.CreateSelect(Builder.CreateICmpEQ(B0, llvm::ConstantInt::get(I8Ty, 0xF4U)), llvm::ConstantInt::get(I8Ty, 0x8FU), llvm::ConstantInt::get(I8Ty, 0xBFU));
                    llvm::Value* B1Ok4 = Builder.CreateAnd(Builder.CreateICmpUGE(B1_4, B1Lo4), Builder.CreateICmpULE(B1_4, B1Hi4));
                    llvm::BasicBlock* Check4B2BB = llvm::BasicBlock::Create(Ctx, "utf8.l4b2", HostFn);
                    Builder.CreateCondBr(B1Ok4, Check4B2BB, InvalidBB);

                    Builder.SetInsertPoint(Check4B2BB);
                    llvm::Value* B2_4 = Builder.CreateLoad(I8Ty, Builder.CreateGEP(I8Ty, RawStrPtr, Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 2U))));
                    llvm::BasicBlock* Check4B3BB = llvm::BasicBlock::Create(Ctx, "utf8.l4b3", HostFn);
                    Builder.CreateCondBr(InRange(Builder, B2_4, 0x80U, 0xBFU), Check4B3BB, InvalidBB);

                    Builder.SetInsertPoint(Check4B3BB);
                    llvm::Value* B3_4 = Builder.CreateLoad(I8Ty, Builder.CreateGEP(I8Ty, RawStrPtr, Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 3U))));
                    llvm::BasicBlock* Ok4BB = llvm::BasicBlock::Create(Ctx, "utf8.ok4", HostFn);
                    Builder.CreateCondBr(InRange(Builder, B3_4, 0x80U, 0xBFU), Ok4BB, InvalidBB);
                    Builder.SetInsertPoint(Ok4BB);
                    Builder.CreateStore(Builder.CreateAdd(Pos, llvm::ConstantInt::get(USizeTy, 4U)), PosSlot);
                    Builder.CreateBr(ScanBB);

                    Builder.SetInsertPoint(ValidCopyBB);
                    llvm::Value* ByteLen = Builder.CreateLoad(USizeTy, PosSlot);
                    llvm::Value* Buf = Builder.CreateCall(HeapAllocFn, {Builder.CreateAdd(ByteLen, llvm::ConstantInt::get(USizeTy, 1U)), llvm::ConstantInt::get(USizeTy, 1U)});
                    Builder.CreateMemCpy(Buf, llvm::Align(1U), RawStrPtr, llvm::Align(1U), ByteLen);
                    Builder.CreateStore(llvm::ConstantInt::get(I8Ty, 0U), Builder.CreateGEP(I8Ty, Buf, ByteLen));
                    Builder.CreateStore(Buf, DecodedBufSlot);
                    Builder.CreateStore(ByteLen, DecodedLenSlot);
                    Builder.CreateBr(StoreStrBB);
                }
                else
                {
                    // Windows MSVC wmain: strict UTF-16 -> UTF-8 two-pass validation and encoding.
                    llvm::AllocaInst* WPosSlot = Builder.CreateAlloca(USizeTy, nullptr, "utf16.wpos");
                    llvm::AllocaInst* OutLenSlot = Builder.CreateAlloca(USizeTy, nullptr, "utf16.outlen");
                    Builder.CreateStore(llvm::ConstantInt::get(USizeTy, 0U), WPosSlot);
                    Builder.CreateStore(llvm::ConstantInt::get(USizeTy, 0U), OutLenSlot);
                    llvm::BasicBlock* CountLoopBB = llvm::BasicBlock::Create(Ctx, "utf16.count", HostFn);
                    llvm::BasicBlock* CountNzBB = llvm::BasicBlock::Create(Ctx, "utf16.count.nz", HostFn);
                    llvm::BasicBlock* CountLowBB = llvm::BasicBlock::Create(Ctx, "utf16.count.low", HostFn);
                    llvm::BasicBlock* CountHighBB = llvm::BasicBlock::Create(Ctx, "utf16.count.hi", HostFn);
                    llvm::BasicBlock* CountSurrBB = llvm::BasicBlock::Create(Ctx, "utf16.count.surr", HostFn);
                    llvm::BasicBlock* CountHighSurrBB = llvm::BasicBlock::Create(Ctx, "utf16.count.hsurr", HostFn);
                    llvm::BasicBlock* CountBmp3BB = llvm::BasicBlock::Create(Ctx, "utf16.count.bmp3", HostFn);
                    llvm::BasicBlock* AllocUtf8BB = llvm::BasicBlock::Create(Ctx, "utf16.alloc", HostFn);
                    Builder.CreateBr(CountLoopBB);

                    Builder.SetInsertPoint(CountLoopBB);
                    llvm::Value* WPos = Builder.CreateLoad(USizeTy, WPosSlot);
                    llvm::Value* Unit = Builder.CreateLoad(I16Ty, Builder.CreateGEP(I16Ty, RawStrPtr, WPos));
                    Builder.CreateCondBr(Builder.CreateICmpEQ(Unit, llvm::ConstantInt::get(I16Ty, 0U)), AllocUtf8BB, CountNzBB);

                    Builder.SetInsertPoint(CountNzBB);
                    llvm::BasicBlock* Count1BB = llvm::BasicBlock::Create(Ctx, "utf16.c1", HostFn);
                    Builder.CreateCondBr(Builder.CreateICmpULT(Unit, llvm::ConstantInt::get(I16Ty, 0x80U)), Count1BB, CountLowBB);
                    Builder.SetInsertPoint(Count1BB);
                    Builder.CreateStore(Builder.CreateAdd(Builder.CreateLoad(USizeTy, OutLenSlot), llvm::ConstantInt::get(USizeTy, 1U)), OutLenSlot);
                    Builder.CreateStore(Builder.CreateAdd(WPos, llvm::ConstantInt::get(USizeTy, 1U)), WPosSlot);
                    Builder.CreateBr(CountLoopBB);

                    Builder.SetInsertPoint(CountLowBB);
                    llvm::BasicBlock* Count2BB = llvm::BasicBlock::Create(Ctx, "utf16.c2", HostFn);
                    Builder.CreateCondBr(Builder.CreateICmpULT(Unit, llvm::ConstantInt::get(I16Ty, 0x800U)), Count2BB, CountHighBB);
                    Builder.SetInsertPoint(Count2BB);
                    Builder.CreateStore(Builder.CreateAdd(Builder.CreateLoad(USizeTy, OutLenSlot), llvm::ConstantInt::get(USizeTy, 2U)), OutLenSlot);
                    Builder.CreateStore(Builder.CreateAdd(WPos, llvm::ConstantInt::get(USizeTy, 1U)), WPosSlot);
                    Builder.CreateBr(CountLoopBB);

                    Builder.SetInsertPoint(CountHighBB);
                    llvm::Value* IsSurr = Builder.CreateAnd(Builder.CreateICmpUGE(Unit, llvm::ConstantInt::get(I16Ty, 0xD800U)), Builder.CreateICmpULE(Unit, llvm::ConstantInt::get(I16Ty, 0xDFFFU)));
                    Builder.CreateCondBr(IsSurr, CountSurrBB, CountBmp3BB);

                    Builder.SetInsertPoint(CountSurrBB);
                    llvm::Value* IsHiSurr = Builder.CreateICmpULE(Unit, llvm::ConstantInt::get(I16Ty, 0xDBFFU));
                    Builder.CreateCondBr(IsHiSurr, CountHighSurrBB, InvalidBB);

                    Builder.SetInsertPoint(CountHighSurrBB);
                    llvm::Value* NextUnit = Builder.CreateLoad(I16Ty, Builder.CreateGEP(I16Ty, RawStrPtr, Builder.CreateAdd(WPos, llvm::ConstantInt::get(USizeTy, 1U))));
                    llvm::Value* IsLoSurr = Builder.CreateAnd(Builder.CreateICmpUGE(NextUnit, llvm::ConstantInt::get(I16Ty, 0xDC00U)), Builder.CreateICmpULE(NextUnit, llvm::ConstantInt::get(I16Ty, 0xDFFFU)));
                    llvm::BasicBlock* Count4BB = llvm::BasicBlock::Create(Ctx, "utf16.c4", HostFn);
                    Builder.CreateCondBr(IsLoSurr, Count4BB, InvalidBB);
                    Builder.SetInsertPoint(Count4BB);
                    Builder.CreateStore(Builder.CreateAdd(Builder.CreateLoad(USizeTy, OutLenSlot), llvm::ConstantInt::get(USizeTy, 4U)), OutLenSlot);
                    Builder.CreateStore(Builder.CreateAdd(WPos, llvm::ConstantInt::get(USizeTy, 2U)), WPosSlot);
                    Builder.CreateBr(CountLoopBB);

                    Builder.SetInsertPoint(CountBmp3BB);
                    Builder.CreateStore(Builder.CreateAdd(Builder.CreateLoad(USizeTy, OutLenSlot), llvm::ConstantInt::get(USizeTy, 3U)), OutLenSlot);
                    Builder.CreateStore(Builder.CreateAdd(WPos, llvm::ConstantInt::get(USizeTy, 1U)), WPosSlot);
                    Builder.CreateBr(CountLoopBB);

                    // Pass 2: allocate and write validated UTF-8 bytes.
                    Builder.SetInsertPoint(AllocUtf8BB);
                    llvm::Value* TotalUtf8 = Builder.CreateLoad(USizeTy, OutLenSlot);
                    llvm::Value* Buf = Builder.CreateCall(HeapAllocFn, {Builder.CreateAdd(TotalUtf8, llvm::ConstantInt::get(USizeTy, 1U)), llvm::ConstantInt::get(USizeTy, 1U)});
                    llvm::AllocaInst* WritePosSlot = Builder.CreateAlloca(USizeTy, nullptr, "utf16.outpos");
                    Builder.CreateStore(llvm::ConstantInt::get(USizeTy, 0U), WPosSlot);
                    Builder.CreateStore(llvm::ConstantInt::get(USizeTy, 0U), WritePosSlot);
                    llvm::BasicBlock* EncLoopBB = llvm::BasicBlock::Create(Ctx, "utf16.enc", HostFn);
                    llvm::BasicBlock* EncNzBB = llvm::BasicBlock::Create(Ctx, "utf16.enc.nz", HostFn);
                    llvm::BasicBlock* Enc1BB = llvm::BasicBlock::Create(Ctx, "utf16.enc1", HostFn);
                    llvm::BasicBlock* EncLowBB = llvm::BasicBlock::Create(Ctx, "utf16.enc.low", HostFn);
                    llvm::BasicBlock* Enc2BB = llvm::BasicBlock::Create(Ctx, "utf16.enc2", HostFn);
                    llvm::BasicBlock* EncHighBB = llvm::BasicBlock::Create(Ctx, "utf16.enc.hi", HostFn);
                    llvm::BasicBlock* Enc4BB = llvm::BasicBlock::Create(Ctx, "utf16.enc4", HostFn);
                    llvm::BasicBlock* Enc3BB = llvm::BasicBlock::Create(Ctx, "utf16.enc3", HostFn);
                    llvm::BasicBlock* EncDoneBB = llvm::BasicBlock::Create(Ctx, "utf16.enc.done", HostFn);
                    Builder.CreateBr(EncLoopBB);

                    Builder.SetInsertPoint(EncLoopBB);
                    llvm::Value* EWPos = Builder.CreateLoad(USizeTy, WPosSlot);
                    llvm::Value* EOutPos = Builder.CreateLoad(USizeTy, WritePosSlot);
                    llvm::Value* EUnit = Builder.CreateLoad(I16Ty, Builder.CreateGEP(I16Ty, RawStrPtr, EWPos));
                    Builder.CreateCondBr(Builder.CreateICmpEQ(EUnit, llvm::ConstantInt::get(I16Ty, 0U)), EncDoneBB, EncNzBB);

                    Builder.SetInsertPoint(EncNzBB);
                    Builder.CreateCondBr(Builder.CreateICmpULT(EUnit, llvm::ConstantInt::get(I16Ty, 0x80U)), Enc1BB, EncLowBB);

                    Builder.SetInsertPoint(Enc1BB);
                    Builder.CreateStore(Builder.CreateTrunc(EUnit, I8Ty), Builder.CreateGEP(I8Ty, Buf, EOutPos));
                    Builder.CreateStore(Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 1U)), WritePosSlot);
                    Builder.CreateStore(Builder.CreateAdd(EWPos, llvm::ConstantInt::get(USizeTy, 1U)), WPosSlot);
                    Builder.CreateBr(EncLoopBB);

                    Builder.SetInsertPoint(EncLowBB);
                    Builder.CreateCondBr(Builder.CreateICmpULT(EUnit, llvm::ConstantInt::get(I16Ty, 0x800U)), Enc2BB, EncHighBB);

                    Builder.SetInsertPoint(Enc2BB);
                    llvm::Value* U32_2 = Builder.CreateZExt(EUnit, I32Ty);
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0xC0U), Builder.CreateLShr(U32_2, 6U)), I8Ty), Builder.CreateGEP(I8Ty, Buf, EOutPos));
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0x80U), Builder.CreateAnd(U32_2, 0x3FU)), I8Ty), Builder.CreateGEP(I8Ty, Buf, Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 1U))));
                    Builder.CreateStore(Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 2U)), WritePosSlot);
                    Builder.CreateStore(Builder.CreateAdd(EWPos, llvm::ConstantInt::get(USizeTy, 1U)), WPosSlot);
                    Builder.CreateBr(EncLoopBB);

                    Builder.SetInsertPoint(EncHighBB);
                    llvm::Value* EIsHiSurr = Builder.CreateAnd(Builder.CreateICmpUGE(EUnit, llvm::ConstantInt::get(I16Ty, 0xD800U)), Builder.CreateICmpULE(EUnit, llvm::ConstantInt::get(I16Ty, 0xDBFFU)));
                    Builder.CreateCondBr(EIsHiSurr, Enc4BB, Enc3BB);

                    Builder.SetInsertPoint(Enc4BB);
                    llvm::Value* EUnit2 = Builder.CreateLoad(I16Ty, Builder.CreateGEP(I16Ty, RawStrPtr, Builder.CreateAdd(EWPos, llvm::ConstantInt::get(USizeTy, 1U))));
                    llvm::Value* HiPart = Builder.CreateShl(Builder.CreateSub(Builder.CreateZExt(EUnit, I32Ty), llvm::ConstantInt::get(I32Ty, 0xD800U)), 10U);
                    llvm::Value* LoPart = Builder.CreateSub(Builder.CreateZExt(EUnit2, I32Ty), llvm::ConstantInt::get(I32Ty, 0xDC00U));
                    llvm::Value* Cp = Builder.CreateAdd(llvm::ConstantInt::get(I32Ty, 0x10000U), Builder.CreateOr(HiPart, LoPart));
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0xF0U), Builder.CreateLShr(Cp, 18U)), I8Ty), Builder.CreateGEP(I8Ty, Buf, EOutPos));
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0x80U), Builder.CreateAnd(Builder.CreateLShr(Cp, 12U), 0x3FU)), I8Ty), Builder.CreateGEP(I8Ty, Buf, Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 1U))));
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0x80U), Builder.CreateAnd(Builder.CreateLShr(Cp, 6U), 0x3FU)), I8Ty), Builder.CreateGEP(I8Ty, Buf, Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 2U))));
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0x80U), Builder.CreateAnd(Cp, 0x3FU)), I8Ty), Builder.CreateGEP(I8Ty, Buf, Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 3U))));
                    Builder.CreateStore(Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 4U)), WritePosSlot);
                    Builder.CreateStore(Builder.CreateAdd(EWPos, llvm::ConstantInt::get(USizeTy, 2U)), WPosSlot);
                    Builder.CreateBr(EncLoopBB);

                    Builder.SetInsertPoint(Enc3BB);
                    llvm::Value* U32_3 = Builder.CreateZExt(EUnit, I32Ty);
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0xE0U), Builder.CreateLShr(U32_3, 12U)), I8Ty), Builder.CreateGEP(I8Ty, Buf, EOutPos));
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0x80U), Builder.CreateAnd(Builder.CreateLShr(U32_3, 6U), 0x3FU)), I8Ty), Builder.CreateGEP(I8Ty, Buf, Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 1U))));
                    Builder.CreateStore(Builder.CreateTrunc(Builder.CreateOr(llvm::ConstantInt::get(I32Ty, 0x80U), Builder.CreateAnd(U32_3, 0x3FU)), I8Ty), Builder.CreateGEP(I8Ty, Buf, Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 2U))));
                    Builder.CreateStore(Builder.CreateAdd(EOutPos, llvm::ConstantInt::get(USizeTy, 3U)), WritePosSlot);
                    Builder.CreateStore(Builder.CreateAdd(EWPos, llvm::ConstantInt::get(USizeTy, 1U)), WPosSlot);
                    Builder.CreateBr(EncLoopBB);

                    Builder.SetInsertPoint(EncDoneBB);
                    Builder.CreateStore(llvm::ConstantInt::get(I8Ty, 0U), Builder.CreateGEP(I8Ty, Buf, TotalUtf8));
                    Builder.CreateStore(Buf, DecodedBufSlot);
                    Builder.CreateStore(TotalUtf8, DecodedLenSlot);
                    Builder.CreateBr(StoreStrBB);
                }

                // Store constructed heap string at ArrPtr[CurIdx] and advance loop.
                Builder.SetInsertPoint(StoreStrBB);
                llvm::Value* StoreIdx = Builder.CreateLoad(USizeTy, IdxSlot);
                llvm::Value* ElemPtr = Builder.CreateGEP(StrLlvmTy, ArrPtr, StoreIdx);
                Builder.CreateAlignedStore(Builder.CreateLoad(PtrTy, DecodedBufSlot), Builder.CreateStructGEP(StrLlvmTy, ElemPtr, 0U), llvm::Align(PtrBytes));
                Builder.CreateAlignedStore(Builder.CreateLoad(USizeTy, DecodedLenSlot), Builder.CreateStructGEP(StrLlvmTy, ElemPtr, 1U), llvm::Align(PtrBytes));
                Builder.CreateStore(Builder.CreateAdd(StoreIdx, llvm::ConstantInt::get(USizeTy, 1U)), IdxSlot);
                Builder.CreateBr(LoopCondBB);

                const auto EmitReverseFree = [&](llvm::IRBuilder<>& B, llvm::Value* CountToFree, std::string_view Prefix)
                {
                    llvm::AllocaInst* FreeSlot = B.CreateAlloca(USizeTy, nullptr, std::string(Prefix) + ".k");
                    B.CreateStore(CountToFree, FreeSlot);
                    llvm::BasicBlock* FreeCond = llvm::BasicBlock::Create(Ctx, std::string(Prefix) + ".cond", HostFn);
                    llvm::BasicBlock* FreeBody = llvm::BasicBlock::Create(Ctx, std::string(Prefix) + ".body", HostFn);
                    llvm::BasicBlock* FreeDone = llvm::BasicBlock::Create(Ctx, std::string(Prefix) + ".done", HostFn);
                    B.CreateBr(FreeCond);
                    B.SetInsertPoint(FreeCond);
                    llvm::Value* K = B.CreateLoad(USizeTy, FreeSlot);
                    B.CreateCondBr(B.CreateICmpUGT(K, llvm::ConstantInt::get(USizeTy, 0U)), FreeBody, FreeDone);
                    B.SetInsertPoint(FreeBody);
                    llvm::Value* Prev = B.CreateSub(K, llvm::ConstantInt::get(USizeTy, 1U));
                    B.CreateStore(Prev, FreeSlot);
                    B.CreateCall(StrFreeFn, {B.CreateGEP(StrLlvmTy, ArrPtr, Prev)});
                    B.CreateBr(FreeCond);
                    B.SetInsertPoint(FreeDone);
                    B.CreateCall(HeapFreeFn, {ArrPtr, ArrBytes, llvm::ConstantInt::get(USizeTy, PtrBytes)});
                };

                // Decoding error: reverse-free already constructed prefix [0..CurIdx-1], report 1-based index, return 1.
                Builder.SetInsertPoint(InvalidBB);
                llvm::Value* FailedIdx = Builder.CreateLoad(USizeTy, IdxSlot);
                EmitReverseFree(Builder, FailedIdx, "inv.free");
                Builder.CreateCall(ReportInvalidFn, {Builder.CreateAdd(FailedIdx, llvm::ConstantInt::get(USizeTy, 1U))});
                Builder.CreateRet(llvm::ConstantInt::get(I32Ty, 1));

                // All args decoded: call Ink main, reverse-free all args, return exit status.
                Builder.SetInsertPoint(CallMainBB);
                llvm::Value* MainRet = CallInkMainWithSlice(Builder, ArrPtr, UserCount);
                EmitReverseFree(Builder, UserCount, "ok.free");
                Builder.CreateRet(MainRet);
            }

            if (OutGeneratedSymbols != nullptr)
            {
                const sema::TypeKeyEncoder TypeKeys(Session);
                const hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                const hir::TypeId I32SemTy = hir::TypeTable::builtin(hir::BuiltinType::I32);
                const hir::TypeId CharUnitTy = UseWideMain ? hir::TypeTable::builtin(hir::BuiltinType::U16) : hir::TypeTable::builtin(hir::BuiltinType::U8);
                const hir::TypeId ArgvSemTy = Session.typeTable().internPointer(Session.typeTable().internPointer(CharUnitTy, hir::Qualifier::Mut), hir::Qualifier::Mut);
                const std::array<hir::SemFuncParam, 2> HostParams = {hir::SemFuncParam{I32SemTy}, hir::SemFuncParam{ArgvSemTy}};
                hir::SemFuncSig HostSig;
                HostSig.Abi = hir::AbiKind::C;
                HostSig.ReturnType = I32SemTy;
                HostSig.Params = HostParams;
                const auto HostPhys = Classifier.classifyFunctionSignature(HostSig, false);

                inkmeta::RecordPayloadWriter KeyWriter;
                KeyWriter.writeFramedString("ProgramEntry");
                KeyWriter.writeFramedBytes(TypeKeys.encodeStableDeclKey(MainDef));

                inkmeta::GeneratedLinkSymbol EntrySym;
                EntrySym.FinalSymbolName = FinalHostName;
                EntrySym.DefinitionKey = KeyWriter.takeBytes();
                EntrySym.ProviderRole = inkmeta::GeneratedLinkSymbol::Role::Generated;
                EntrySym.SymbolKind = inkmeta::GeneratedLinkSymbol::Kind::Function;
                if (HostPhys.has_value())
                {
                    EntrySym.PhysicalContract = inkmeta::ProgramLinkVerifier::encodeFunctionPhysicalContract(*HostPhys, Session.typeTable(), Session.layoutTable(), &TypeKeys);
                }
                EntrySym.Source = MainHeader->Origin.Source;
                EntrySym.Span = MainHeader->Origin.Span;
                OutGeneratedSymbols->push_back(std::move(EntrySym));
            }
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
        DebugInfoEmitter DebugEmitter(Module, Session, Options.DebugInfo, Options.OptLevel != CodeGenOptLevel::O0);
        std::vector<inkmeta::GeneratedLinkSymbol> GeneratedSymbols;
        INK_TRY(emitCheckedModules(Module, Session, Mangler, Output, Backend->options().NativeProviders, &DebugEmitter, &GeneratedSymbols));
        DebugEmitter.finalize();
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), BackendEmitResult{});
        auto EmitRes = Backend->emitAotObjectFile(Module, Paths, DiagEngine, &Symbols);
        if (EmitRes)
        {
            EmitRes->GeneratedSymbols = std::move(GeneratedSymbols);
        }
        return EmitRes;
    }
    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine)
    {
        const sema::TypeKeyEncoder TypeKeys(Session);
        const sema::SymbolMangler Mangler(Session, TypeKeys);
        return emitCheckedPackage(PackageName, Session, Mangler, Output, Options, Paths, DiagEngine);
    }
} // namespace ink::codegen
