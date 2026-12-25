#include "ink/codegen/function_emitter.h"

#include "ink/codegen/backend_emitter.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include <llvm/ADT/SmallString.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Mangler.h>

#include <type_traits>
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

        std::optional<core::Diagnostic> checkBodySupport(const hir::HirFuncBody& Body, const llvm::Triple& Triple)
        {
            std::optional<core::Diagnostic> Error;
            const auto Visit = [&](auto&& Self, const auto& Node) -> void
            {
                if (Error)
                {
                    return;
                }
                const auto Reject = [&](std::string Reason)
                {
                    Error = core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Node.span(), Triple.str(), std::move(Reason)).source(Node.source()).build();
                };
                if constexpr (std::is_base_of_v<hir::HirExpr, std::remove_cvref_t<decltype(Node)>>)
                {
                    if (Node.kind() == hir::HirExprKind::Call)
                    {
                        const auto Dispatch = static_cast<const hir::HirCallExpr&>(Node).dispatch();
                        if (Dispatch != hir::HirCallDispatchKind::DirectStatic && Dispatch != hir::HirCallDispatchKind::IndirectSingleSlotFuncPtr)
                        {
                            Reject("unsupported HIR call dispatch");
                            return;
                        }
                    }
                }
                else if (Node.kind() == hir::HirStmtKind::Switch && static_cast<const hir::HirSwitchStmt&>(Node).IsStringSwitch)
                {
                    Reject("string switch lowering is not supported");
                    return;
                }
                const auto Child = [&](const auto& Value)
                {
                    Self(Self, Value);
                };
                hir::forEachChild(Node, Child, Child);
            };
            if (Body.RootBlock)
            {
                Visit(Visit, static_cast<const hir::HirStmt&>(*Body.RootBlock));
            }
            for (const auto& Scope : Body.CleanupScopes)
            {
                for (const auto& Action : Scope.Actions)
                {
                    if (Action.DeferBody)
                    {
                        Visit(Visit, static_cast<const hir::HirStmt&>(*Action.DeferBody));
                    }
                }
            }
            return Error;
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
            std::unordered_map<std::string, PlannedSymbol> MachineNames;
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
                const auto* Attrs = Header->DecodedAttrs;
                const bool Ffi = Global ? Global->IsLinkImport || Global->IsLinkExport : Plan.WrapLayerDepth == 0U && Plan.SynthTag == hir::SynthLifecycleTag::None && Attrs && (Attrs->IsLinkImport || Attrs->IsLinkExport);
                const auto Name = Global ? Mangler.mangleGlobalVar(Plan.Def, Plan.InstanceKey, Global->DirectFieldOrdinal) : Mangler.mangleFunction(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag);
                const auto& Origin = Header->Origin;
                if (Name.empty())
                {
                    return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Origin.Span, Module.getTargetTriple().str(), "cannot mangle planned symbol").source(Origin.Source).build();
                }
                const std::string LlvmName = formatAotLlvmGlobalName(Name, Ffi);
                llvm::SmallString<128> MachineName;
                llvm::Mangler::getNameWithPrefix(MachineName, LlvmName, Module.getDataLayout());
                const PlannedSymbol Current{Header, Ffi && Plan.Linkage == sema::MachineLinkageKind::ExternalDecl};
                const auto CheckName = [&](auto& Index, const std::string& Symbol) -> std::optional<core::Diagnostic>
                {
                    const auto [It, Added] = Index.emplace(Symbol, Current);
                    // Sema has already checked type equality for literal imports. Declarations also check the lowered LLVM type.
                    const auto& Previous = It->second;
                    if (Added || (Previous.Import && Current.Import && Previous.Header->Kind == Header->Kind))
                    {
                        return std::nullopt;
                    }
                    const auto& First = Previous.Header->Origin;
                    return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(Origin.Span, Symbol, "multiple entities map to the same symbol").source(Origin.Source).related(core::DiagnosticRelatedKind::PreviousDeclaration, First.Source, First.Span).build();
                };
                if (auto Error = CheckName(LlvmNames, LlvmName))
                {
                    return Error;
                }
                if (auto Error = CheckName(MachineNames, MachineName.str().str()))
                {
                    return Error;
                }
                if (const auto* Body = Output.Reachability->findBody({Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag}))
                {
                    if (auto Error = checkBodySupport(*Body, Module.getTargetTriple()))
                    {
                        return Error;
                    }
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
        std::vector<std::pair<const hir::HirGlobalVar*, sema::MachineLinkageKind>> Initializers;
        std::vector<std::pair<const hir::HirFuncBody*, sema::MachineLinkageKind>> Definitions;

        // Declare all planned symbols first so constants can refer to later functions and globals.
        for (const auto& Plan : Output.Reachability->symbolPlans())
        {
            if (!Plan.EmitRuntimeMachineCode && Plan.Linkage != sema::MachineLinkageKind::ExternalDecl)
            {
                continue;
            }
            if (const auto* Global = Output.Reachability->findGlobal({Plan.Def, Plan.InstanceKey}); Global != nullptr && Plan.SynthTag == hir::SynthLifecycleTag::None)
            {
                if (Globals.getOrDeclareGlobalVar(*Global, Plan.Linkage) == nullptr)
                {
                    return Failure("cannot declare planned global");
                }
                if (Plan.EmitRuntimeMachineCode)
                {
                    Initializers.emplace_back(Global, Plan.Linkage);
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
            if (Functions.getOrDeclareFunction(Plan.Def, Plan.InstanceKey, Sig, Plan.Linkage, Plan.WrapLayerDepth, Plan.SynthTag, Body != nullptr && Body->HasClosureEnvParam) == nullptr)
            {
                return Failure("cannot lower planned function signature");
            }
            if (Plan.EmitRuntimeMachineCode)
            {
                Definitions.emplace_back(Body, Plan.Linkage);
            }
        }
        for (const auto& [Global, Linkage] : Initializers)
        {
            if (Globals.emitGlobalVar(*Global, Linkage) == nullptr)
            {
                return Failure("cannot lower planned global initializer");
            }
        }
        for (const auto& [Body, Linkage] : Definitions)
        {
            if (!Functions.emitFunctionBody(*Body, Linkage))
            {
                if (Functions.error())
                {
                    return std::unexpected(*Functions.error());
                }
                return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Body->Span, LlvmMod.getTargetTriple().str(), "cannot lower planned function body").source(Body->Source).build());
            }
        }
        return {};
    }

    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine)
    {
        auto Backend = BackendEmitter::create(Options);
        if (!Backend)
        {
            return std::unexpected(std::move(Backend.error()));
        }
        llvm::LLVMContext Context;
        llvm::Module Module(PackageName, Context);
        (*Backend)->configureModule(Module);
        if (auto Status = emitCheckedModules(Module, Session, Mangler, Output); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        if (Session.options().Cancel.isCancelled())
        {
            return BackendEmitResult{};
        }
        return (*Backend)->emitAotObjectFile(Module, Paths, DiagEngine);
    }
} // namespace ink::codegen
