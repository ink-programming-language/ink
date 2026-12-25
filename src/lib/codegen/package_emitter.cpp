#include "ink/codegen/package_emitter.h"

#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/function_emitter.h"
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

        std::optional<core::Diagnostic> checkBodySupport(const hir::HirFuncBody& Body, const hir::TypeTable& Types, const llvm::Triple& Triple)
        {
            if (Body.CoroutinePlan != nullptr)
            {
                return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Body.Span, Triple.str(), "coroutine lowering is not supported").source(Body.Source).build();
            }
            for (const auto& Slot : Body.LocalSlots)
            {
                const core::SourceId ErrSource = Slot.Source.valid() ? Slot.Source : Body.Source;
                const core::SourceRange ErrSpan = Slot.Source.valid() ? Slot.Span : Body.Span;
                if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                {
                    return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(ErrSpan, Triple.str(), "receiver self slot lowering is not supported yet").source(ErrSource).build();
                }
                if (Slot.Type.valid() && Slot.Type.Index < Types.typeCount())
                {
                    const auto& Info = Types.get(Slot.Type);
                    if (Info.Kind != hir::SemTypeKind::Void && !hir::hasTypeFlag(Info.Flags, hir::TypeFlags::HasTrivialDrop))
                    {
                        return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(ErrSpan, Triple.str(), "non-trivial local slot drop lowering is not supported yet").source(ErrSource).build();
                    }
                }
            }
            for (const auto& Scope : Body.CleanupScopes)
            {
                for (const auto& Action : Scope.Actions)
                {
                    if (Action.Kind != hir::CleanupActionKind::DeferStmtBlock && Action.Kind != hir::CleanupActionKind::Inactive)
                    {
                        return core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Body.Span, Triple.str(), "unsupported HIR cleanup action").source(Body.Source).build();
                    }
                }
            }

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
                    switch (Node.kind())
                    {
                    case hir::HirExprKind::ConstVal:
                    case hir::HirExprKind::SlotRef:
                    case hir::HirExprKind::GlobalRef:
                    case hir::HirExprKind::FuncRef:
                    case hir::HirExprKind::Deref:
                    case hir::HirExprKind::BindRef:
                    case hir::HirExprKind::AddressOf:
                    case hir::HirExprKind::UnaryArith:
                    case hir::HirExprKind::BinaryArith:
                    case hir::HirExprKind::ShortCircuitLogical:
                    case hir::HirExprKind::Cast:
                    case hir::HirExprKind::CheckCast:
                    case hir::HirExprKind::Conditional:
                    case hir::HirExprKind::StmtExpr:
                    case hir::HirExprKind::Trap:
                        break;
                    case hir::HirExprKind::MoveSlot:
                        if (!hir::cast<hir::HirMoveSlotExpr>(&Node)->PartialMovePath.empty())
                        {
                            Reject("partial move path lowering is not supported yet");
                            return;
                        }
                        break;
                    case hir::HirExprKind::Call:
                        {
                            const auto Dispatch = hir::cast<hir::HirCallExpr>(&Node)->dispatch();
                            if (Dispatch != hir::HirCallDispatchKind::DirectStatic && Dispatch != hir::HirCallDispatchKind::IndirectSingleSlotFuncPtr)
                            {
                                Reject("unsupported HIR call dispatch");
                                return;
                            }
                            break;
                        }
                    default:
                        Reject("unsupported HIR expression");
                        return;
                    }
                }
                else
                {
                    switch (Node.kind())
                    {
                    case hir::HirStmtKind::Block:
                        if (hir::cast<hir::HirBlockStmt>(&Node)->BreakTargetId != 0U)
                        {
                            Reject("labeled block break lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::SlotInit:
                        if (!hir::cast<hir::HirSlotInitStmt>(&Node)->StmtTemporaries.empty())
                        {
                            Reject("statement temporary cleanup lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::Assign:
                        {
                            const auto* Assign = hir::cast<hir::HirAssignStmt>(&Node);
                            if (!Assign->StmtTemporaries.empty())
                            {
                                Reject("statement temporary cleanup lowering is not supported");
                                return;
                            }
                            if (Assign->Mode == hir::AssignmentMode::Undetermined || Assign->Mode == hir::AssignmentMode::ConditionalInitOrUpdate || (Assign->Plan.Init != hir::AssignmentInitKind::None && Assign->Plan.Init != hir::AssignmentInitKind::Direct) || (Assign->Plan.Update.Kind != hir::AssignmentUpdateKind::None && Assign->Plan.Update.Kind != hir::AssignmentUpdateKind::TrivialBitwiseStore))
                            {
                                Reject("non-trivial assignment plan lowering is not supported yet");
                                return;
                            }
                            if (Assign->Target != nullptr && Assign->Target->type().valid() && Assign->Target->type().Index < Types.typeCount() && !hir::hasTypeFlag(Types.get(Assign->Target->type()).Flags, hir::TypeFlags::HasTrivialDrop))
                            {
                                Reject("non-trivial assignment drop lowering is not supported yet");
                                return;
                            }
                            break;
                        }
                    case hir::HirStmtKind::Expr:
                        if (!hir::cast<hir::HirExprStmt>(&Node)->StmtTemporaries.empty())
                        {
                            Reject("statement temporary cleanup lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::If:
                        if (!hir::cast<hir::HirIfStmt>(&Node)->CondTemporaries.empty())
                        {
                            Reject("condition temporary cleanup lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::While:
                        if (!hir::cast<hir::HirWhileStmt>(&Node)->CondTemporaries.empty())
                        {
                            Reject("condition temporary cleanup lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::DoWhile:
                        if (!hir::cast<hir::HirDoWhileStmt>(&Node)->CondTemporaries.empty())
                        {
                            Reject("condition temporary cleanup lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::ForClassic:
                        if (!hir::cast<hir::HirForClassicStmt>(&Node)->CondTemporaries.empty())
                        {
                            Reject("condition temporary cleanup lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::Switch:
                        if (hir::cast<hir::HirSwitchStmt>(&Node)->IsStringSwitch)
                        {
                            Reject("string switch lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::Return:
                        if (!hir::cast<hir::HirReturnStmt>(&Node)->StmtTemporaries.empty())
                        {
                            Reject("return temporary cleanup lowering is not supported");
                            return;
                        }
                        break;
                    case hir::HirStmtKind::Yield:
                    case hir::HirStmtKind::RollbackClassVptr:
                        Reject("unsupported HIR statement");
                        return;
                    default:
                        break;
                    }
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
                const sema::MangledSymbol Mangled = Global ? Mangler.mangleGlobalVarSymbol(Plan.Def, Plan.InstanceKey, Global->DirectFieldOrdinal) : Mangler.mangleFunctionSymbol(Plan.Def, Plan.InstanceKey, Plan.WrapLayerDepth, Plan.SynthTag);
                const bool Ffi = Mangled.IsExplicitFfi;
                const std::string& Name = Mangled.Name;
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
                    if (auto Error = checkBodySupport(*Body, Session.typeTable(), Module.getTargetTriple()))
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
                if (Functions.error())
                {
                    return std::unexpected(*Functions.error());
                }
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
