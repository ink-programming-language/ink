#include "ink/codegen/package_emitter.h"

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

        std::optional<core::Diagnostic> checkSymbolCollision(std::unordered_map<std::string, PlannedSymbol>& Index, const std::string& Symbol, const PlannedSymbol& Current)
        {
            const auto [It, Added] = Index.emplace(Symbol, Current);
            // Sema has already checked type equality for literal imports. Declarations also check the lowered LLVM type.
            const auto& Previous = It->second;
            if (Added || (Previous.Import && Current.Import && Previous.Header->Kind == Current.Header->Kind))
            {
                return std::nullopt;
            }
            const auto& Origin = Current.Header->Origin;
            const auto& First = Previous.Header->Origin;
            return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(Origin.Span, Symbol, "multiple entities map to the same symbol").source(Origin.Source).related(core::DiagnosticRelatedKind::PreviousDeclaration, First.Source, First.Span).build();
        }

        std::optional<core::Diagnostic> validatePackage(const llvm::Module& Module, const sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output)
        {
            std::unordered_map<std::string_view, const sema::CompactSymbol*> Compact;
            for (const auto& Symbol : Output.CompactSymbols)
            {
                const auto [It, Added] = Compact.emplace(Symbol.MangledName, &Symbol);
                if (!Added && It->second->CanonicalPayload != Symbol.CanonicalPayload)
                {
                    const auto& Previous = *It->second;
                    return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(Symbol.Span, Symbol.MangledName, "distinct entities share a compact symbol").source(Symbol.Source).related(core::DiagnosticRelatedKind::PreviousDeclaration, Previous.Source, Previous.Span).build();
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
                if (!Header)
                {
                    return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, Module.getTargetTriple().str(), "missing declaration for planned symbol").build();
                }
                const auto* Global = Plan.SynthTag == hir::SynthLifecycleTag::None ? Output.Reachability->findGlobal({Plan.Def, Plan.InstanceKey}) : nullptr;
                const sema::MangledSymbol Mangled = Global ? Mangler.mangleGlobalVarSymbol(Plan.Def, Plan.InstanceKey, Global->DirectFieldOrdinal) : Mangler.mangleFunctionSymbol(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag);
                const bool Ffi = Mangled.IsExplicitFfi;
                const std::string& Name = Mangled.Name;
                const auto& Origin = Header->Origin;
                if (Name.empty())
                {
                    return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Origin.Span, Module.getTargetTriple().str(), "cannot mangle planned symbol").source(Origin.Source).build();
                }
                const std::string LlvmName = formatAotLlvmGlobalName(Name, Ffi);
                const PlannedSymbol Current{Header, Ffi && Plan.Linkage == sema::MachineLinkageKind::ExternalDecl};
                if (auto Error = checkSymbolCollision(LlvmNames, LlvmName, Current))
                {
                    return Error;
                }
            }
            return std::nullopt;
        }
    } // namespace

    std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output)
    {
        const auto Failure = [&](std::string Reason)
        {
            return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>({}, LlvmMod.getTargetTriple().str(), std::move(Reason)).build());
        };
        if (!Output.Succeeded || !Output.Reachability || !Output.ReflectPlan)
        {
            return Failure("missing sealed semantic output");
        }

        if (Output.Reachability->hasDynamicInitializers())
        {
            return Failure("runtime global initialization requires an AOT startup plan");
        }

        if (auto Error = validatePackage(LlvmMod, Session, Mangler, Output))
        {
            return std::unexpected(std::move(*Error));
        }
        AbiLowering Abi(LlvmMod.getContext(), Session.typeTable(), Session.layoutTable());
        GlobalDataEmitter Globals(LlvmMod, Session, Mangler, Abi, *Output.ReflectPlan);
        FunctionEmitter Functions(LlvmMod, Session, Mangler, Abi, Globals);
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
        std::unordered_map<std::string, PlannedSymbol> MachineNames;
        llvm::Mangler LlvmMangler;

        // Declare all planned symbols first so constants can refer to later functions and globals,
        // and verify target-decorated machine names (including Win32 calling convention suffixes) against the actual GlobalValues.
        for (const auto& Plan : Output.Reachability->symbolPlans())
        {
            if (!Plan.EmitRuntimeMachineCode && Plan.Linkage != sema::MachineLinkageKind::ExternalDecl)
            {
                continue;
            }
            const auto* Header = Session.findLoadedDeclHeader(Plan.Def);
            if (!Header)
            {
                return Failure("missing declaration for planned symbol");
            }
            if (const auto* Global = Output.Reachability->findGlobal({Plan.Def, Plan.InstanceKey}); Global != nullptr && Plan.SynthTag == hir::SynthLifecycleTag::None)
            {
                llvm::GlobalVariable* Gv = Globals.getOrDeclareGlobalVar(*Global, Plan.Linkage, Plan.SourceVisibility);
                if (Gv == nullptr)
                {
                    return Failure("cannot declare planned global");
                }
                llvm::SmallString<128> MachineName;
                LlvmMangler.getNameWithPrefix(MachineName, Gv, false);
                const bool IsImport = isAotLlvmLiteralName(Gv->getName()) && Plan.Linkage == sema::MachineLinkageKind::ExternalDecl;
                if (auto Error = checkSymbolCollision(MachineNames, MachineName.str().str(), PlannedSymbol{Header, IsImport}))
                {
                    return std::unexpected(std::move(*Error));
                }
                if (Plan.EmitRuntimeMachineCode)
                {
                    Initializers.push_back({Global, Plan.Linkage, Plan.SourceVisibility});
                }
                continue;
            }

            const auto* Body = Output.Reachability->findBody({Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag});
            const auto* Detail = Session.findFunctionDetail(Plan.Def, Plan.InstanceKey);
            if ((Body == nullptr && (Plan.EmitRuntimeMachineCode || Detail == nullptr)) || (Body != nullptr && !Body->IsFinalized))
            {
                return Failure("missing finalized HIR for planned symbol");
            }
            const auto& Sig = Body != nullptr ? Body->Signature : Detail->Signature.CanonicalSig;
            llvm::Function* Fn = Functions.getOrDeclareFunction(Plan.Def, Plan.InstanceKey, Sig, Plan.Linkage, Plan.WrapLayerDepth, Plan.SynthTag, Body != nullptr && Body->HasClosureEnvParam, Plan.SourceVisibility);
            if (Fn == nullptr)
            {
                if (Functions.error())
                {
                    return std::unexpected(*Functions.error());
                }
                return Failure("cannot lower planned function signature");
            }
            llvm::SmallString<128> MachineName;
            LlvmMangler.getNameWithPrefix(MachineName, Fn, false);
            const bool IsImport = isAotLlvmLiteralName(Fn->getName()) && Plan.Linkage == sema::MachineLinkageKind::ExternalDecl;
            if (auto Error = checkSymbolCollision(MachineNames, MachineName.str().str(), PlannedSymbol{Header, IsImport}))
            {
                return std::unexpected(std::move(*Error));
            }
            if (Plan.EmitRuntimeMachineCode)
            {
                Definitions.push_back({Body, Plan.Linkage, Plan.SourceVisibility});
            }
        }
        for (const auto& Entry : Initializers)
        {
            if (Globals.emitGlobalVar(*Entry.Global, Entry.Linkage, Entry.SourceVisibility) == nullptr)
            {
                return Failure("cannot lower planned global initializer");
            }
        }
        for (const auto& Entry : Definitions)
        {
            if (!Functions.emitFunctionBody(*Entry.Body, Entry.Linkage, Entry.SourceVisibility))
            {
                if (Functions.error())
                {
                    return std::unexpected(*Functions.error());
                }
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Entry.Body->Span, LlvmMod.getTargetTriple().str(), "cannot lower planned function body").source(Entry.Body->Source).build());
            }
        }
        return {};
    }

    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine)
    {
        INK_TRY_ASSIGN(auto Backend, BackendEmitter::create(Options));
        llvm::LLVMContext Context;
        llvm::Module Module(PackageName, Context);
        Backend->configureModule(Module);
        INK_TRY(emitCheckedModules(Module, Session, Mangler, Output));
        if (Session.options().Cancel.isCancelled())
        {
            return BackendEmitResult{};
        }
        return Backend->emitAotObjectFile(Module, Paths, DiagEngine);
    }
    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine)
    {
        const sema::TypeKeyEncoder TypeKeys(Session);
        const sema::SymbolMangler Mangler(Session, TypeKeys);
        return emitCheckedPackage(PackageName, Session, Mangler, Output, Options, Paths, DiagEngine);
    }
} // namespace ink::codegen
