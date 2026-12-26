#include "ink/toolchain/inspect/hir_printer.h"

#include "ink/core/name/name_pool.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/type_display.h"

#include <locale>
#include <sstream>
#include <unordered_map>

namespace ink::toolchain::inspect
{
    namespace
    {
        std::string declDisplayName(const sema::SemaSession& Session, hir::DefId Def)
        {
            if (const sema::SemDeclHeader* Header = Session.findLoadedDeclHeader(Def))
            {
                if (Header->Name != core::NAME_None)
                {
                    return std::string(core::NamePool::instance().text(Header->Name));
                }
            }
            return "def#" + std::to_string(Def.ModuleIndex) + ":" + std::to_string(Def.LocalDefIndex);
        }

        std::string_view coroutineKindName(hir::CoroutineKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::CoroutineKind::Async:
                return "async";
            case hir::CoroutineKind::Generator:
                return "generator";
            case hir::CoroutineKind::AsyncGenerator:
                return "async_generator";
            }
            return "coroutine";
        }

        class PrinterImpl final
        {
            public:
                PrinterImpl(const sema::SemaSession& Session, const HirPrintOptions& Options)
                    : Session(Session),
                      Options(Options)
                {
                    Out.imbue(std::locale::classic());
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
                                    Out << "drop_partial %" << Action.TargetSlot.Index << " exclusions=" << Action.PartialMoveExclusions.size() << "\n";
                                    break;
                                case hir::CleanupActionKind::DeferStmtBlock:
                                    Out << "defer\n";
                                    if (Action.DeferBody != nullptr)
                                    {
                                        printBlock(*Action.DeferBody, 3U);
                                    }
                                    break;
                                case hir::CleanupActionKind::Inactive:
                                    Out << "inactive\n";
                                    break;
                                }
                            }
                        }
                    }

                    if (Body.RootBlock != nullptr)
                    {
                        printBlock(*Body.RootBlock, 1U);
                    }

                    Out << "}\n";
                }

                std::string str() const
                {
                    return Out.str();
                }

            private:
                void printSpan(const auto& Node)
                {
                    const auto Range = Node.span();
                    if (Options.IncludeSpans && Range.isValid())
                    {
                        const auto [It, Inserted] = SourceIndices.emplace(Node.source(), SourceIndices.size());
                        Out << "@f" << It->second << "[" << Range.getBegin().getByteOffset() << "," << Range.getEnd().getByteOffset() << ") ";
                    }
                }

                void printTemporaries(std::span<const hir::StmtTemporaryCleanup> Temps)
                {
                    if (!Temps.empty())
                    {
                        Out << " [temps=" << Temps.size() << "]";
                    }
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

                void printBlock(const hir::HirBlockStmt& Block, std::size_t Indent)
                {
                    writeIndent(Indent);
                    printSpan(Block);
                    Out << "block s" << Block.Scope.Index << " {\n";
                    for (const hir::HirStmt* Stmt : Block.Statements)
                    {
                        if (Stmt != nullptr)
                        {
                            printStmt(*Stmt, Indent + 1U);
                        }
                    }
                    writeIndent(Indent);
                    Out << "}\n";
                }

                void printStmt(const hir::HirStmt& Stmt, std::size_t Indent)
                {
                    switch (Stmt.kind())
                    {
                    case hir::HirStmtKind::Block:
                        printBlock(static_cast<const hir::HirBlockStmt&>(Stmt), Indent);
                        break;
                    case hir::HirStmtKind::SlotInit:
                        {
                            const auto& Init = static_cast<const hir::HirSlotInitStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "slot_init %" << Init.Slot.Index << " = ";
                            printExpr(Init.InitValue, Indent);
                            printTemporaries(Init.StmtTemporaries);
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Assign:
                        {
                            const auto& Assign = static_cast<const hir::HirAssignStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "assign ";
                            printExpr(Assign.Target, Indent);
                            Out << " ";
                            if (Assign.CompoundOp.has_value())
                            {
                                Out << hir::binaryOpName(*Assign.CompoundOp) << "=";
                            }
                            else
                            {
                                Out << "=";
                            }
                            Out << " ";
                            printExpr(Assign.Value, Indent);
                            if (Assign.Mode != hir::AssignmentMode::Undetermined)
                            {
                                Out << " [mode=" << hir::assignmentModeName(Assign.Mode) << "]";
                            }
                            printTemporaries(Assign.StmtTemporaries);
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Expr:
                        {
                            const auto& ExprStmt = static_cast<const hir::HirExprStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "expr ";
                            printExpr(ExprStmt.Expr, Indent);
                            printTemporaries(ExprStmt.StmtTemporaries);
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::SetDropFlag:
                        {
                            const auto& Flag = static_cast<const hir::HirSetDropFlagStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "set_drop_flag f" << Flag.Flag.Index << " = " << (Flag.Value ? "true" : "false") << "\n";
                            break;
                        }
                    case hir::HirStmtKind::If:
                        {
                            const auto& IfStmt = static_cast<const hir::HirIfStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "if ";
                            printExpr(IfStmt.Cond, Indent);
                            printTemporaries(IfStmt.CondTemporaries);
                            Out << "\n";
                            if (IfStmt.ThenBlock != nullptr)
                            {
                                printBlock(*IfStmt.ThenBlock, Indent + 1U);
                            }
                            if (IfStmt.ElseBlock != nullptr)
                            {
                                writeIndent(Indent);
                                Out << "else\n";
                                printBlock(*IfStmt.ElseBlock, Indent + 1U);
                            }
                            break;
                        }
                    case hir::HirStmtKind::While:
                        {
                            const auto& WhileStmt = static_cast<const hir::HirWhileStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "while ";
                            printExpr(WhileStmt.Cond, Indent);
                            printTemporaries(WhileStmt.CondTemporaries);
                            Out << "\n";
                            if (WhileStmt.BodyBlock != nullptr)
                            {
                                printBlock(*WhileStmt.BodyBlock, Indent + 1U);
                            }
                            break;
                        }
                    case hir::HirStmtKind::DoWhile:
                        {
                            const auto& DoStmt = static_cast<const hir::HirDoWhileStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "do_while ";
                            printExpr(DoStmt.Cond, Indent);
                            printTemporaries(DoStmt.CondTemporaries);
                            Out << "\n";
                            if (DoStmt.BodyBlock != nullptr)
                            {
                                printBlock(*DoStmt.BodyBlock, Indent + 1U);
                            }
                            break;
                        }
                    case hir::HirStmtKind::ForClassic:
                        {
                            const auto& ForStmt = static_cast<const hir::HirForClassicStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "for_classic cond=";
                            printExpr(ForStmt.Cond, Indent);
                            printTemporaries(ForStmt.CondTemporaries);
                            Out << "\n";
                            for (const hir::HirStmt* InitS : ForStmt.InitStmts)
                            {
                                if (InitS != nullptr)
                                {
                                    printStmt(*InitS, Indent + 1U);
                                }
                            }
                            if (ForStmt.BodyBlock != nullptr)
                            {
                                printBlock(*ForStmt.BodyBlock, Indent + 1U);
                            }
                            if (ForStmt.StepBlock != nullptr)
                            {
                                writeIndent(Indent);
                                Out << "step\n";
                                printBlock(*ForStmt.StepBlock, Indent + 1U);
                            }
                            break;
                        }
                    case hir::HirStmtKind::Switch:
                        {
                            const auto& Sw = static_cast<const hir::HirSwitchStmt&>(Stmt);
                            for (const auto* Init : Sw.InitStmts)
                            {
                                if (Init != nullptr)
                                {
                                    printStmt(*Init, Indent);
                                }
                            }
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "switch ";
                            printExpr(Sw.Scrutinee, Indent);
                            Out << " {\n";
                            for (const hir::HirSwitchArm& Arm : Sw.Arms)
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
                                if (Arm.Body != nullptr)
                                {
                                    printBlock(*Arm.Body, Indent + 2U);
                                }
                            }
                            if (Sw.DefaultBlock != nullptr)
                            {
                                writeIndent(Indent + 1U);
                                Out << "default:\n";
                                printBlock(*Sw.DefaultBlock, Indent + 2U);
                            }
                            writeIndent(Indent);
                            Out << "}\n";
                            break;
                        }
                    case hir::HirStmtKind::Return:
                        {
                            const auto& Ret = static_cast<const hir::HirReturnStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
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
                            printTemporaries(Ret.StmtTemporaries);
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Break:
                        {
                            const auto& J = static_cast<const hir::HirJumpStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "break target=" << J.TargetLoopOrSwitchId << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Continue:
                        {
                            const auto& J = static_cast<const hir::HirJumpStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "continue target=" << J.TargetLoopOrSwitchId << "\n";
                            break;
                        }
                    case hir::HirStmtKind::DeferReg:
                        {
                            const auto& D = static_cast<const hir::HirDeferRegStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "defer_reg s" << D.Scope.Index << "#" << D.ActionIndex << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Yield:
                        {
                            const auto& Y = static_cast<const hir::HirYieldStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "yield ";
                            printExpr(Y.Value, Indent);
                            printTemporaries(Y.StmtTemporaries);
                            Out << "\n";
                            break;
                        }
                    case hir::HirStmtKind::RollbackClassVptr:
                        {
                            const auto& R = static_cast<const hir::HirRollbackClassVptrStmt&>(Stmt);
                            writeIndent(Indent);
                            printSpan(Stmt);
                            Out << "rollback_vptr %" << R.SelfSlot.Index << " -> " << HirTextPrinter::formatType(Session, R.TargetBaseClass) << "\n";
                            break;
                        }
                    case hir::HirStmtKind::Unreachable:
                        writeIndent(Indent);
                        printSpan(Stmt);
                        Out << "unreachable\n";
                        break;
                    }
                }

                void printExprList(std::span<const hir::HirExpr* const> Args, std::size_t Indent)
                {
                    for (std::size_t I = 0U; I < Args.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Out << ", ";
                        }
                        printExpr(Args[I], Indent);
                    }
                }

                void printExpr(const hir::HirExpr* Expr, std::size_t Indent)
                {
                    if (Expr == nullptr)
                    {
                        Out << "<null>";
                        return;
                    }
                    printSpan(*Expr);
                    switch (Expr->kind())
                    {
                    case hir::HirExprKind::ConstVal:
                        {
                            const auto& C = *static_cast<const hir::HirConstValExpr*>(Expr);
                            Out << "const(" << HirTextPrinter::formatConstValue(Session, C.Value) << " : " << HirTextPrinter::formatType(Session, C.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::SlotRef:
                        {
                            const auto& S = *static_cast<const hir::HirSlotRefExpr*>(Expr);
                            Out << "%" << S.Slot.Index;
                            break;
                        }
                    case hir::HirExprKind::GlobalRef:
                        {
                            const auto& G = *static_cast<const hir::HirGlobalRefExpr*>(Expr);
                            Out << "@" << declDisplayName(Session, G.GlobalDef);
                            if (G.HostInstance != nullptr)
                            {
                                Out << "[inst=" << declDisplayName(Session, G.HostInstance->TemplateDef) << "]";
                            }
                            break;
                        }
                    case hir::HirExprKind::FuncRef:
                        {
                            const auto& F = *static_cast<const hir::HirFuncRefExpr*>(Expr);
                            Out << "&func(" << declDisplayName(Session, F.FuncDef);
                            if (F.InstanceKey != nullptr)
                            {
                                Out << "[inst=" << declDisplayName(Session, F.InstanceKey->TemplateDef) << "]";
                            }
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::FieldAccess:
                        {
                            const auto& F = *static_cast<const hir::HirFieldAccessExpr*>(Expr);
                            Out << "field_access(";
                            printExpr(F.Base, Indent);
                            Out << ", field=" << F.FieldIndex;
                            if (F.isUnalignedPacked())
                            {
                                Out << ", unaligned";
                            }
                            Out << " : " << HirTextPrinter::formatType(Session, F.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::TupleElement:
                        {
                            const auto& T = *static_cast<const hir::HirTupleElementExpr*>(Expr);
                            Out << "tuple_element(";
                            printExpr(T.Base, Indent);
                            Out << ", element=" << T.ElementIndex;
                            if (T.isUnalignedPacked())
                            {
                                Out << ", unaligned";
                            }
                            Out << " : " << HirTextPrinter::formatType(Session, T.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::ArrayOrSliceIndex:
                        {
                            const auto& Idx = *static_cast<const hir::HirArrayOrSliceIndexExpr*>(Expr);
                            Out << "index(";
                            printExpr(Idx.Base, Indent);
                            Out << ", ";
                            printExpr(Idx.IndexExpr, Indent);
                            Out << (Idx.Unchecked ? ", unchecked=true" : ", unchecked=false");
                            if (Idx.isUnalignedPacked())
                            {
                                Out << ", unaligned";
                            }
                            Out << " : " << HirTextPrinter::formatType(Session, Idx.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::SliceRange:
                        {
                            const auto& R = *static_cast<const hir::HirSliceRangeExpr*>(Expr);
                            Out << "slice_range(";
                            printExpr(R.Base, Indent);
                            Out << ", start=";
                            if (R.StartExpr != nullptr)
                            {
                                printExpr(R.StartExpr, Indent);
                            }
                            else
                            {
                                Out << "<none>";
                            }
                            Out << ", end=";
                            if (R.EndExpr != nullptr)
                            {
                                printExpr(R.EndExpr, Indent);
                            }
                            else
                            {
                                Out << "<none>";
                            }
                            Out << (R.Inclusive ? ", inclusive=true : " : ", inclusive=false : ") << HirTextPrinter::formatType(Session, R.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::UnaryArith:
                        {
                            const auto& U = *static_cast<const hir::HirUnaryArithExpr*>(Expr);
                            Out << "(" << hir::unaryOpName(U.Op) << " ";
                            printExpr(U.Operand, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::BinaryArith:
                        {
                            const auto& B = *static_cast<const hir::HirBinaryArithExpr*>(Expr);
                            Out << "(";
                            printExpr(B.Lhs, Indent);
                            Out << " " << hir::binaryOpName(B.Op) << " ";
                            printExpr(B.Rhs, Indent);
                            Out << " : " << HirTextPrinter::formatType(Session, B.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::ShortCircuitLogical:
                        {
                            const auto& L = *static_cast<const hir::HirShortCircuitLogicalExpr*>(Expr);
                            Out << "(";
                            printExpr(L.Lhs, Indent);
                            Out << (L.Op == hir::HirLogicalOpKind::Or ? " || " : " && ");
                            printExpr(L.Rhs, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::Cast:
                        {
                            const auto& C = *static_cast<const hir::HirCastExpr*>(Expr);
                            Out << hir::castKindName(C.CastKind) << "(";
                            printExpr(C.Operand, Indent);
                            Out << " -> " << HirTextPrinter::formatType(Session, C.type());
                            if (C.TestedTargetType.valid())
                            {
                                Out << " tested=" << HirTextPrinter::formatType(Session, C.TestedTargetType);
                            }
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::CheckCast:
                        {
                            const auto& C = *static_cast<const hir::HirCheckCastExpr*>(Expr);
                            Out << "check_cast(";
                            printExpr(C.Operand, Indent);
                            Out << " -> " << HirTextPrinter::formatType(Session, C.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::Call:
                        {
                            const auto& Call = *static_cast<const hir::HirCallExpr*>(Expr);
                            Out << "call ";
                            const auto* Direct = Call.directTarget();
                            if (Direct)
                            {
                                Out << declDisplayName(Session, Direct->Callee);
                                if (Direct->Instance != nullptr)
                                {
                                    Out << "[inst=" << declDisplayName(Session, Direct->Instance->TemplateDef) << "]";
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
                                if (Intrinsic->SubOp != 0U)
                                {
                                    Out << " subop=" << Intrinsic->SubOp;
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
                            Out << "(";
                            printExprList(Call.OrderedEvalArgs, Indent);
                            Out << ")";
                            bool Identity = Call.VariadicEvalIndices.empty();
                            for (std::size_t I = 0; I < Call.ParamToEvalOrderMap.size(); ++I)
                            {
                                Identity = Identity && I == Call.ParamToEvalOrderMap[I];
                            }
                            auto PrintIndices = [&](std::string_view Label, std::span<const std::uint32_t> Indices)
                            {
                                Out << " " << Label << "=[";
                                for (std::size_t I = 0; I < Indices.size(); ++I)
                                {
                                    Out << (I ? "," : "") << Indices[I];
                                }
                                Out << "]";
                            };
                            if (!Identity)
                            {
                                PrintIndices("map", Call.ParamToEvalOrderMap);
                            }
                            if (!Call.VariadicEvalIndices.empty())
                            {
                                PrintIndices("varargs", Call.VariadicEvalIndices);
                            }
                            if (!Call.SretDestination.isNone())
                            {
                                Out << " sret=";
                                printDestination(Call.SretDestination, Indent);
                            }
                            Out << " : " << HirTextPrinter::formatType(Session, Call.type());
                            if (Direct)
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
                            break;
                        }
                    case hir::HirExprKind::Await:
                        {
                            const auto& A = *static_cast<const hir::HirAwaitExpr*>(Expr);
                            Out << "await(";
                            printExpr(A.Operand, Indent);
                            Out << ", task=%" << A.TaskSlot.Index << ", suspend=#" << A.SuspendId << " : " << HirTextPrinter::formatType(Session, A.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::GeneratorNext:
                        {
                            const auto& G = *static_cast<const hir::HirGeneratorNextExpr*>(Expr);
                            Out << "generator_next(self=%" << G.SelfSlot.Index << " : " << HirTextPrinter::formatType(Session, G.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::Construct:
                        {
                            const auto& C = *static_cast<const hir::HirConstructExpr*>(Expr);
                            Out << "construct(" << HirTextPrinter::formatType(Session, C.Plan.ConstructedType) << ", init=" << static_cast<unsigned>(C.Plan.InitKind) << ", dest=";
                            printDestination(C.Destination, Indent);
                            if (!C.OrderedEvalArgs.empty())
                            {
                                Out << ", ";
                                printExprList(C.OrderedEvalArgs, Indent);
                            }
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::HeapNew:
                        {
                            const auto& N = *static_cast<const hir::HirHeapNewExpr*>(Expr);
                            Out << "heap_new(" << HirTextPrinter::formatType(Session, N.Plan.ConstructedType);
                            if (!N.OrderedEvalArgs.empty())
                            {
                                Out << ", ";
                                printExprList(N.OrderedEvalArgs, Indent);
                            }
                            Out << " : " << HirTextPrinter::formatType(Session, N.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::PlacementNew:
                        {
                            const auto& N = *static_cast<const hir::HirPlacementNewExpr*>(Expr);
                            Out << "placement_new(" << HirTextPrinter::formatType(Session, N.Plan.ConstructedType) << ", addr=";
                            printExpr(N.PlacementAddress, Indent);
                            if (!N.OrderedEvalArgs.empty())
                            {
                                Out << ", ";
                                printExprList(N.OrderedEvalArgs, Indent);
                            }
                            Out << " : " << HirTextPrinter::formatType(Session, N.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::HeapDelete:
                        {
                            const auto& D = *static_cast<const hir::HirHeapDeleteExpr*>(Expr);
                            Out << "heap_delete(";
                            printExpr(D.PtrExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::MovePlace:
                        {
                            const auto& M = *static_cast<const hir::HirMovePlaceExpr*>(Expr);
                            Out << "move_place(";
                            printExpr(M.PlaceExpr, Indent);
                            Out << " : " << HirTextPrinter::formatType(Session, M.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::ExplicitDeinit:
                        {
                            const auto& D = *static_cast<const hir::HirExplicitDeinitExpr*>(Expr);
                            Out << "explicit_deinit(";
                            printExpr(D.PlaceExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::MakeClosure:
                        {
                            const auto& C = *static_cast<const hir::HirMakeClosureExpr*>(Expr);
                            Out << "make_closure(" << HirTextPrinter::formatType(Session, C.type()) << ", dest=";
                            printDestination(C.Destination, Indent);
                            if (!C.CaptureInits.empty())
                            {
                                Out << ", ";
                                printExprList(C.CaptureInits, Indent);
                            }
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::DynamicReflectQuery:
                        {
                            const auto& Q = *static_cast<const hir::HirDynamicReflectQueryExpr*>(Expr);
                            Out << "dyn_reflect(query=" << static_cast<unsigned>(Q.QueryKind) << ", ";
                            printExpr(Q.Operand, Indent);
                            Out << " : " << HirTextPrinter::formatType(Session, Q.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::EvalQuote:
                        {
                            const auto& Q = *static_cast<const hir::HirEvalQuoteExpr*>(Expr);
                            Out << "eval_quote(slot=" << frontend::ast::codeSlotKindName(Q.SlotKind) << ", template=#" << Q.QuoteTemplateId << ", args=" << Q.OrderedArgs.size() << ")";
                            break;
                        }
                    case hir::HirExprKind::ConstructMetaType:
                        {
                            const auto& M = *static_cast<const hir::HirConstructMetaTypeExpr*>(Expr);
                            Out << "construct_meta_type(kind=" << static_cast<unsigned>(M.ConstructKind);
                            if (M.ParentMetaTypeExpr != nullptr)
                            {
                                Out << ", parent=";
                                printExpr(M.ParentMetaTypeExpr, Indent);
                            }
                            if (!M.TypeOrValueOperands.empty())
                            {
                                Out << ", ";
                                printExprList(M.TypeOrValueOperands, Indent);
                            }
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::MetaTypeIs:
                        {
                            const auto& M = *static_cast<const hir::HirMetaTypeIsExpr*>(Expr);
                            Out << "meta_type_is(";
                            printExpr(M.LhsTypeExpr, Indent);
                            Out << ", ";
                            printExpr(M.RhsTypeExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::ComptimeTypeQuery:
                        {
                            const auto& Q = *static_cast<const hir::HirComptimeTypeQueryExpr*>(Expr);
                            Out << "comptime_type_query(query=" << static_cast<unsigned>(Q.QueryKind) << ", ";
                            printExpr(Q.TypeExpr, Indent);
                            Out << ", mod=" << Q.QueryingModuleIndex << " : " << HirTextPrinter::formatType(Session, Q.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::CompileDiag:
                        {
                            const auto& D = *static_cast<const hir::HirCompileDiagExpr*>(Expr);
                            Out << (D.IsWarning ? "compile_warning(" : "compile_error(");
                            printExpr(D.MessageExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::Conditional:
                        {
                            const auto& Cond = *static_cast<const hir::HirConditionalExpr*>(Expr);
                            Out << "(";
                            printExpr(Cond.Cond, Indent);
                            Out << " ? ";
                            printExpr(Cond.ThenExpr, Indent);
                            Out << " : ";
                            printExpr(Cond.ElseExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::Trap:
                        {
                            const auto& T = *static_cast<const hir::HirTrapExpr*>(Expr);
                            Out << "trap(" << hir::trapKindName(T.TrapKind) << ")";
                            break;
                        }
                    case hir::HirExprKind::Deref:
                        {
                            const auto& D = *static_cast<const hir::HirDerefExpr*>(Expr);
                            Out << "*(";
                            printExpr(D.PtrExpr, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::AddressOf:
                        {
                            const auto& A = *static_cast<const hir::HirAddressOfExpr*>(Expr);
                            Out << "&(";
                            printExpr(A.PlaceExpr, Indent);
                            if (A.IsDirectUnionFieldAddr)
                            {
                                Out << " [direct_union]";
                            }
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::BindRef:
                        {
                            const auto& B = *static_cast<const hir::HirBindRefExpr*>(Expr);
                            Out << (B.IsConstRef ? "bind_const_ref(" : "bind_ref(");
                            printExpr(B.TargetPlace, Indent);
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::MoveSlot:
                        {
                            const auto& M = *static_cast<const hir::HirMoveSlotExpr*>(Expr);
                            Out << "move(%" << M.Slot.Index;
                            if (!M.PartialMovePath.empty())
                            {
                                Out << ", path=[";
                                for (std::size_t I = 0U; I < M.PartialMovePath.size(); ++I)
                                {
                                    if (I > 0U)
                                    {
                                        Out << ",";
                                    }
                                    const hir::PartialMoveStep& Step = M.PartialMovePath[I];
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
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::StmtExpr:
                        {
                            const auto& Statement = *static_cast<const hir::HirStmtExpr*>(Expr);
                            Out << "stmt_expr(\n";
                            if (Statement.Block)
                            {
                                printBlock(*Statement.Block, Indent + 1U);
                            }
                            writeIndent(Indent + 1U);
                            Out << "result=";
                            printExpr(Statement.ResultExpr, Indent);
                            Out << ")";
                            break;
                        }
                    }
                }

                const sema::SemaSession& Session;
                const HirPrintOptions& Options;
                std::unordered_map<core::SourceId, std::size_t> SourceIndices;
                std::ostringstream Out;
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
        PrinterImpl Printer(Session, Options);
        Printer.printFunction(Body);
        return Printer.str();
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
                Out << printFunctionBody(Session, *Body, Options);
            }
        }
        return Out.str();
    }
} // namespace ink::toolchain::inspect
