#include "ink/codegen/package_emitter.h"

#include "target_checks.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/function_emitter.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Mangler.h>

#include <unordered_map>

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
            if (Added || (Previous.Import && Current.Import && Previous.Header->Kind == Current.Header->Kind))
            {
                return {};
            }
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
                if (!Added && It->second->CanonicalPayload != Symbol.CanonicalPayload)
                {
                    const auto& Previous = *It->second;
                    return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(Symbol.Span, Symbol.MangledName, "distinct entities share a compact symbol").source(Symbol.Source).related(core::DiagnosticRelatedKind::PreviousDeclaration, Previous.Source, Previous.Span).build());
                }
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

    std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output)
    {
        INK_RETURN_UNEXPECTED_IF(!Output.Succeeded || !Output.Reachability || !Output.ReflectPlan, moduleDiagnostic(LlvmMod, "missing sealed semantic output"));
        INK_RETURN_UNEXPECTED_IF(Output.Reachability->hasDynamicInitializers(), moduleDiagnostic(LlvmMod, "runtime global initialization requires an AOT startup plan"));

        std::unordered_map<std::string, PlannedSymbol> MachineNames;
        INK_TRY(validatePackage(LlvmMod, Session, Mangler, Output, MachineNames));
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
                const hir::HirGlobalVar* Global = nullptr;
                sema::MachineLinkageKind Linkage = sema::MachineLinkageKind::LocalInternal;
                frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Default;
        };

        struct PlannedFuncEmit
        {
                const hir::HirFuncBody* Body = nullptr;
                sema::MachineLinkageKind Linkage = sema::MachineLinkageKind::LocalInternal;
                frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Default;
        };

        std::vector<PlannedGlobalEmit> Initializers;
        std::vector<PlannedFuncEmit> Definitions;
        llvm::Mangler LlvmMangler;
        const auto CheckMachineName = [&](const llvm::GlobalValue& Value, const sema::SemDeclHeader* Header, sema::MachineLinkageKind Linkage) -> std::expected<void, core::Diagnostic>
        {
            if (Value.hasLocalLinkage())
            {
                return {};
            }
            llvm::SmallString<128> MachineName;
            LlvmMangler.getNameWithPrefix(MachineName, &Value, false);
            const std::string Name = MachineName.str().str();
            const bool Literal = isAotLlvmLiteralName(Value.getName());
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
                    Initializers.push_back({Global, Plan.Linkage, Plan.SourceVisibility});
                }
                continue;
            }

            const auto* Body = Output.Reachability->findBody({Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag});
            const auto* Detail = Session.findFunctionDetail(Plan.Def, Plan.InstanceKey);
            const bool MissingFinalizedHir = Body ? !Body->IsFinalized : Plan.EmitRuntimeMachineCode || !Detail;
            INK_RETURN_UNEXPECTED_IF(MissingFinalizedHir, moduleDiagnostic(LlvmMod, "missing finalized HIR for planned symbol"));
            const auto& Sig = Body != nullptr ? Body->Signature : Detail->Signature.CanonicalSig;
            llvm::Function* Fn = Functions.getOrDeclareFunction(Plan.Def, Plan.InstanceKey, Sig, Plan.Linkage, Plan.WrapLayerDepth, Plan.SynthTag, Body != nullptr && Body->HasClosureEnvParam, Plan.SourceVisibility);
            INK_RETURN_UNEXPECTED_IF(!Fn, FunctionFailure("cannot lower planned function signature"));
            INK_TRY(CheckMachineName(*Fn, Header, Plan.Linkage));
            if (Plan.EmitRuntimeMachineCode)
            {
                Definitions.push_back({Body, Plan.Linkage, Plan.SourceVisibility});
            }
        }
        for (const auto& Entry : Initializers)
        {
            INK_RETURN_UNEXPECTED_IF(!Globals.emitGlobalVar(*Entry.Global, Entry.Linkage, Entry.SourceVisibility), moduleDiagnostic(LlvmMod, "cannot lower planned global initializer"));
        }
        for (const auto& Entry : Definitions)
        {
            INK_RETURN_UNEXPECTED_IF(!Functions.emitFunctionBody(*Entry.Body, Entry.Linkage, Entry.SourceVisibility), FunctionFailure("cannot lower planned function body", Entry.Body->Source, Entry.Body->Span));
        }
        return {};
    }

    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine)
    {
        INK_RETURN_UNEXPECTED_IF(Session.target() != Options.Target, core::makeDiagnostic<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Options.NormalizedTriple, "semantic session disagrees with the backend target"));
        INK_TRY_ASSIGN(auto Backend, BackendEmitter::create(Options));
        llvm::LLVMContext Context;
        llvm::Module Module(PackageName, Context);
        Backend->configureModule(Module);
        INK_TRY(emitCheckedModules(Module, Session, Mangler, Output));
        if (Session.options().Cancel.isCancelled())
        {
            return BackendEmitResult{};
        }
        const PackageSymbols Symbols{Session, Output};
        return Backend->emitAotObjectFile(Module, Paths, DiagEngine, &Symbols);
    }
    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine)
    {
        const sema::TypeKeyEncoder TypeKeys(Session);
        const sema::SymbolMangler Mangler(Session, TypeKeys);
        return emitCheckedPackage(PackageName, Session, Mangler, Output, Options, Paths, DiagEngine);
    }
} // namespace ink::codegen
