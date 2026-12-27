#include "ink/codegen/package_emitter.h"

#include "target_checks.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/function_emitter.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Mangler.h>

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

        // Declare all planned symbols first so constants can refer to later functions and globals,
        // and verify target-decorated machine names (including Win32 calling convention suffixes) against the actual GlobalValues.
        for (const auto& Plan : Output.Reachability->symbolPlans())
        {
            if (!Plan.EmitRuntimeMachineCode && Plan.Linkage != sema::MachineLinkageKind::ExternalDecl)
            {
                continue;
            }
            const auto* Header = Session.findLoadedDeclHeader(Plan.Def);
            INK_RETURN_UNEXPECTED_IF(!Header, moduleDiagnostic(LlvmMod, "missing declaration for planned symbol"));
            if (const auto* Global = Output.Reachability->findGlobal({Plan.Def, Plan.InstanceKey}); Global != nullptr && Plan.SynthTag == hir::SynthLifecycleTag::None)
            {
                llvm::GlobalVariable* Gv = Globals.getOrDeclareGlobalVar(*Global, Plan.Linkage, Plan.SourceVisibility);
                INK_RETURN_UNEXPECTED_IF(!Gv, moduleDiagnostic(LlvmMod, "cannot declare planned global"));
                INK_TRY(CheckMachineName(*Gv, Header, Plan.Linkage));
                if (Plan.EmitRuntimeMachineCode)
                {
                    Initializers.push_back({*Gv, *Global, Plan.Linkage});
                }
                continue;
            }

            const auto* Body = Output.Reachability->findBody({Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag});
            const auto* Detail = Body ? nullptr : Session.findFunctionDetail(Plan.Def, Plan.InstanceKey);
            INK_RETURN_UNEXPECTED_IF(Body && !Functions.checkFunctionBody(*Body), FunctionFailure("invalid planned function body"));
            const bool MissingDefinition = Plan.EmitRuntimeMachineCode && (!Body || Body->IsComptimeOnly);
            INK_RETURN_UNEXPECTED_IF(MissingDefinition || (!Body && !Detail), moduleDiagnostic(LlvmMod, "missing finalized HIR for planned symbol", Header->Origin.Source, Header->Origin.Span));
            const auto& Sig = Body != nullptr ? Body->Signature : Detail->Signature.CanonicalSig;
            llvm::Function* Fn = Functions.getOrDeclareFunction(Plan.Def, Plan.InstanceKey, Sig, Plan.Linkage, Plan.WrapLayerDepth, Plan.SynthTag, Body != nullptr && Body->HasClosureEnvParam, Plan.SourceVisibility);
            INK_RETURN_UNEXPECTED_IF(!Fn, FunctionFailure("cannot lower planned function signature"));
            INK_TRY(CheckMachineName(*Fn, Header, Plan.Linkage));
            if (Plan.EmitRuntimeMachineCode)
            {
                Definitions.push_back({*Fn, *Body, Plan.Linkage});
            }
        }
        for (const auto& Entry : Initializers)
        {
            INK_RETURN_UNEXPECTED_IF(!Globals.emitGlobalInitializer(Entry.Declaration, Entry.Global, Entry.Linkage), moduleDiagnostic(LlvmMod, "cannot lower planned global initializer"));
        }
        for (const auto& Entry : Definitions)
        {
            INK_RETURN_UNEXPECTED_IF(!Functions.emitDeclaredBody(Entry.Declaration, Entry.Body, Entry.Linkage), FunctionFailure("cannot lower planned function body", Entry.Body.Source, Entry.Body.Span));
        }
        for (const auto& Module : Output.HirModules)
        {
            if (!Module || Module->dynamicInitEntries().empty())
            {
                continue;
            }
            const auto Name = Mangler.mangleModuleDynamicGlobalInit(sema::ModuleId{Module->moduleId()});
            INK_RETURN_UNEXPECTED_IF(Name.empty() || LlvmMod.getNamedValue(Name), moduleDiagnostic(LlvmMod, "invalid module initializer symbol"));
            auto* Signature = llvm::FunctionType::get(llvm::Type::getVoidTy(LlvmMod.getContext()), false);
            auto* Init = llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage, Name, &LlvmMod);
            Init->setVisibility(llvm::GlobalValue::HiddenVisibility);
            Init->addFnAttr(llvm::Attribute::NoUnwind);
            llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(LlvmMod.getContext(), "entry", Init));
            for (const auto& Entry : Module->dynamicInitEntries())
            {
                const auto BodyName = Mangler.mangleFunction(Entry.TargetDecl, Entry.InstanceKey, 0U, hir::SynthLifecycleTag::DynamicGlobalInit);
                auto* Body = LlvmMod.getFunction(BodyName);
                INK_RETURN_UNEXPECTED_IF(!Body || Body->getFunctionType() != Signature || Body->isDeclaration(), moduleDiagnostic(LlvmMod, "missing dynamic global initializer body"));
                Builder.CreateCall(Body);
                const auto* Global = Output.Reachability->findGlobal({Entry.TargetDecl, Entry.InstanceKey});
                INK_RETURN_UNEXPECTED_IF(!Global || !Global->DynamicInitBody, moduleDiagnostic(LlvmMod, "missing dynamic global storage plan"));
                if (!Global->NeedsExitDestructor)
                {
                    continue;
                }
                const auto Symbol = Mangler.mangleGlobalVarSymbol(Entry.TargetDecl, Entry.InstanceKey, Global->DirectFieldOrdinal);
                auto* Storage = LlvmMod.getNamedGlobal(formatAotLlvmGlobalName(Symbol.Name, Symbol.IsExplicitFfi));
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
            }
            Builder.CreateRetVoid();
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
