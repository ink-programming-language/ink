#include "ink/toolchain/inspect/hir_printer.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/enum_codec.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/type_display.h"

#include <locale>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace ink::toolchain::inspect
{
    namespace
    {
        std::string declDisplayName(const sema::SemaSession& Session, hir::DefId Def)
        {
            if (const sema::SemDeclHeader* Header = Session.findLoadedDeclHeader(Def))
            {
                INK_RETURN_IF(Header->Name != core::NAME_None, std::string(core::NamePool::instance().text(Header->Name)));
            }
            return "def#" + std::to_string(Def.ModuleIndex) + ":" + std::to_string(Def.LocalDefIndex);
        }

        constexpr core::EnumEntry<hir::CoroutineKind> CoroutineKindTable[] = {
            {hir::CoroutineKind::Async, "async"},
            {hir::CoroutineKind::Generator, "generator"},
            {hir::CoroutineKind::AsyncGenerator, "async_generator"},
        };

        std::string_view coroutineKindName(hir::CoroutineKind Kind) noexcept
        {
            return core::lookupEnumName(CoroutineKindTable, Kind, "coroutine");
        }

        class PrinterImpl final
        {
            public:
                PrinterImpl(const sema::SemaSession& Session, const HirPrintOptions& Options, std::ostream& Out)
                    : Session(Session),
                      Options(Options),
                      Out(Out)
                {
                }

                void writeIndent(std::size_t Level)
                {
                    for (std::size_t I = 0; I < Level; ++I)
                    {
                        Out << "    ";
                    }
                }

                void printFunction(const hir::HirFuncBody& Body)
                {
                    Out << "func " << declDisplayName(Session, Body.OwnerDef) << "(";
                    bool HasParams = false;
                    if (Body.Signature.ReceiverType.valid())
                    {
                        Out << "self: " << HirTextPrinter::formatType(Session, Body.Signature.ReceiverType);
                        HasParams = true;
                    }
                    for (std::size_t I = 0; I < Body.Signature.Params.size(); ++I)
                    {
                        if (HasParams)
                        {
                            Out << ", ";
                        }
                        Out << HirTextPrinter::formatType(Session, Body.Signature.Params[I].Type);
                        HasParams = true;
                    }
                    if (Body.Signature.IsCVariadic)
                    {
                        if (HasParams)
                        {
                            Out << ", ";
                        }
                        Out << "...";
                    }
                    Out << ") -> " << HirTextPrinter::formatType(Session, Body.Signature.ReturnType);
                    if (Body.Signature.Abi != hir::AbiKind::Ink)
                    {
                        Out << " [abi=\"" << hir::describeAbi(Body.Signature.Abi).DisplayName << "\"]";
                    }
                    if (Body.WrapLayerDepth > 0U)
                    {
                        Out << " [wrap=" << Body.WrapLayerDepth << "]";
                    }
                    if (const auto Synth = hir::synthLifecycleTagName(Body.SynthTag); !Synth.empty())
                    {
                        Out << " [synth=" << Synth << "]";
                    }
                    if (const auto Hint = hir::inlineHintName(Body.InlineHint); !Hint.empty())
                    {
                        Out << " [" << Hint << "]";
                    }
                    if (Body.IsCold)
                    {
                        Out << " [cold]";
                    }
                    if (Body.IsNoReturn)
                    {
                        Out << " [noreturn]";
                    }
                    if (Body.CoroutinePlan != nullptr)
                    {
                        Out << " [coro=" << coroutineKindName(Body.CoroutinePlan->Kind) << " reservations=" << Body.CoroutinePlan->Reservations.size() << " suspends=" << Body.CoroutinePlan->SuspendPoints.size() << "]";
                    }
                    if (Options.IncludeCleanupScopes && Body.ParamCleanupScope.valid())
                    {
                        Out << " [param_scope=s" << Body.ParamCleanupScope.Index << "]";
                    }
                    if (Body.DropFlagCount > 0U)
                    {
                        Out << " [drop_flags=" << Body.DropFlagCount << "]";
                    }
                    Out << "\n{\n";

                    if (Options.IncludeLocalSlots && !Body.LocalSlots.empty())
                    {
                        for (const hir::HirLocalSlot& Slot : Body.LocalSlots)
                        {
                            writeIndent(1U);
                            Out << "slot %" << Slot.Id.Index << " (" << hir::slotKindName(Slot.Kind);
                            if (Slot.IsMutable)
                            {
                                Out << ", mut";
                            }
                            if (Slot.Name != core::NAME_None)
                            {
                                Out << ", name=" << core::NamePool::instance().text(Slot.Name);
                            }
                            Out << ") : " << HirTextPrinter::formatType(Session, Slot.Type) << "\n";
                        }
                    }

                    if (Options.IncludeCleanupScopes && !Body.CleanupScopes.empty())
                    {
                        for (const hir::HirCleanupScope& Scope : Body.CleanupScopes)
                        {
                            writeIndent(1U);
                            Out << "scope s" << Scope.Id.Index;
                            if (Scope.Parent.valid())
                            {
                                Out << " parent=s" << Scope.Parent.Index;
                            }
                            if (Scope.IsLoopBodyScope)
                            {
                                Out << " loop_body";
                            }
                            if (Scope.IsDeferBoundary)
                            {
                                Out << " defer_boundary";
                            }
                            Out << " actions=" << Scope.Actions.size() << "\n";
                            for (std::size_t I = 0U; I < Scope.Actions.size(); ++I)
                            {
                                const hir::HirCleanupAction& Action = Scope.Actions[I];
                                writeIndent(2U);
                                Out << "action #" << I << " ";
                                switch (Action.Kind)
                                {
                                case hir::CleanupActionKind::DropSlotUnconditional:
                                    Out << "drop %" << Action.TargetSlot.Index << "\n";
                                    break;
                                case hir::CleanupActionKind::DropSlotIfFlagged:
                                    Out << "drop_if f" << Action.ConditionFlag.Index << " %" << Action.TargetSlot.Index << "\n";
                                    break;
                                case hir::CleanupActionKind::DropSlotWithPartialExclusion:
                                    Out << "drop_partial %" << Action.TargetSlot.Index;
                                    printExclusions(Action.PartialMoveExclusions);
                                    Out << "\n";
                                    break;
                                case hir::CleanupActionKind::DeferStmtBlock:
                                    Out << "defer\n";
                                    printStmt(Action.DeferBody, 3U);
                                    break;
                                case hir::CleanupActionKind::Inactive:
                                    Out << "inactive\n";
                                    break;
                                }
                            }
                        }
                    }

                    CoroutineLinks.clear();
                    if (Options.IncludeCleanupScopes && Body.CoroutinePlan)
                    {
                        printCoroutine(*Body.CoroutinePlan);
                    }
                    printStmt(Body.RootBlock, 1U);
                    Out << "}\n";
                }

            private:
                void printPath(std::span<const hir::PartialMoveStep> Steps)
                {
                    Out << "[";
                    for (std::size_t I = 0; I < Steps.size(); ++I)
                    {
                        if (I)
                        {
                            Out << ",";
                        }
                        const auto& Step = Steps[I];
                        if (Step.Kind == hir::PartialMoveStepKind::FieldOrTuple)
                        {
                            Out << "." << Step.FieldOrTupleOrdinal;
                        }
                        else if (Step.Kind == hir::PartialMoveStepKind::ConstArrayIndex)
                        {
                            Out << "[" << Step.ConstArrayIndex << "]";
                        }
                        else
                        {
                            Out << "[%" << Step.DynamicIndexSlot.Index << "]";
                        }
                    }
                    Out << "]";
                }

                void printExclusions(std::span<const hir::PartialMovePath> Exclusions)
                {
                    INK_RETURN_IF(Exclusions.empty());
                    Out << " exclusions=" << Exclusions.size();
                    for (const auto& Path : Exclusions)
                    {
                        Out << " ";
                        printPath(Path.Steps);
                    }
                }

                void printLink(const hir::HirExpr* Expr)
                {
                    // Assign stable numbers only to expressions referenced by
                    // metadata. The printed body remains their sole definition.
                    const auto Position = CoroutineLinks.emplace(Expr, CoroutineLinks.size()).first;
                    Out << "e" << Position->second;
                }

                void printSuspendCleanup(const hir::HirSuspendCleanup& Action)
                {
                    using enum hir::SuspendCleanupKind;
                    writeIndent(2U);
                    Out << "cancel ";
                    switch (Action.Kind)
                    {
                    case Scope:
                        Out << "scope s" << Action.Scope.Index << " defer_end=" << Action.DeferEnd << "\n";
                        return;
                    case Temporary:
                        Out << "temporary";
                        break;
                    case PendingArg:
                        Out << "pending_arg";
                        break;
                    case ArgumentStorage:
                        Out << "argument_storage";
                        break;
                    case InitializedPart:
                        Out << "initialized_part";
                        break;
                    case Allocation:
                        Out << "allocation";
                        break;
                    }
                    Out << " %" << Action.Value.Slot.Index;
                    if (Action.Value.ConditionFlag.valid())
                    {
                        Out << " if=f" << Action.Value.ConditionFlag.Index;
                    }
                    if (!Action.Part.Steps.empty())
                    {
                        Out << " path=";
                        printPath(Action.Part.Steps);
                    }
                    printExclusions(Action.Value.PartialMoveExclusions);
                    Out << "\n";
                }

                void printCoroutine(const hir::HirCoroutinePlan& Plan)
                {
                    writeIndent(1U);
                    Out << "coroutine result=" << HirTextPrinter::formatType(Session, Plan.BodyResultType);
                    if (Plan.ElementType.valid())
                    {
                        Out << " element=" << HirTextPrinter::formatType(Session, Plan.ElementType);
                    }
                    Out << " ctor=";
                    printDeclRef(Plan.HandleCtor.MethodDef, Plan.HandleCtor.InstanceKey);
                    Out << "\n";
                    for (const auto& Entry : Plan.Reservations)
                    {
                        writeIndent(1U);
                        Out << "reserve %" << Entry.Slot.Index << " owner=";
                        printLink(Entry.Owner);
                        switch (Entry.Kind)
                        {
                        case hir::ReservationKind::Receiver:
                            Out << " receiver";
                            break;
                        case hir::ReservationKind::Argument:
                            Out << " argument=" << *Entry.EvalIndex;
                            break;
                        case hir::ReservationKind::Allocation:
                            Out << " allocation";
                            break;
                        }
                        Out << "\n";
                    }
                    for (std::size_t I = 0; I < Plan.SuspendPoints.size(); ++I)
                    {
                        const auto& Point = Plan.SuspendPoints[I];
                        writeIndent(1U);
                        Out << "suspend #" << I;
                        if (!Point.IsReachable)
                        {
                            Out << " unreachable\n";
                            continue;
                        }
                        const auto Ids = [&](std::string_view Name, auto Values, char Prefix)
                        {
                            Out << " " << Name << "=[";
                            for (std::size_t J = 0; J < Values.size(); ++J)
                            {
                                Out << (J ? ", " : "") << Prefix << Values[J].Index;
                            }
                            Out << "]";
                        };
                        Ids("live", Point.LiveSlots, '%');
                        Ids("flags", Point.LiveFlags, 'f');
                        Ids("pending", Point.PendingArgs, '%');
                        Out << " places=[";
                        for (std::size_t J = 0; J < Point.SavedPlaces.size(); ++J)
                        {
                            Out << (J ? ", " : "");
                            printLink(Point.SavedPlaces[J]);
                        }
                        Out << "]\n";
                        for (const auto& Action : Point.Cleanup)
                        {
                            printSuspendCleanup(Action);
                        }
                    }
                }

                void printSpan(const auto& Node)
                {
                    const auto Range = Node.span();
                    if (Options.IncludeSpans && Range.isValid())
                    {
                        const auto [It, Inserted] = SourceIndices.emplace(Node.source(), SourceIndices.size());
                        Out << "@f" << It->second << "[" << Range.getBegin().getByteOffset() << "," << Range.getEnd().getByteOffset() << ") ";
                    }
                }

                void printNode(const auto& Node, std::size_t Indent)
                {
                    printSpan(Node);
                    const auto Print = [this, Indent](const auto& Concrete)
                    {
                        printContents(Concrete, Indent);
                    };
                    hir::visitHir(Node, Print);
                }

                void finishStmt(std::span<const hir::StmtTemporaryCleanup> Temps)
                {
                    if (!Temps.empty())
                    {
                        Out << " [temps=" << Temps.size() << "]";
                        for (const auto& Temp : Temps)
                        {
                            Out << " [drop=%" << Temp.Slot.Index;
                            if (Temp.ConditionFlag.valid())
                            {
                                Out << " if=f" << Temp.ConditionFlag.Index;
                            }
                            printExclusions(Temp.PartialMoveExclusions);
                            Out << "]";
                        }
                    }
                    Out << "\n";
                }

                void printStmtValue(const hir::HirExpr* Value, std::span<const hir::StmtTemporaryCleanup> Temps, std::size_t Indent)
                {
                    printExpr(Value, Indent);
                    finishStmt(Temps);
                }

                void printDestination(const hir::HirDestination& Dest, std::size_t Indent)
                {
                    if (Dest.isSlot())
                    {
                        Out << "%" << Dest.slotId().Index;
                    }
                    else if (Dest.isPlace())
                    {
                        printExpr(Dest.placeExpr(), Indent);
                    }
                    else
                    {
                        Out << "<none>";
                    }
                }

                void printStmts(std::span<const hir::HirStmt* const> Statements, std::size_t Indent)
                {
                    for (const auto* Stmt : Statements)
                    {
                        printStmt(Stmt, Indent);
                    }
                }

                void printStmt(const hir::HirStmt* Stmt, std::size_t Indent)
                {
                    INK_RETURN_IF(!Stmt);
                    // Switch initializers precede the switch header at the same indentation.
                    if (const auto* Switch = hir::dynCast<hir::HirSwitchStmt>(Stmt))
                    {
                        printStmts(Switch->InitStmts, Indent);
                    }
                    writeIndent(Indent);
                    printNode(*Stmt, Indent);
                }

                void printContents(const hir::HirBlockStmt& Block, std::size_t Indent)
                {
                    Out << "block s" << Block.Scope.Index << " {\n";
                    printStmts(Block.Statements, Indent + 1U);
                    writeIndent(Indent);
                    Out << "}\n";
                }

                void printContents(const hir::HirSlotInitStmt& Init, std::size_t Indent)
                {
                    Out << "slot_init %" << Init.Slot.Index << " = ";
                    printStmtValue(Init.InitValue, Init.StmtTemporaries, Indent);
                }

                void printUpdate(const hir::AssignmentUpdate& Update)
                {
                    using enum hir::AssignmentUpdateKind;
                    switch (Update.Kind)
                    {
                    case None:
                        Out << "none";
                        break;
                    case CopyAssign:
                    case MoveAssign:
                        Out << (Update.Kind == CopyAssign ? "copy_assign " : "move_assign ");
                        printDeclRef(Update.Method.MethodDef, Update.Method.InstanceKey);
                        break;
                    case Elementwise:
                        Out << "elementwise(";
                        for (std::size_t I = 0U; I < Update.Elements.size(); ++I)
                        {
                            if (I != 0U)
                            {
                                Out << ", ";
                            }
                            printUpdate(Update.Elements[I]);
                        }
                        Out << ")";
                        break;
                    case BuiltinCopy:
                        Out << "builtin_copy";
                        break;
                    case BuiltinMove:
                        Out << "builtin_move";
                        break;
                    case TrivialBitwiseStore:
                        Out << "bitwise_store";
                        break;
                    case UnalignedPackedScalarOp:
                        Out << "unaligned_packed";
                        break;
                    }
                }

                void printContents(const hir::HirAssignStmt& Assign, std::size_t Indent)
                {
                    Out << "assign ";
                    printExpr(Assign.Target, Indent);
                    Out << " ";
                    if (Assign.CompoundOp.has_value())
                    {
                        Out << hir::binaryOpName(*Assign.CompoundOp);
                    }
                    Out << "= ";
                    printExpr(Assign.Value, Indent);
                    if (Assign.Mode != hir::AssignmentMode::Undetermined)
                    {
                        Out << " [mode=" << hir::assignmentModeName(Assign.Mode) << "]";
                    }
                    const auto& Plan = Assign.Plan;
                    if (Plan.Init != hir::AssignmentInitKind::None)
                    {
                        Out << " [init=" << (Plan.Init == hir::AssignmentInitKind::Direct ? "direct" : Plan.Init == hir::AssignmentInitKind::Copy ? "copy"
                                                                                                                                                  : "class_slice_copy");
                        if (Plan.CopyCtorMethod.valid())
                        {
                            Out << " ";
                            printDeclRef(Plan.CopyCtorMethod.MethodDef, Plan.CopyCtorMethod.InstanceKey);
                        }
                        Out << "]";
                    }
                    if (Plan.Update.Kind != hir::AssignmentUpdateKind::None)
                    {
                        Out << " [update=";
                        printUpdate(Plan.Update);
                        Out << "]";
                    }
                    if (Plan.TargetDropFlag.valid())
                    {
                        Out << " [target_flag=f" << Plan.TargetDropFlag.Index << "]";
                    }
                    if (Plan.OwnedSourceSlot.valid())
                    {
                        Out << " [owned_source=%" << Plan.OwnedSourceSlot.Index << "]";
                    }
                    finishStmt(Assign.StmtTemporaries);
                }

                void printContents(const hir::HirExprStmt& ExprStmt, std::size_t Indent)
                {
                    Out << "expr ";
                    printStmtValue(ExprStmt.Expr, ExprStmt.StmtTemporaries, Indent);
                }

                void printContents(const hir::HirSetDropFlagStmt& Flag, std::size_t)
                {
                    Out << "set_drop_flag f" << Flag.Flag.Index << " = " << (Flag.Value ? "true" : "false") << "\n";
                }

                void printContents(const hir::HirIfStmt& IfStmt, std::size_t Indent)
                {
                    Out << "if ";
                    printStmtValue(IfStmt.Cond, IfStmt.CondTemporaries, Indent);
                    printStmt(IfStmt.ThenBlock, Indent + 1U);
                    if (IfStmt.ElseBlock != nullptr)
                    {
                        writeIndent(Indent);
                        Out << "else\n";
                        printStmt(IfStmt.ElseBlock, Indent + 1U);
                    }
                }

                void printContents(const hir::HirWhileStmt& WhileStmt, std::size_t Indent)
                {
                    Out << "while ";
                    printStmtValue(WhileStmt.Cond, WhileStmt.CondTemporaries, Indent);
                    printStmt(WhileStmt.BodyBlock, Indent + 1U);
                }

                void printContents(const hir::HirDoWhileStmt& DoStmt, std::size_t Indent)
                {
                    Out << "do_while ";
                    printStmtValue(DoStmt.Cond, DoStmt.CondTemporaries, Indent);
                    printStmt(DoStmt.BodyBlock, Indent + 1U);
                }

                void printContents(const hir::HirForClassicStmt& ForStmt, std::size_t Indent)
                {
                    Out << "for_classic cond=";
                    printStmtValue(ForStmt.Cond, ForStmt.CondTemporaries, Indent);
                    printStmts(ForStmt.InitStmts, Indent + 1U);
                    printStmt(ForStmt.BodyBlock, Indent + 1U);
                    if (ForStmt.StepBlock != nullptr)
                    {
                        writeIndent(Indent);
                        Out << "step\n";
                        printStmt(ForStmt.StepBlock, Indent + 1U);
                    }
                }

                void printContents(const hir::HirSwitchStmt& Switch, std::size_t Indent)
                {
                    Out << "switch ";
                    printExpr(Switch.Scrutinee, Indent);
                    Out << " {\n";
                    for (const hir::HirSwitchArm& Arm : Switch.Arms)
                    {
                        writeIndent(Indent + 1U);
                        Out << "case ";
                        for (std::size_t I = 0; I < Arm.Patterns.size(); ++I)
                        {
                            if (I > 0U)
                            {
                                Out << ", ";
                            }
                            Out << HirTextPrinter::formatConstValue(Session, Arm.Patterns[I].LowOrSingle);
                            if (Arm.Patterns[I].Kind == hir::SwitchPatternKind::ClosedRange)
                            {
                                Out << ".." << HirTextPrinter::formatConstValue(Session, Arm.Patterns[I].HighBound);
                            }
                        }
                        Out << ":\n";
                        printStmt(Arm.Body, Indent + 2U);
                    }
                    if (Switch.DefaultBlock != nullptr)
                    {
                        writeIndent(Indent + 1U);
                        Out << "default:\n";
                        printStmt(Switch.DefaultBlock, Indent + 2U);
                    }
                    writeIndent(Indent);
                    Out << "}\n";
                }

                void printContents(const hir::HirReturnStmt& Ret, std::size_t Indent)
                {
                    Out << "return";
                    if (Ret.Value != nullptr)
                    {
                        Out << " ";
                        printExpr(Ret.Value, Indent);
                    }
                    if (Ret.TransferKind == hir::ReturnTransferKind::ImplicitMove)
                    {
                        Out << " [transfer=implicit_move]";
                    }
                    finishStmt(Ret.StmtTemporaries);
                }

                void printContents(const hir::HirJumpStmt& Jump, std::size_t)
                {
                    Out << (Jump.kind() == hir::HirStmtKind::Break ? "break" : "continue") << " target=" << Jump.TargetLoopOrSwitchId << "\n";
                }

                void printContents(const hir::HirDeferRegStmt& Defer, std::size_t)
                {
                    Out << "defer_reg s" << Defer.Scope.Index << "#" << Defer.ActionIndex << "\n";
                }

                void printContents(const hir::HirYieldStmt& Yield, std::size_t Indent)
                {
                    Out << "yield suspend=#" << Yield.SuspendId << " ";
                    printStmtValue(Yield.Value, Yield.StmtTemporaries, Indent);
                }

                void printContents(const hir::HirRollbackClassVptrStmt& Rollback, std::size_t)
                {
                    Out << "rollback_vptr %" << Rollback.SelfSlot.Index << " -> " << HirTextPrinter::formatType(Session, Rollback.TargetBaseClass) << "\n";
                }

                void printContents(const hir::HirUnreachableStmt&, std::size_t)
                {
                    Out << "unreachable\n";
                }

                void printExprList(std::span<const hir::HirExpr* const> Args, std::size_t Indent, std::string_view Separator = {})
                {
                    for (const auto* Arg : Args)
                    {
                        Out << Separator;
                        printExpr(Arg, Indent);
                        Separator = ", ";
                    }
                }

                void printExpr(const hir::HirExpr* Expr, std::size_t Indent, std::string_view Missing = "<null>")
                {
                    if (Expr == nullptr)
                    {
                        Out << Missing;
                        return;
                    }
                    if (const auto It = CoroutineLinks.find(Expr); It != CoroutineLinks.end())
                    {
                        Out << "e" << It->second << "=";
                    }
                    printNode(*Expr, Indent);
                }

                void printDeclRef(hir::DefId Def, const hir::MonomorphKey* Instance)
                {
                    Out << declDisplayName(Session, Def);
                    if (Instance != nullptr)
                    {
                        Out << "[inst=" << declDisplayName(Session, Instance->TemplateDef) << "]";
                    }
                }

                void finishTypedExpr(const hir::HirExpr& Expr)
                {
                    Out << " : " << HirTextPrinter::formatType(Session, Expr.type()) << ")";
                }

                void finishProjection(const hir::HirExpr& Expr)
                {
                    if (Expr.isUnalignedPacked())
                    {
                        Out << ", unaligned";
                    }
                    finishTypedExpr(Expr);
                }

                void printContents(const hir::HirConstValExpr& Constant, std::size_t)
                {
                    Out << "const(" << HirTextPrinter::formatConstValue(Session, Constant.Value);
                    finishTypedExpr(Constant);
                }

                void printContents(const hir::HirSlotRefExpr& Ref, std::size_t)
                {
                    Out << "%" << Ref.Slot.Index;
                }

                void printContents(const hir::HirGlobalRefExpr& Ref, std::size_t)
                {
                    Out << "@";
                    printDeclRef(Ref.GlobalDef, Ref.HostInstance);
                }

                void printContents(const hir::HirFuncRefExpr& Ref, std::size_t)
                {
                    Out << "&func(";
                    printDeclRef(Ref.FuncDef, Ref.InstanceKey);
                    Out << ")";
                }

                void printContents(const hir::HirFieldAccessExpr& Field, std::size_t Indent)
                {
                    Out << "field_access(";
                    printExpr(Field.Base, Indent);
                    Out << ", field=" << Field.FieldIndex;
                    finishProjection(Field);
                }

                void printContents(const hir::HirTupleElementExpr& Element, std::size_t Indent)
                {
                    Out << "tuple_element(";
                    printExpr(Element.Base, Indent);
                    Out << ", element=" << Element.ElementIndex;
                    finishProjection(Element);
                }

                void printContents(const hir::HirArrayOrSliceIndexExpr& Index, std::size_t Indent)
                {
                    Out << "index(";
                    printExpr(Index.Base, Indent);
                    Out << ", ";
                    printExpr(Index.IndexExpr, Indent);
                    Out << (Index.Unchecked ? ", unchecked=true" : ", unchecked=false");
                    finishProjection(Index);
                }

                void printContents(const hir::HirSliceRangeExpr& Range, std::size_t Indent)
                {
                    Out << "slice_range(";
                    printExpr(Range.Base, Indent);
                    Out << ", start=";
                    printExpr(Range.StartExpr, Indent, "<none>");
                    Out << ", end=";
                    printExpr(Range.EndExpr, Indent, "<none>");
                    Out << (Range.Inclusive ? ", inclusive=true" : ", inclusive=false");
                    finishTypedExpr(Range);
                }

                void printContents(const hir::HirUnaryArithExpr& Unary, std::size_t Indent)
                {
                    Out << "(" << hir::unaryOpName(Unary.Op) << " ";
                    printExpr(Unary.Operand, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirBinaryArithExpr& Binary, std::size_t Indent)
                {
                    Out << "(";
                    printExpr(Binary.Lhs, Indent);
                    Out << " " << hir::binaryOpName(Binary.Op) << " ";
                    printExpr(Binary.Rhs, Indent);
                    finishTypedExpr(Binary);
                }

                void printContents(const hir::HirShortCircuitLogicalExpr& Logical, std::size_t Indent)
                {
                    Out << "(";
                    printExpr(Logical.Lhs, Indent);
                    Out << (Logical.Op == hir::HirLogicalOpKind::Or ? " || " : " && ");
                    printExpr(Logical.Rhs, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirCastExpr& Cast, std::size_t Indent)
                {
                    Out << hir::castKindName(Cast.CastKind) << "(";
                    printExpr(Cast.Operand, Indent);
                    Out << " -> " << HirTextPrinter::formatType(Session, Cast.type());
                    if (Cast.TestedTargetType.valid())
                    {
                        Out << " tested=" << HirTextPrinter::formatType(Session, Cast.TestedTargetType);
                    }
                    Out << ")";
                }

                void printContents(const hir::HirCheckCastExpr& Cast, std::size_t Indent)
                {
                    Out << "check_cast(";
                    printExpr(Cast.Operand, Indent);
                    Out << " -> " << HirTextPrinter::formatType(Session, Cast.type()) << ")";
                }

                void printCallTarget(const hir::HirCallExpr& Call, std::size_t Indent)
                {
                    if (const auto* Direct = Call.directTarget())
                    {
                        printDeclRef(Direct->Callee, Direct->Instance);
                        if (Direct->Receiver)
                        {
                            Out << " receiver=";
                            printExpr(Direct->Receiver, Indent);
                        }
                    }
                    else if (const auto* Indirect = Call.indirectTarget())
                    {
                        printExpr(Indirect->Callee, Indent);
                    }
                    else if (const auto* Virtual = Call.virtualTarget())
                    {
                        Out << "virtual(";
                        printExpr(Virtual->Receiver, Indent);
                        Out << " slot=" << Virtual->SlotIndex;
                        if (Virtual->InterfaceType.has_value())
                        {
                            Out << " iface=" << HirTextPrinter::formatType(Session, *Virtual->InterfaceType);
                        }
                        Out << ")";
                    }
                    else if (const auto* Intrinsic = Call.intrinsicTarget())
                    {
                        Out << "intrinsic(" << hir::intrinsicKindName(Intrinsic->Kind);
                        if (const std::uint16_t RawSubOp = Intrinsic->rawSubOp(); RawSubOp != 0U)
                        {
                            Out << " subop=" << RawSubOp;
                        }
                        if (Intrinsic->TargetType.valid())
                        {
                            Out << " type=" << HirTextPrinter::formatType(Session, Intrinsic->TargetType);
                        }
                        if (Intrinsic->DirectCallee.valid())
                        {
                            Out << " callee=" << declDisplayName(Session, Intrinsic->DirectCallee);
                        }
                        if (Intrinsic->ElementInit != nullptr)
                        {
                            Out << " init=";
                            printExpr(Intrinsic->ElementInit, Indent);
                        }
                        Out << ")";
                    }
                    else
                    {
                        Out << "<indirect>";
                    }
                }

                void printIndices(std::string_view Label, std::span<const std::uint32_t> Indices)
                {
                    Out << " " << Label << "=[";
                    for (std::size_t I = 0; I < Indices.size(); ++I)
                    {
                        Out << (I ? "," : "") << Indices[I];
                    }
                    Out << "]";
                }

                void printContents(const hir::HirCallExpr& Call, std::size_t Indent)
                {
                    Out << "call ";
                    printCallTarget(Call, Indent);
                    Out << "(";
                    printExprList(Call.OrderedEvalArgs, Indent);
                    Out << ")";
                    bool Identity = Call.VariadicEvalIndices.empty();
                    for (std::size_t I = 0; I < Call.ParamToEvalOrderMap.size(); ++I)
                    {
                        Identity = Identity && I == Call.ParamToEvalOrderMap[I];
                    }
                    if (!Identity)
                    {
                        printIndices("map", Call.ParamToEvalOrderMap);
                    }
                    if (!Call.VariadicEvalIndices.empty())
                    {
                        printIndices("varargs", Call.VariadicEvalIndices);
                    }
                    if (!Call.SretDestination.isNone())
                    {
                        Out << " sret=";
                        printDestination(Call.SretDestination, Indent);
                    }
                    Out << " : " << HirTextPrinter::formatType(Session, Call.type());
                    if (const auto* Direct = Call.directTarget())
                    {
                        if (const auto* Header = Session.findLoadedDeclHeader(Direct->Callee))
                        {
                            const auto* Module = Session.getModule(sema::ModuleId{Direct->Callee.ModuleIndex});
                            if (Module)
                            {
                                Out << " target=" << Module->canonicalPath() << "." << declDisplayName(Session, Direct->Callee) << "@" << Header->Origin.KeywordTokenOrdinal << "." << Header->StableDeclOrdinal;
                            }
                        }
                    }
                }

                void printContents(const hir::HirAwaitExpr& Await, std::size_t Indent)
                {
                    Out << "await(";
                    printExpr(Await.Operand, Indent);
                    Out << ", task=%" << Await.TaskSlot.Index << ", suspend=#" << Await.SuspendId;
                    finishTypedExpr(Await);
                }

                void printContents(const hir::HirGeneratorNextExpr& Next, std::size_t)
                {
                    Out << "generator_next(self=%" << Next.SelfSlot.Index;
                    finishTypedExpr(Next);
                }

                void printContents(const hir::HirConstructExpr& Construct, std::size_t Indent)
                {
                    Out << "construct(" << HirTextPrinter::formatType(Session, Construct.Plan.ConstructedType) << ", init=" << static_cast<unsigned>(Construct.Plan.InitKind) << ", dest=";
                    printDestination(Construct.Destination, Indent);
                    if (Construct.Plan.InitKind == hir::ConstructInitKind::ArrayElementsOrRepeat)
                    {
                        Out << ", array=" << (Construct.ArrayMode == hir::ConstructArrayMode::Repeat ? "repeat" : Construct.ArrayMode == hir::ConstructArrayMode::Elements ? "elements"
                                                                                                                                                                           : "element-default");
                        for (const auto& Part : Construct.ArrayProjections)
                        {
                            Out << (Part.IsSpread ? ", spread=" : ", element=") << Part.FirstElement << "+" << Part.Length;
                            if (Part.ElementCast)
                            {
                                Out << " as " << hir::castKindName(*Part.ElementCast);
                            }
                        }
                    }
                    printExprList(Construct.OrderedEvalArgs, Indent, ", ");
                    Out << ")";
                }

                void printContents(const hir::HirHeapNewExpr& New, std::size_t Indent)
                {
                    Out << "heap_new(" << HirTextPrinter::formatType(Session, New.Plan.ConstructedType);
                    printExprList(New.OrderedEvalArgs, Indent, ", ");
                    finishTypedExpr(New);
                }

                void printContents(const hir::HirPlacementNewExpr& New, std::size_t Indent)
                {
                    Out << "placement_new(" << HirTextPrinter::formatType(Session, New.Plan.ConstructedType) << ", addr=";
                    printExpr(New.PlacementAddress, Indent);
                    printExprList(New.OrderedEvalArgs, Indent, ", ");
                    finishTypedExpr(New);
                }

                void printContents(const hir::HirHeapDeleteExpr& Delete, std::size_t Indent)
                {
                    Out << "heap_delete(";
                    printExpr(Delete.PtrExpr, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirMovePlaceExpr& Move, std::size_t Indent)
                {
                    Out << "move_place(";
                    printExpr(Move.PlaceExpr, Indent);
                    finishTypedExpr(Move);
                }

                void printContents(const hir::HirExplicitDeinitExpr& Deinit, std::size_t Indent)
                {
                    Out << "explicit_deinit(";
                    printExpr(Deinit.PlaceExpr, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirMakeClosureExpr& Closure, std::size_t Indent)
                {
                    Out << "make_closure(" << HirTextPrinter::formatType(Session, Closure.type()) << ", dest=";
                    printDestination(Closure.Destination, Indent);
                    printExprList(Closure.CaptureInits, Indent, ", ");
                    Out << ")";
                }

                void printContents(const hir::HirDynamicReflectQueryExpr& Query, std::size_t Indent)
                {
                    Out << "dyn_reflect(query=" << static_cast<unsigned>(Query.QueryKind) << ", ";
                    printExpr(Query.Operand, Indent);
                    finishTypedExpr(Query);
                }

                void printContents(const hir::HirEvalQuoteExpr& Quote, std::size_t)
                {
                    Out << "eval_quote(slot=" << frontend::ast::codeSlotKindName(Quote.SlotKind) << ", template=#" << Quote.QuoteTemplateId << ", args=" << Quote.OrderedArgs.size() << ")";
                }

                void printContents(const hir::HirConstructMetaTypeExpr& Construct, std::size_t Indent)
                {
                    Out << "construct_meta_type(kind=" << static_cast<unsigned>(Construct.ConstructKind);
                    if (Construct.ParentMetaTypeExpr != nullptr)
                    {
                        Out << ", parent=";
                        printExpr(Construct.ParentMetaTypeExpr, Indent);
                    }
                    printExprList(Construct.TypeOrValueOperands, Indent, ", ");
                    Out << ")";
                }

                void printContents(const hir::HirMetaTypeIsExpr& Test, std::size_t Indent)
                {
                    Out << "meta_type_is(";
                    printExpr(Test.LhsTypeExpr, Indent);
                    Out << ", ";
                    printExpr(Test.RhsTypeExpr, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirComptimeTypeQueryExpr& Query, std::size_t Indent)
                {
                    Out << "comptime_type_query(query=" << static_cast<unsigned>(Query.QueryKind) << ", ";
                    printExpr(Query.TypeExpr, Indent);
                    Out << ", mod=" << Query.QueryingModuleIndex;
                    finishTypedExpr(Query);
                }

                void printContents(const hir::HirCompileDiagExpr& Diag, std::size_t Indent)
                {
                    Out << (Diag.IsWarning ? "compile_warning(" : "compile_error(");
                    printExpr(Diag.MessageExpr, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirConditionalExpr& Cond, std::size_t Indent)
                {
                    Out << "(";
                    printExpr(Cond.Cond, Indent);
                    Out << " ? ";
                    printExpr(Cond.ThenExpr, Indent);
                    Out << " : ";
                    printExpr(Cond.ElseExpr, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirTrapExpr& Trap, std::size_t)
                {
                    Out << "trap(" << hir::trapKindName(Trap.TrapKind) << ")";
                }

                void printContents(const hir::HirDerefExpr& Deref, std::size_t Indent)
                {
                    Out << "*(";
                    printExpr(Deref.PtrExpr, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirAddressOfExpr& Address, std::size_t Indent)
                {
                    Out << "&(";
                    printExpr(Address.PlaceExpr, Indent);
                    if (Address.IsDirectUnionFieldAddr)
                    {
                        Out << " [direct_union]";
                    }
                    Out << ")";
                }

                void printContents(const hir::HirBindRefExpr& Binding, std::size_t Indent)
                {
                    Out << (Binding.IsConstRef ? "bind_const_ref(" : "bind_ref(");
                    printExpr(Binding.TargetPlace, Indent);
                    Out << ")";
                }

                void printContents(const hir::HirMoveSlotExpr& Move, std::size_t)
                {
                    Out << "move(%" << Move.Slot.Index;
                    if (!Move.PartialMovePath.empty())
                    {
                        Out << ", path=";
                        printPath(Move.PartialMovePath);
                    }
                    Out << ")";
                }

                void printContents(const hir::HirStmtExpr& Statement, std::size_t Indent)
                {
                    Out << "stmt_expr(\n";
                    printStmt(Statement.Block, Indent + 1U);
                    writeIndent(Indent + 1U);
                    Out << "result=";
                    printExpr(Statement.ResultExpr, Indent);
                    Out << ")";
                }

                const sema::SemaSession& Session;
                const HirPrintOptions& Options;
                std::unordered_map<core::SourceId, std::size_t> SourceIndices;
                std::unordered_map<const hir::HirExpr*, std::size_t> CoroutineLinks;
                std::ostream& Out;
        };
    } // namespace

    std::string HirTextPrinter::formatType(const sema::SemaSession& Session, hir::TypeId Type)
    {
        return sema::formatTypeName(Session, Type);
    }

    std::string HirTextPrinter::formatConstValue(const sema::SemaSession& Session, hir::ConstValId ConstId)
    {
        return sema::formatComptimeValue(Session, ConstId);
    }

    std::string HirTextPrinter::printFunctionBody(const sema::SemaSession& Session, const hir::HirFuncBody& Body, const HirPrintOptions& Options)
    {
        std::ostringstream Out;
        Out.imbue(std::locale::classic());
        PrinterImpl(Session, Options, Out).printFunction(Body);
        return std::move(Out).str();
    }

    std::string HirTextPrinter::printModule(const sema::SemaSession& Session, const hir::HirModule& Module, const HirPrintOptions& Options)
    {
        std::ostringstream Out;
        Out.imbue(std::locale::classic());
        Out << "hir_module " << Module.canonicalPath() << "\n";
        for (const hir::HirGlobalVar& Global : Module.globals())
        {
            Out << "global " << declDisplayName(Session, Global.GlobalDef) << " : " << formatType(Session, Global.Type);
            if (Global.IsConst)
            {
                Out << " [const]";
            }
            if (Global.LinkAbi != hir::AbiKind::Ink)
            {
                Out << " [abi=\"" << hir::describeAbi(Global.LinkAbi).DisplayName << "\"]";
            }
            if (Global.ExplicitAlign > 0U)
            {
                Out << " [align=" << Global.ExplicitAlign << "]";
            }
            if (Global.IsLinkImport)
            {
                Out << " [link_import]";
            }
            if (Global.IsLinkExport)
            {
                Out << " [link_export]";
            }
            if (Global.MaterializedInit.valid())
            {
                Out << " = " << formatConstValue(Session, Global.MaterializedInit);
            }
            Out << "\n";
        }
        for (const hir::HirInitHookEntry& Hook : Module.initHooks())
        {
            Out << "init_hook " << declDisplayName(Session, Hook.HookFuncDef) << " [priority=" << Hook.Priority << ", order=" << Hook.ExpandedOrder << "]\n";
        }
        for (const hir::HirFuncBody* Body : Module.functions())
        {
            if (Body != nullptr)
            {
                // Keep source indices local to each function, but write directly into the module stream.
                PrinterImpl(Session, Options, Out).printFunction(*Body);
            }
        }
        return std::move(Out).str();
    }
} // namespace ink::toolchain::inspect
